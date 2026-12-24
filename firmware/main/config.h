#ifndef __CONFIG_H__
#define __CONFIG_H__

/* =========================================================================
 * 工程参数集中配置
 * 说明：main.c 已引用本文件；后续调参只改本文件即可。
 * 严禁提交真实 Wi-Fi 密码 / MQTT 密钥。
 * ========================================================================= */

/* 采样与任务调度 */
#define ADXL345_SAMPLE_HZ          100         /* 三轴振动采样率：10 ms 采一次 */
#define ADXL345_WINDOW_SIZE        100         /* 每 100 点计算一次 RMS 与峰值 */
#define ADXL345_SAMPLE_DELAY_MS    (1000 / ADXL345_SAMPLE_HZ)
#define DHT11_SAMPLE_PERIOD_MS     2000        /* 双任务实验参数；最终 Mesh 固件未使用 */
#define SENSOR_QUEUE_LEN           16          /* 双任务实验预留；最终 Mesh 固件未使用 */
#define REPORT_PERIOD_MS           3000        /* 总上报周期：窗口约 1 s + 轮间等待 2 s */
#define REPORT_GAP_MS              (REPORT_PERIOD_MS - ADXL345_WINDOW_SIZE * ADXL345_SAMPLE_DELAY_MS)

/* 三级阈值判定（RMS 与 PEAK 单位均为 g，由真机静止基线标定） */
#define THRESH_RMS_WARN            1.30f       /* RMS > 1.30 g：预警 */
#define THRESH_RMS_ALARM           1.60f       /* RMS > 1.60 g：异常 */
#define THRESH_PEAK_WARN           1.50f       /* PEAK > 1.50 g：预警 */
#define THRESH_PEAK_ALARM          2.50f       /* PEAK > 2.50 g：异常 */
#define THRESH_TEMP_WARN           0.0f        /* 0 表示未启用；当前 Mesh 固件温度字段为占位值 */

/* 引脚映射（ADXL345 走 I2C，DHT11 走单总线） */
#define I2C_SCL_GPIO               5           /* ADXL345 SCL -> GPIO5 */
#define I2C_SDA_GPIO               4           /* ADXL345 SDA -> GPIO4 */
#define DHT11_DATA_GPIO            6           /* DHT11 DATA -> GPIO6 */
#define I2C_CLK_HZ                 100000      /* I2C 标准模式：100 kHz */

/* 编译开关：打点验证阶段开 PERF_STAT，24h 最终稳定性测试时关闭高频打印 */
#define DEBUG_LOG                  0
#define PERF_STAT                  1

/* 联网配置：只保留占位符，真实凭据请通过 idf.py menuconfig 或环境变量注入 */
#define WIFI_SSID                  "YOUR_WIFI_SSID"
#define WIFI_PASS                  "YOUR_WIFI_PASSWORD"
#define MQTT_BROKER_URI            "mqtt://broker.emqx.io:1883"
#define MQTT_TOPIC                 "bishi/health/001"
#define MQTT_CLIENT_ID             "ble_mesh_health_node_01"

#endif /* __CONFIG_H__ */
