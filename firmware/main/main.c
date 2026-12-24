/**
 * BLE Mesh 传感器节点 + 网关（两块板烧同一份固件）
 *
 * 毕设第④步：把 ADXL345 采集的三级判定结果，通过"真 BLE Mesh 网络"发出去
 *
 * 设计（关键，先看懂这个再看代码）：
 *   - 两块板烧完全相同的一份固件，不用区分 A/B
 *   - 接了 ADXL345 的板 → 自动当"采集节点"：采集 → 判定 → 打包 → 发到组地址
 *   - 没接 ADXL345 的板 → 自动当"网关"：只订阅组地址 → 收数据 → 串口打印
 *   - 手机只做一件事：把两块板配网进同一个 Mesh 网络（昨天你已经会了）
 *   - 配网后代码自动加 AppKey、绑定 model、订阅组地址 —— 不用在 App 里点一堆配置
 *
 * 数据格式（复用第②步广播实验的 7 字节，你熟悉）：
 *   [0]    状态   0=正常 1=预警 2=异常
 *   [1][2] RMS×100   低字节在前
 *   [3][4] PEAK×100  低字节在前
 *   [5]    温度占位
 *   [6]    保留
 */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>

#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_bt.h"
#include "driver/i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ===== 第⑤步新增：WiFi + MQTT 上云（只有网关用！） ===== */
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "mqtt_client.h"

#include "esp_ble_mesh_defs.h"
#include "esp_ble_mesh_common_api.h"
#include "esp_ble_mesh_networking_api.h"
#include "esp_ble_mesh_provisioning_api.h"
#include "esp_ble_mesh_config_model_api.h"
#include "esp_ble_mesh_local_data_operation_api.h"

#include "board.h"
#include "config.h"
#include "ble_mesh_example_init.h"

#define TAG "MESH_SENSOR"

/* ==================== ADXL345 配置（和广播版完全一样，照搬） ==================== */
#define I2C_PORT          I2C_NUM_0
#define I2C_TIMEOUT_MS    1000
#define ADXL345_ADDR      0x53
#define REG_DEVID         0x00
#define REG_BW_RATE       0x2C
#define REG_DATA_FORMAT   0x31
#define REG_POWER_CTL     0x2D
#define REG_DATA_X0       0x32
#define SCALE_G_PER_LSB   0.0039f

/* ==================== Mesh vendor model 配置 ==================== */
#define CID_ESP            0x02E5      /* 乐鑫的官方公司 ID */
#define VND_MODEL_ID       0x0001      /* 自定义模型编号，自己定的 */
/* 自定义消息类型（opcode）：3 字节格式，最后两个参数决定唯一性 */
#define OP_SENSOR_DATA     ESP_BLE_MESH_MODEL_OP_3(0x00, CID_ESP)

#define GROUP_ADDR         0xC000      /* 组地址：一块板发到这，所有订阅它的板都能收 */
#define APP_IDX            0           /* AppKey 编号 */

/* ==================== WiFi + MQTT 配置 ====================
 * 参数统一在 config.h 中修改。
 * 注意：ESP32-S3 只连 2.4GHz WiFi；不要把真实密码提交到 Git。
 */

/* 固定的 AppKey：两块板写死成一样，才能互相解开对方的消息。
 * 注意：这是教学演示用固定密钥，仅用于公开仓库复现实验；正式部署必须更换，
 * 且不要把生产环境的密钥提交到 Git。
 */
static const uint8_t g_app_key[16] = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01
};

/* ==================== 全局变量（任务之间传数据） ==================== */
static uint8_t  g_status      = 0;     /* 三级判定结果 */
static uint16_t g_rms_x100    = 0;     /* RMS×100 */
static uint16_t g_peak_x100   = 0;     /* 峰值×100 */
static bool     g_sensor_ok   = false; /* 这块板有没有接 ADXL345 */
static uint16_t g_net_idx     = 0;     /* 配网时手机分配的 NetKey 编号，一般是 0 */
static bool     g_config_done = false; /* 自动配置做完了没 */

/* ===== 第⑤步新增：MQTT 客户端句柄 + 连接状态（只有网关用到） ===== */
static esp_mqtt_client_handle_t g_mqtt_client  = NULL;
static bool     g_mqtt_connected = false;

static uint8_t dev_uuid[16] = { 0x12, 0x34 };

/* ==================== config server：Mesh 节点必备 ==================== */
static esp_ble_mesh_cfg_srv_t config_server = {
    .net_transmit       = ESP_BLE_MESH_TRANSMIT(2, 20),
    .relay              = ESP_BLE_MESH_RELAY_DISABLED,
    .relay_retransmit   = ESP_BLE_MESH_TRANSMIT(2, 20),
    .beacon             = ESP_BLE_MESH_BEACON_ENABLED,
#if defined(CONFIG_BLE_MESH_GATT_PROXY_SERVER)
    .gatt_proxy         = ESP_BLE_MESH_GATT_PROXY_ENABLED,
#else
    .gatt_proxy         = ESP_BLE_MESH_GATT_PROXY_NOT_SUPPORTED,
#endif
    .default_ttl        = 7,
};

/* ==================== 模型定义：一个 config + 一个 vendor ==================== */
/* 注册"我能接收哪种消息"：收到 OP_SENSOR_DATA 就回调我，最短 1 字节 */
static esp_ble_mesh_model_op_t vnd_op[] = {
    ESP_BLE_MESH_MODEL_OP(OP_SENSOR_DATA, 1),
    ESP_BLE_MESH_MODEL_OP_END,
};

static esp_ble_mesh_model_t vnd_models[] = {
    ESP_BLE_MESH_VENDOR_MODEL(CID_ESP, VND_MODEL_ID, vnd_op, NULL, NULL),
};

static esp_ble_mesh_model_t root_models[] = {
    ESP_BLE_MESH_MODEL_CFG_SRV(&config_server),
};

static esp_ble_mesh_elem_t elements[] = {
    ESP_BLE_MESH_ELEMENT(0, root_models, vnd_models),
};

static esp_ble_mesh_comp_t composition = {
    .cid            = CID_ESP,
    .element_count  = ARRAY_SIZE(elements),
    .elements       = elements,
};

static esp_ble_mesh_prov_t provision = {
    .uuid = dev_uuid,
};

/* ==================== ADXL345 底层（照搬，不用改） ==================== */
static esp_err_t adxl_write(uint8_t reg, uint8_t val)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (ADXL345_ADDR << 1) | 0x00, true);
    i2c_master_write_byte(cmd, reg, true);
    i2c_master_write_byte(cmd, val, true);
    i2c_master_stop(cmd);
    esp_err_t ret = i2c_master_cmd_begin(I2C_PORT, cmd, pdMS_TO_TICKS(I2C_TIMEOUT_MS));
    i2c_cmd_link_delete(cmd);
    return ret;
}

static esp_err_t adxl_read(uint8_t reg, uint8_t *buf, size_t len)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (ADXL345_ADDR << 1) | 0x00, true);
    i2c_master_write_byte(cmd, reg, true);
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (ADXL345_ADDR << 1) | 0x01, true);
    i2c_master_read(cmd, buf, len - 1, I2C_MASTER_ACK);
    i2c_master_read_byte(cmd, buf + len - 1, I2C_MASTER_NACK);
    i2c_master_stop(cmd);
    esp_err_t ret = i2c_master_cmd_begin(I2C_PORT, cmd, pdMS_TO_TICKS(I2C_TIMEOUT_MS));
    i2c_cmd_link_delete(cmd);
    return ret;
}

/* 探测 ADXL345 在不在：读它的 ID 寄存器，正确值应该是 0xE5 */
static bool adxl_probe(void)
{
    uint8_t id = 0;
    if (adxl_read(REG_DEVID, &id, 1) != ESP_OK) return false;
    ESP_LOGI(TAG, "ADXL345 DEVID = 0x%02x", id);
    return (id == 0xE5);
}

static void adxl_init(void)
{
    ESP_ERROR_CHECK(adxl_write(REG_DATA_FORMAT, 0x0B));  /* full-res, ±16g */
    ESP_ERROR_CHECK(adxl_write(REG_BW_RATE, 0x0A));      /* 100 Hz */
    ESP_ERROR_CHECK(adxl_write(REG_POWER_CTL, 0x08));    /* measure on */
    ESP_LOGI(TAG, "ADXL345 init OK");
}

static esp_err_t adxl_read_g(float *gx, float *gy, float *gz)
{
    uint8_t raw[6];
    esp_err_t ret = adxl_read(REG_DATA_X0, raw, 6);
    if (ret != ESP_OK) return ret;
    int16_t x = (int16_t)((raw[1] << 8) | raw[0]);
    int16_t y = (int16_t)((raw[3] << 8) | raw[2]);
    int16_t z = (int16_t)((raw[5] << 8) | raw[4]);
    *gx = x * SCALE_G_PER_LSB;
    *gy = y * SCALE_G_PER_LSB;
    *gz = z * SCALE_G_PER_LSB;
    return ESP_OK;
}

/* ==================== 打包 / 解包（复用第②步，你已经默写过） ==================== */
static void build_payload(uint8_t *p)
{
    p[0] = g_status;
    p[1] = (uint8_t)(g_rms_x100  & 0xFF);        /* RMS 低字节 */
    p[2] = (uint8_t)(g_rms_x100  >> 8);          /* RMS 高字节 */
    p[3] = (uint8_t)(g_peak_x100 & 0xFF);        /* 峰值低字节 */
    p[4] = (uint8_t)(g_peak_x100 >> 8);          /* 峰值高字节 */
    p[5] = 25;                                    /* 温度占位 */
    p[6] = 0;                                     /* 保留 */
}

/* ==================================================================
 * 第⑤步新增：WiFi + MQTT 上云（★只有网关板会调用，采集节点绝不碰 WiFi★）
 *
 * 为什么要分角色：你的毕设红线是"节点之间走 BLE，WiFi 只有网关上行"。
 * 所以采集节点（接了 ADXL345）全程不初始化 WiFi，只有网关（没接传感器）
 * 才连 WiFi、把收到的数据发到云端。这样红线守得住，答辩能讲清。
 * ================================================================== */

/* MQTT 事件回调：连接成功/断开时打印一下，方便你知道上云状态 */
static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        g_mqtt_connected = true;
        ESP_LOGI(TAG, "[MQTT] 已连接云端 broker ✓");
        break;
    case MQTT_EVENT_DISCONNECTED:
        g_mqtt_connected = false;
        ESP_LOGW(TAG, "[MQTT] 断开连接，会自动重连...");
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "[MQTT] 连接出错，检查 WiFi 和 broker 地址");
        break;
    default:
        break;
    }
}

/* WiFi 事件回调：拿到 IP 地址就算联网成功 */
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();                 /* 开始连路由器 */
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "[WiFi] 拿到 IP：" IPSTR, IP2STR(&event->ip_info.ip));
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "[WiFi] 断开，5 秒后重试（检查 WiFi 名/密码对不对）");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_wifi_connect();
    }
}

/* 网关专用：初始化 WiFi STA 模式并连接 */
static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    /* Mesh 协议栈可能已经建过默认事件循环了，重复建会报 INVALID_STATE，忽略它即可 */
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(loop_err);
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    /* 注册 WiFi 和 IP 事件回调 */
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "[WiFi] 开始连接 %s ...", WIFI_SSID);
}

/* 网关专用：启动 MQTT 客户端 */
static void mqtt_app_start(void)
{
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = MQTT_BROKER_URI,
    };
    g_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(g_mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(g_mqtt_client);
    ESP_LOGI(TAG, "[MQTT] 客户端已启动，连接 %s", MQTT_BROKER_URI);
}

/* 网关专用：把解析出的数据打包成 JSON 发到云端
 * JSON 长这样：{"status":0,"rms":0.81,"peak":0.82,"temp":25}
 * 云端/Web 看板拿到这个字符串一解析就能画图。
 */
static void mqtt_publish_data(uint8_t status, float rms, float peak)
{
    if (!g_mqtt_connected || g_mqtt_client == NULL) {
        return;   /* 没连上云端就跳过，不影响串口打印 */
    }
    char json[128];
    snprintf(json, sizeof(json),
             "{\"status\":%d,\"rms\":%.2f,\"peak\":%.2f,\"temp\":25}",
             status, rms, peak);
    int msg_id = esp_mqtt_client_publish(g_mqtt_client, MQTT_TOPIC, json, 0, 1, 0);
    if (msg_id >= 0) {
        ESP_LOGI(TAG, "[云端] 已上报 topic=%s : %s", MQTT_TOPIC, json);
    } else {
        ESP_LOGE(TAG, "[云端] 上报失败 err=%d", msg_id);
    }
}

static void parse_payload(const uint8_t *p, uint16_t len)
{
    if (len < 5) {
        ESP_LOGW(TAG, "[网关] 数据太短，忽略 (%d 字节)", len);
        return;
    }
    uint8_t  status    = p[0];
    uint16_t rms_x100  = (uint16_t)p[1] | ((uint16_t)p[2] << 8);
    uint16_t peak_x100 = (uint16_t)p[3] | ((uint16_t)p[4] << 8);
    float    rms       = rms_x100  / 100.0f;
    float    peak      = peak_x100 / 100.0f;

    const char *name = status == 0 ? "正常" : (status == 1 ? "预警" : "异常");
    ESP_LOGI(TAG, "========== [网关] 收到 Mesh 数据 ==========");
    ESP_LOGI(TAG, "  状态: %s (%d)", name, status);
    ESP_LOGI(TAG, "  RMS : %.2f g", rms);
    ESP_LOGI(TAG, "  峰值: %.2f g", peak);

    /* 第⑤步：网关把这份数据转发到云端（采集节点不走这条路） */
    mqtt_publish_data(status, rms, peak);
}

/* ==================== 配网完成回调：记下 net_idx ==================== */
static void prov_complete(uint16_t net_idx, uint16_t addr, uint8_t flags, uint32_t iv_index)
{
    g_net_idx = net_idx;
    ESP_LOGI(TAG, "[配网完成] net_idx=0x%04x, addr=0x%04x", net_idx, addr);
}

static void example_ble_mesh_provisioning_cb(esp_ble_mesh_prov_cb_event_t event,
                                             esp_ble_mesh_prov_cb_param_t *param)
{
    switch (event) {
    case ESP_BLE_MESH_PROV_REGISTER_COMP_EVT:
        ESP_LOGI(TAG, "PROV_REGISTER_COMP, err_code %d", param->prov_register_comp.err_code);
        break;
    case ESP_BLE_MESH_NODE_PROV_ENABLE_COMP_EVT:
        ESP_LOGI(TAG, "NODE_PROV_ENABLE_COMP, err_code %d", param->node_prov_enable_comp.err_code);
        break;
    case ESP_BLE_MESH_NODE_PROV_COMPLETE_EVT:
        ESP_LOGI(TAG, "NODE_PROV_COMPLETE_EVT");
        prov_complete(param->node_prov_complete.net_idx, param->node_prov_complete.addr,
                      param->node_prov_complete.flags, param->node_prov_complete.iv_index);
        break;
    default:
        break;
    }
}

static void example_ble_mesh_config_server_cb(esp_ble_mesh_cfg_server_cb_event_t event,
                                              esp_ble_mesh_cfg_server_cb_param_t *param)
{
    /* 这里不处理手机发来的配置，留空即可（我们全都本地自动配好了） */
}

/* ==================== 收消息回调：网关的核心 ==================== */
static void example_ble_mesh_custom_model_cb(esp_ble_mesh_model_cb_event_t event,
                                             esp_ble_mesh_model_cb_param_t *param)
{
    switch (event) {
    case ESP_BLE_MESH_MODEL_OPERATION_EVT:
        if (param->model_operation.opcode == OP_SENSOR_DATA) {
            parse_payload(param->model_operation.msg, param->model_operation.length);
        }
        break;
    case ESP_BLE_MESH_MODEL_SEND_COMP_EVT:
        if (param->model_send_comp.err_code) {
            ESP_LOGE(TAG, "[发送失败] opcode 0x%06" PRIx32 ", err %d",
                     param->model_send_comp.opcode, param->model_send_comp.err_code);
        }
        break;
    default:
        break;
    }
}

/* ==================== 自动配置：省掉你在 App 里点一堆东西 ==================== */
static void mesh_auto_config(void)
{
    uint16_t addr = esp_ble_mesh_get_primary_element_address();

    /* 1) 本地加一个 AppKey（两块板写死成一样） */
    esp_err_t e1 = esp_ble_mesh_node_add_local_app_key(g_app_key, g_net_idx, APP_IDX);
    /* 已经加过会返回错误，属正常，不算失败 */

    /* 2) 把 AppKey 绑到我们的 vendor model 上
     *    注意：vendor model 这里公司 ID 要填真实的 CID_ESP（0x02E5），
     *    不是头文件注释说的 0xFFFF —— 底层实现就是按真实 CID 找模型的 */
    esp_err_t e2 = esp_ble_mesh_node_bind_app_key_to_local_model(
                       addr, CID_ESP, VND_MODEL_ID, APP_IDX);

    /* 3) 订阅组地址：这样发到 0xC000 的消息才会送到这块板 */
    esp_err_t e3 = esp_ble_mesh_model_subscribe_group_addr(
                       addr, CID_ESP, VND_MODEL_ID, GROUP_ADDR);

    ESP_LOGI(TAG, "[自动配置] addKey=%d bind=%d subscribe=%d (0 或 -11/-12 都算正常)", e1, e2, e3);
    g_config_done = true;
}

/* ==================== 主任务：等配网 → 自动配置 → 采集发送循环 ==================== */
static void mesh_sensor_task(void *arg)
{
    /* 第 1 步：等配网完成（未配网时地址为 UNASSIGNED） */
    ESP_LOGI(TAG, "等待配网...");
    while (esp_ble_mesh_get_primary_element_address() == ESP_BLE_MESH_ADDR_UNASSIGNED) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    /* 第 2 步：自动配置密钥和订阅 */
    vTaskDelay(pdMS_TO_TICKS(300));   /* 给协议栈一点时间稳定 */
    mesh_auto_config();

    if (!g_sensor_ok) {
        /* 没接 ADXL345 → 这块板是网关，任务到此为止，收数据全靠上面的回调 */
        ESP_LOGI(TAG, "[角色] 未检测到 ADXL345 → 我是网关，只接收数据");
        vTaskDelete(NULL);
        return;
    }

    /* 第 3 步：接了 ADXL345 → 我是采集节点，开始采集 + 发送 */
    ESP_LOGI(TAG, "[角色] 检测到 ADXL345 → 我是采集节点，开始采集并发送");

    float sum_sq = 0.0f;
    float peak = 0.0f;
    int n = 0;

    while (1) {
        float gx, gy, gz;
        if (adxl_read_g(&gx, &gy, &gz) == ESP_OK) {
            float mag = sqrtf(gx*gx + gy*gy + gz*gz);   /* 向量模长，含 1g 重力 */
            sum_sq += mag * mag;
            if (mag > peak) peak = mag;
            n++;

            if (n >= ADXL345_WINDOW_SIZE) {
                float rms = sqrtf(sum_sq / ADXL345_WINDOW_SIZE);
                /* 三级判定（和你之前写的一模一样） */
                if (rms > THRESH_RMS_ALARM || peak > THRESH_PEAK_ALARM) {
                    g_status = 2;
                } else if (rms > THRESH_RMS_WARN || peak > THRESH_PEAK_WARN) {
                    g_status = 1;
                } else {
                    g_status = 0;
                }
                g_rms_x100  = (uint16_t)(rms  * 100);
                g_peak_x100 = (uint16_t)(peak * 100);

                ESP_LOGI(TAG, "[采样] 状态=%d RMS=%.2f PEAK=%.2f",
                         g_status, rms, peak);

                /* 打包成 7 字节，通过 Mesh 发到组地址 */
                if (g_config_done) {
                    uint8_t payload[7];
                    build_payload(payload);

                    esp_ble_mesh_msg_ctx_t ctx = {
                        .net_idx  = g_net_idx,
                        .app_idx  = APP_IDX,
                        .addr     = GROUP_ADDR,
                        .send_ttl = 7,
                    };
                    esp_err_t err = esp_ble_mesh_server_model_send_msg(
                                        &vnd_models[0], &ctx, OP_SENSOR_DATA, 7, payload);
                    if (err == ESP_OK) {
                        ESP_LOGI(TAG, "[发送] 已发到组 0x%04x", GROUP_ADDR);
                    } else {
                        ESP_LOGE(TAG, "[发送] 失败 err=%d", err);
                    }
                }

                sum_sq = 0.0f;
                peak = 0.0f;
                n = 0;
                vTaskDelay(pdMS_TO_TICKS(REPORT_GAP_MS));   /* 轮间等待，保证总上报周期约 3 秒 */
            }
        }
        vTaskDelay(pdMS_TO_TICKS(ADXL345_SAMPLE_DELAY_MS));  /* 100 Hz */
    }
}

/* ==================== Mesh 协议栈初始化 ==================== */
static esp_err_t ble_mesh_init(void)
{
    esp_err_t err;

    esp_ble_mesh_register_prov_callback(example_ble_mesh_provisioning_cb);
    esp_ble_mesh_register_config_server_callback(example_ble_mesh_config_server_cb);
    esp_ble_mesh_register_custom_model_callback(example_ble_mesh_custom_model_cb);

    err = esp_ble_mesh_init(&provision, &composition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize mesh stack (err %d)", err);
        return err;
    }

    err = esp_ble_mesh_node_prov_enable(
              (esp_ble_mesh_prov_bearer_t)(ESP_BLE_MESH_PROV_ADV | ESP_BLE_MESH_PROV_GATT));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable mesh node (err %d)", err);
        return err;
    }

    ESP_LOGI(TAG, "BLE Mesh Node initialized");
    return ESP_OK;
}

void app_main(void)
{
    esp_err_t err;

    ESP_LOGI(TAG, "Initializing...");

    /* 1. I2C 初始化 + 探测 ADXL345（决定这块板的角色） */
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_CLK_HZ,
    };
    ESP_ERROR_CHECK(i2c_param_config(I2C_PORT, &conf));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_PORT, I2C_MODE_MASTER, 0, 0, 0));

    g_sensor_ok = adxl_probe();
    if (g_sensor_ok) {
        adxl_init();
    } else {
        ESP_LOGI(TAG, "未找到 ADXL345 → 这块板作为网关（接收 + 上云）");
    }

    /* 2. NVS + 蓝牙 */
    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* 第⑤步：★只有网关才连 WiFi + MQTT★（采集节点完全不碰 WiFi，守红线）
     * 放在这里是因为 WiFi 需要 NVS 已初始化。
     */
    if (!g_sensor_ok) {
        wifi_init_sta();     /* 连路由器 */
        mqtt_app_start();    /* 连 MQTT 云端 */
    }

    err = bluetooth_init();
    if (err) {
        ESP_LOGE(TAG, "bluetooth_init failed (err %d)", err);
        return;
    }

    ble_mesh_get_dev_uuid(dev_uuid);

    /* 3. Mesh 协议栈 */
    err = ble_mesh_init();
    if (err) {
        ESP_LOGE(TAG, "ble_mesh_init failed (err %d)", err);
        return;
    }

    /* 4. 启动主任务（等配网 → 配置 → 采集/发送） */
    xTaskCreate(mesh_sensor_task, "mesh_sensor", 6144, NULL, 5, NULL);
}
