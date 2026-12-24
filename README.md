# 基于 BLE Mesh 与边缘智能的工业设备健康监测系统设计

> 一句话说明：以 ESP32-S3 + FreeRTOS 为核心，采集 ADXL345 三轴振动，在边缘端提取 RMS / 峰值并完成三级阈值判定，通过 BLE Mesh 自组网与 MQTT 上云；DHT11 双任务实验与 Web 看板为扩展模块。

## 系统架构

```mermaid
graph LR
    A["ADXL345 三轴加速度<br/>I2C 100kHz / 100Hz"] --> B["采集节点 ESP32-S3<br/>自动识别角色"]
    B --> C["边缘特征提取<br/>RMS + 峰值"]
    C --> D["三级阈值判定<br/>正常 / 预警 / 异常"]
    D --> E["BLE Mesh Vendor Model<br/>组地址 0xC000"]
    E --> F["网关 ESP32-S3<br/>仅网关启用 WiFi"]
    F --> G["MQTT Broker<br/>bishi/health/001"]
    G --> H["mqtt.py 订阅端<br/>Web 看板（预留）"]
    I["DHT11 温湿度<br/>双任务实验"] -. "最终 Mesh 固件未接入" .-> B
```

> 当前 BLE Mesh 中继关闭（Relay disabled），两块板在同一 Mesh 网络内通信。

## 技术栈

| 层级 | 技术 |
|---|---|
| MCU / 系统 | ESP32-S3、ESP-IDF v5.1.4、FreeRTOS |
| 传感器与总线 | I2C（ADXL345）、单总线（DHT11，实验模块） |
| 边缘算法 | 三轴向量模长、RMS、峰值、三级阈值分级告警 |
| 组网与上云 | BLE Mesh 自组网（中继当前关闭）、MQTT |
| 数据消费端 | Python MQTT 订阅脚本；Web 看板预留 |

## 关键设计决策（面试高频）

1. **为什么采集节点不连 WiFi，只有网关上云**：节点之间使用 BLE Mesh，满足项目对无线通信技术的要求；网关负责 WiFi/MQTT 上行，采集节点不依赖路由器，降低节点复杂度与功耗。
2. **为什么同时算 RMS 与峰值**：RMS 反映整体振动能量，对瞬时冲击不敏感；峰值捕捉短时冲击。设备出现磕碰、卡滞时，常见现象是 RMS 平稳而峰值显著抬升，单看任一指标都可能漏判。
3. **为什么在边缘做判定**：本地完成特征提取和阈值判断，不依赖云端往返；Mesh 只上传状态与特征值，减少无效数据。
4. **为什么两块板烧同一份固件**：通过探测 ADXL345 的 DEVID 寄存器自动区分角色，避免烧错程序；接了传感器就是采集节点，没接传感器就是网关。

## 引脚与外设映射

| 外设 | 引脚 / 总线 | 参数 | 备注 |
|---|---|---|---|
| ADXL345 | SDA=GPIO4 / SCL=GPIO5（I2C） | 100kHz，100Hz，量程 ±16g，地址 `0x53` | 三轴振动，DEVID=`0xE5` |
| DHT11 | GPIO6（单总线） | 2s 周期 | 双任务实验已验证；最终 Mesh 固件未接入 |
| BLE Mesh | 片上射频 | 2 节点，Relay 关闭，TTL=7 | 组地址 `0xC000` |
| 串口调试 | 板载 USB Type-C（USB Serial/JTAG） | 115200 bps | 原生 USB 无 DTR/RTS 自动复位 |

详细接线与上拉说明见 `docs/引脚与外设映射表.md`。

## 编译与烧录

```bash
# 环境：ESP-IDF v5.1.4（Python 3.11）
cd firmware
idf.py set-target esp32s3
idf.py build
idf.py -p COM5 flash monitor
```

Windows 下也可使用 `firmware/build.bat`、`flash_manual.bat`、`monitor.bat`。烧录前按住 BOOT，按一下 RESET，松开 BOOT。

> 本地编译建议把仓库放在纯英文路径（例如 `D:\bishi\git_upload`）。ESP-IDF 工具链在中文路径下可能无法正确读取 `sdkconfig.defaults`，导致配置失败。

配置项统一在 `firmware/main/config.h` 中修改，`main.c` 已引用该文件。公开仓库中的 Wi-Fi 为占位符，本地编译前请填写自己的 2.4GHz Wi-Fi。

**注意：仓库中不得提交真实 Wi-Fi 密码或生产环境密钥。**

## 实测结果（待 24h 连续压测后补填）

| 指标 | 实测值 | 测试方法 |
|---|---|---|
| 采样频率 / 周期抖动 | ____ Hz / ±____ μs | 相邻采样时间戳打点 |
| RMS+峰值单次计算耗时 | ____ μs | `esp_timer_get_time()` 1000 次均值 |
| 任务栈高水位（采集 / 上报） | ____ B / ____ B | `uxTaskGetStackHighWaterMark()` |
| 堆最小剩余 | ____ KB | 每 10 分钟记录一次 |
| BLE Mesh 节点数 / 距离 / 跳数 | ____ / ____ m / ____ 跳 | 空旷与隔墙实测；当前中继关闭 |
| 24h 上报丢包率 | ____ % | 串口序列号统计（`tests/serial_stat.csv`） |
| 断链自动重连耗时 | ____ s | 关断节点 / Broker 计时 |
| MQTT 端到端延迟 | ____ ms | 报文时间戳对比 |
| 连续运行 / 看门狗复位次数 | ____ h / ____ 次 | 24h 通电记录 |
| 三级阈值（RMS / 峰值 / 温度） | ____ | 见 `docs/阈值表.md` |

> 当前固件尚未加入 `seq` 和 `[STAT]` 打点，压测前请按 `docs/压测说明.md` 增加对应日志字段。

## 问题与解决

### 1. 原生 USB 下载无 DTR/RTS 自动复位

- **现象**：烧录时一直卡在 `Waiting for download...`。
- **定位过程**：换串口、降低波特率后仍超时，设备管理器端口正常。
- **根因**：开发板使用原生 USB，没有连接到 USB-UART 芯片的 DTR/RTS 自动复位信号。
- **修复方式**：按住 BOOT，按一下 RESET，松开 BOOT 后再烧录。
- **验证与预防**：烧录成功后可正常启动；仓库提供 `flash_manual.bat` 提示手动进入下载模式。

### 2. 分区表 BOM 导致 NVS 初始化失败

- **现象**：修改分区表后设备反复重启，日志出现 `ESP_ERROR_CHECK failed 0x105`。
- **定位过程**：检查分区地址与大小正常，但首行分区名被解析成异常字符。
- **根因**：`partitions.csv` 带 UTF-8 BOM，首行 `nvs` 被解析成 `﻿nvs`。
- **修复方式**：删除 BOM，保存为 UTF-8 无 BOM，重新编译并烧录。
- **验证与预防**：NVS 初始化恢复正常；仓库中的 `partitions.csv` 已保存为无 BOM 格式。

## 目录结构

```text
├── .gitignore
├── README.md
├── docs/
│   ├── 编译与烧录说明.md
│   ├── 系统框图.md
│   ├── 引脚与外设映射表.md
│   ├── 阈值表.md
│   ├── 问题与解决.md
│   └── 压测说明.md
├── firmware/
│   ├── CMakeLists.txt
│   ├── sdkconfig.defaults
│   ├── partitions.csv
│   ├── build.bat
│   ├── flash_manual.bat
│   ├── monitor.bat
│   └── main/
│       ├── CMakeLists.txt
│       ├── board.c
│       ├── board.h
│       ├── config.h
│       └── main.c
├── tools/
│   ├── mqtt.py
│   ├── serial_stress_test.py
│   └── requirements.txt
├── tests/
│   └── README.md
└── media/
    └── README.md
```

## 演示

- 系统框图：`docs/系统框图.md`
- 引脚与接线：`docs/引脚与外设映射表.md`
- MQTT 订阅：`tools/mqtt.py`
- 实物照片与看板截图：`media/`（待补）
- 24h 稳定性统计：`tests/serial_stat.csv`（压测后生成）
