# OpenUPS-ESP32S3

基于 ESP32-S3 的智能锂电池 UPS 控制系统（2.0 版固件，ESP-IDF 实现），使用 BQ24780S/BQ24800 充电管理芯片与 BQ76920 电池监控芯片实现 BMS 管理，支持 3-5 串锂离子/磷酸铁锂电池，12-19V 宽电压输入。

An intelligent lithium battery UPS control system based on ESP32-S3 (firmware 2.0, ESP-IDF implementation), using BQ24780S/BQ24800 charger IC and BQ76920 battery monitor IC for BMS management, supporting 3-5 cell Li-ion/LiFePO4 batteries with 12-19V wide voltage input.

> **为什么不用铅酸 UPS？** 铅酸 UPS 待机功耗 10W+，体积笨重。本项目面向小功率主机、NAS、软路由、网络设备等场景，锂电池方案更小巧、更省电、更安静。
> **Why not lead-acid UPS?** Lead-acid UPS has 10W+ standby power consumption and bulky size. This project targets low-power hosts, NAS, soft routers, and network devices — lithium battery solutions are smaller, more energy-efficient, and quieter.

> **安全性设计** 项目从电池管理与状态透明两方面降低风险。管理上不采用持续浮充，可设定充电起止 SOC（默认 40%–80%）、充电电压与电流上限及定时充电窗口，并使用 BQ76920 与 BQ24780S/BQ24800 等精度较高的管理芯片。状态上通过 Web、MQTT/Home Assistant 与米家公开遥测数据和告警信息。电池长期保持在中间电量区间，可显著减少循环次数。
> **Safety Design** The project reduces risk through battery management and transparent status reporting. Instead of continuous float charging, it provides configurable charge start/stop SOC (40%–80% by default), voltage/current limits, and scheduled charging windows, using BQ76920 and BQ24780S/BQ24800 management ICs. Telemetry and alerts are exposed via the Web UI, MQTT/Home Assistant, and Xiaomi Home. Keeping the battery in the mid-SOC range greatly reduces cycle count.

> **电池化学体系选择** 本项目支持三元锂（NCM，默认）与磷酸铁锂（LiFePO4）。三元锂的 OCV-SOC 曲线斜率较明显，更适用于长期浅充浅放场景下的电量估算。磷酸铁锂电压平台平坦，浅循环中库仑计的累计误差难以通过 OCV 消除，因此固件为 LFP 单独实现了以库仑计为主、满电/空电锚点校准的 `BMS_LFP` 算法；锚点之间不进行 SOH 学习，首次使用需要完成锚点校准。综合浅充浅放的使用方式，默认推荐三元锂。
> **Battery Chemistry Selection** Both ternary lithium (NCM, default) and LiFePO4 are supported. NCM has a steeper OCV-SOC slope, which suits long-term shallow charge/discharge estimation. LiFePO4 has a flat voltage plateau where accumulated coulomb-counter error cannot be corrected by OCV; the firmware therefore provides a dedicated `BMS_LFP` algorithm based on coulomb counting with full/empty anchor calibration, without SOH learning between anchors. First use requires anchor calibration. NCM remains the default recommendation for shallow-cycle UPS use.

> **怎么接入米家？** 主板原生伪装成领普智能温湿度计 KS2（KS2BB），通过 MiBeacon 加密蓝牙广播上报，无需任何额外硬件：电池温度→温度、SOC→湿度、SOH→电量；另外**断电→单击、市电恢复→双击、告警(警告/故障)→长按**三个按键事件帧可直接作为米家自动化的触发条件。BLE 栈按需管理：**未绑定**时仅在配对窗（Web 页"开启配对 2 分钟"）与事件窗（断电/恢复/告警快播）期间启动，窗满即拆除，不占用 RAM；**绑定后** BLE 栈常驻并以 15 秒间隔更新遥测帧，米家曲线延迟约 15 秒，且修复了固件 1.x 上广播断断续续的问题。旧方案（拆掉米家温湿度计上的传感器，经 I2C 连接主板，系统模拟 SHTC3 Slave 把电池温度和 SOC 用湿度字段传给温湿度计）仍然保留，可与新方案并存，但已不推荐。协议实现移植自开源项目 [miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)，详见[致谢](#致谢)。详见[版本说明](#版本说明)。
> **How to integrate with Xiaomi Home?** The mainboard natively spoofs a Linptech Smart Temperature/Humidity Monitor KS2 (KS2BB) and reports via encrypted MiBeacon BLE advertising, no extra hardware needed: battery temp→Temp, SOC→Humidity, SOH→Battery; plus **power loss→click, power restore→double-click, alert(warning/fault)→long-press** button events that directly trigger Mi Home automations. The BLE stack is managed on demand: when **unbound** it is only up during the pairing window (2-minute web button) and event windows (power loss/restore/alert broadcasts), then torn down, freeing all RAM; when **bound** the stack stays resident and updates telemetry frames every 15 seconds (Mi Home curves lag ~15 s), fixing the intermittent advertising of the 1.x era. The legacy solution (remove the sensor from a Xiaomi monitor, wire it via I2C; the system emulates an SHTC3 slave feeding battery temperature and SOC through the humidity field) is still supported but no longer recommended. The protocol stack is ported from [miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk); see [Acknowledgments](#acknowledgments) and [Version Notes](#version-notes).

> **电池的选择** UPS 多数时间处于待机状态，每年仅充放数次，无须使用全新电池，但应选用可靠的电芯。家庭设备中淘汰下来的电池（吸尘器、扫地机器人、洗地机、手电钻等）可在核对状态后梯次利用。使用前应尽量将各节电芯充至电压一致；BQ76920 内置均衡速度较慢（约 20mV/天），大容量电池组建议增加外部均衡电路。
> **Battery selection** UPS units are mostly idle and only cycle a few times per year; new cells are unnecessary, but reliable cells are. Retired batteries from household devices (vacuums, robot vacuums, floor washers, power drills) can be repurposed after verification. Charge all cells to matching voltages before use — the BQ76920's built-in balancing is slow (about 20 mV/day); for large-capacity packs, add external balancing circuitry.

## 功能特性
## Features

### 核心功能
### Core Features

- **USB HID UPS** — ESP32-S3 原生 USB 接口（VID `0x051D` / PID `0x0002`，TinyUSB HID），Windows/macOS/Linux 识别为标准 UPS，上报剩余容量、运行时间、PresentStatus 与电压；SOC<15% 置低容量位、SOC<3% 置关机预警位，由主机决定关机动作
- **USB HID UPS** — ESP32-S3 native USB interface (VID `0x051D` / PID `0x0002`, TinyUSB HID), recognized as a standard UPS by Windows/macOS/Linux; reports remaining capacity, run time to empty, PresentStatus, and voltage; sets low-capacity bit below 15% SOC and shutdown-imminent bit below 3% SOC for host-side shutdown
- **充放电管理** — BQ24780S/BQ24800 充电控制，默认 SOC 40%–80% 启停、SOC 80% 以上线性降流至 100mA、5–55°C 充电温度门控、最多 5 组跨午夜周计划充电窗口、混合供电与 BQ24800 升压目标电压设定
- **Charge/Discharge Management** — BQ24780S/BQ24800 charging control with default 40%–80% SOC start/stop, linear current taper to 100 mA above 80% SOC, 5–55 °C charge temperature gating, up to 5 cross-midnight weekly windows, hybrid power, and BQ24800 boost target voltage
- **电池管理** — BQ76920 监控；NCM/LFP 双化学体系（`BMS_NCM` / `BMS_LFP`）、库仑计 SOC、锚点校准、SOH 学习、自动均衡、多重保护（OV/UV/OCD/SCD/OT/UTC）、运输模式、NVS 学习数据持久化
- **Battery Management** — BQ76920 monitoring; NCM/LFP chemistry classes (`BMS_NCM` / `BMS_LFP`), coulomb-counter SOC, anchor calibration, SOH learning, auto-balancing, multiple protections (OV/UV/OCD/SCD/OT/UTC), ship mode, NVS persistence of learned data
- **Web 仪表盘** — 原生 SPA 前端（源码在 `ui/`，gzip 嵌入固件），中英文切换（NVS 持久化），登录认证（SHA-256 口令、Cookie 会话或 Basic Auth、登录限流），WebSocket 实时推送（握手期鉴权）
- **Web Dashboard** — Native SPA frontend (sources in `ui/`, gzip-embedded in firmware), Chinese/English i18n (NVS-persisted), login authentication (SHA-256 password, Cookie session or Basic Auth, login rate limiting), real-time WebSocket updates (handshake-time auth)
- **OTA 固件更新与自动回滚** — 网页上传 `.bin` 固件至 `POST /firmware`，校验项目标识前缀后双分区升级；新固件启动后进入试验证状态，系统持续健康评估，宽限期结束仍不健康则自动回滚到原分区
- **OTA with Automatic Rollback** — Web `.bin` upload to `POST /firmware` with project identifier check and dual-partition upgrade; the new image boots in a pending-verify trial state under continuous health evaluation and auto-rolls back if still unhealthy after the grace period
- **崩溃取证** — 64KB flash coredump 分区（ELF 格式、CRC32 校验），panic/WDT 复位后 `GET /api/coredump` 可流式下载崩溃现场，下载即擦除；SPIFFS 按日文件日志（默认仅写文件，敏感字段自动脱敏）
- **Crash Forensics** — 64 KB flash coredump partition (ELF format, CRC32-checked); after panic/WDT resets, `GET /api/coredump` streams the crash scene and erases it on download; daily SPIFFS file logs (file-only by default, sensitive fields redacted)
- **MQTT 集成** — Home Assistant 自动发现（传感器、二进制传感器与可控实体），availability 在线/离线保留消息，指数退避重连，命令严格解析，端口 8883 时启用 TLS 证书校验
- **MQTT Integration** — Home Assistant auto-discovery (sensors, binary sensors, controllable entities), retained online/offline availability message, exponential reconnect backoff, strict command parsing, TLS with certificate verification on port 8883
- **Webhook 告警** — 最多 5 个端点 × 每端点 3 个触发器，32 条预置告警模板，值阈值与状态变化触发、迟滞去抖、触发/解除投递生命周期、失败重试、HTTPS 证书校验，配置保存在 SPIFFS
- **Webhook Alerts** — up to 5 endpoints × 3 triggers each, 32 preset alert templates, value-threshold and state-change triggers with hysteresis, trigger/resolve delivery lifecycle, retries, HTTPS certificate verification, SPIFFS config persistence
- **Prometheus 监控** — `/metrics` 端点（免认证），可直接接入 Grafana
- **Prometheus Monitoring** — `/metrics` endpoint (no auth), directly compatible with Grafana
- **米家集成** — 本机伪装领普温湿度计 KS2，MiBeacon 加密广播直连米家（温度/SOC/SOH 三路映射 + 断电/恢复/告警按键事件触发自动化），绑定后 BLE 常驻、15 秒帧更新；另保留拆机 I2C 桥接旧方案（已不推荐）
- **Xiaomi Home Integration** — Spoofs the Linptech KS2 thermometer via encrypted MiBeacon advertising (temp/SOC/SOH + power loss/restore/alert events); resident BLE stack with 15-second frames once bound; legacy disassembled-monitor I2C bridge retained (no longer recommended)
- **配置可靠性** — NVS 配置双槽 CRC32 快照、整体校验整体生效；SPIFFS 挂载失败不自动格式化；Webhook 配置临时文件 + 备份三级回退
- **Config Reliability** — Dual-slot CRC32 NVS snapshots with all-or-nothing validation; SPIFFS mount failure never auto-formats; webhook config uses temp-file + backup three-level fallback

### 保护机制
### Protection Mechanisms

| 保护类型 / Protection Type | 说明 / Description |
|---|---|
| 过压保护 (OV) | 单体电压超阈值，切断充电 FET |
| Overvoltage Protection (OV) | Cell voltage exceeds threshold, charging FET cut off |
| 欠压保护 (UV) | 单体电压低于阈值，切断放电 FET |
| Undervoltage Protection (UV) | Cell voltage below threshold, discharging FET cut off |
| 过流保护 (OCD) | 放电电流超限 |
| Overcurrent Protection (OCD) | Discharge current exceeds limit |
| 短路保护 (SCD) | 短路快速响应 |
| Short Circuit Protection (SCD) | Fast short-circuit response |
| 过温保护 | 板载 + 环境温度双重检测，恢复需低于阈值 10°C |
| Overtemperature Protection | Board + ambient temperature dual detection; recovery requires 10 °C below threshold |
| 充电温度门控 | 电池温度低于 5°C 或高于 55°C 停止充电，恢复迟滞 2°C |
| Charge Temperature Gating | Charging stops below 5 °C or above 55 °C, with 2 °C recovery hysteresis |
| 充电超时 | 防止异常长时间充电 |
| Charge Timeout | Prevents abnormal prolonged charging |
| I2C 通信丢失 | 连续 5 次失败后置位芯片故障并冻结最后一次有效读数 |
| I2C Communication Loss | Sets chip fault after 5 consecutive failures and freezes the last valid readings |
| 系统状态机 | INIT → NORMAL → WARNING → CRITICAL 四级状态管理 |
| System State Machine | INIT → NORMAL → WARNING → CRITICAL four-level state management |

## 版本说明
## Version Notes

> **两套独立的版本号**：**固件版本**指软件（1.x = Arduino 框架实现，2.0 = ESP-IDF 框架实现）；**硬件板级版本**指电路板（v1 = 开发板板型，v2 = 贴片板板型）。两者互不对应：固件 2.0 同时支持 v1 与 v2 两种板型；v2 贴片板在固件 2.0 发布之前一直运行固件 1.x。本文档中"1.x / 2.0"一律指固件，"v1 / v2 板型"一律指硬件。
> **Two independent version lines**: *firmware versions* denote software (1.x = Arduino-based, 2.0 = ESP-IDF-based); *hardware board revisions* denote PCBs (v1 = dev-board design, v2 = SMT-board design). They do not map onto each other: firmware 2.0 supports both board revisions, and v2 boards ran firmware 1.x long before 2.0 existed. Throughout this document, "1.x / 2.0" always refers to firmware, and "v1 / v2 board" always refers to hardware.

### 固件 2.0 与 1.x 的区别
### Differences between firmware 2.0 and 1.x

**2.0 是固件框架的整体迁移**：1.x 固件基于 Arduino 框架（ESP32 core 3.3.x + 第三方 Arduino 库），2.0 整体移植到 **ESP-IDF 5.5.x**，功能与 1.x 末版（v1.5.16）对齐并在此基础上继续增强。功能行为、Web/API、分区布局与 1.x 兼容，已运行 1.x 的设备可直接通过网页 OTA 升级到 2.0（固件标识前缀 `SIG:OPENUPS-ESP32S3:VER:` 一致）。

**2.0 is a full framework migration**: the 1.x firmware was built on the Arduino framework (ESP32 core 3.3.x plus third-party Arduino libraries); 2.0 is ported wholesale to **ESP-IDF 5.5.x**, feature-aligned with the final 1.x release (v1.5.16) and extended further. Behavior, Web/API, and the partition layout remain compatible with 1.x, and devices running 1.x can upgrade to 2.0 directly via web OTA (the identifier prefix `SIG:OPENUPS-ESP32S3:VER:` is unchanged).

相对 1.x 的主要更新（Relative to 1.x, the main changes are）：

- **框架与依赖** — ESP-IDF 5.5.x + NimBLE（启用静态转动态堆分配，这是 BLE 栈反复开关的安全前提）+ esp_http_server + esp-mqtt + TinyUSB HID；唯一外部托管组件为 `espressif/esp_tinyusb`，由 IDF 组件管理器自动拉取，不再需要手工安装 Arduino 库
  **Framework and dependencies** — ESP-IDF 5.5.x with NimBLE (static-to-dynamic heap conversion enabled, the safety prerequisite for repeated BLE stack teardown), esp_http_server, esp-mqtt, and TinyUSB HID; the only managed external component is `espressif/esp_tinyusb`, fetched automatically by the IDF component manager — no manual Arduino library installation
- **OTA 自动回滚** — 升级后的新固件以试验证状态启动，启动 15 秒起持续重评系统健康，60 秒宽限期结束仍不健康则自动回滚原固件；无可用回滚分区时降级运行并记录日志
  **OTA auto-rollback** — the upgraded image starts as pending-verify; health is re-evaluated from 15 s after boot, and the device auto-rolls back if still unhealthy after the 60 s grace period; degraded operation is logged when no rollback image is available
- **崩溃取证升级** — 1.x 的 RTC 内存崩溃环形缓冲升级为 flash coredump（ELF 全量现场 + CRC32），`GET /api/coredump` 下载即擦除；`/api/diag` 增加米家频控（fcnt）字段便于排查广播问题
  **Crash forensics** — the 1.x RTC-memory ring buffer is replaced by a flash coredump (full ELF scene + CRC32), downloadable with erase-on-read via `GET /api/coredump`; `/api/diag` adds MiBeacon flow-control (fcnt) fields for advertising diagnostics
- **米家 BLE 策略改进** — 绑定后 BLE 栈常驻、遥测帧 7 秒→15 秒，消除固件 1.x 潮汐制下米家曲线断断续续的问题；未绑定态窗口到期后真正拆除协议栈，零占用
  **Improved Mi Home BLE policy** — once bound, the stack stays resident with frames every 15 s (was 7 s), eliminating the intermittent Mi Home curves of the 1.x duty-cycled design; when unbound, the stack is fully torn down after each window
- **前端重建** — Web 界面重写为三个原生文件（`ui/index.html` / `app.js` / `app.css`），构建脚本以字节稳定方式 gzip 嵌入固件；Playwright 前端测试以 mock 后端驱动真实页面
  **Rebuilt frontend** — the web UI is rewritten as three native files (`ui/index.html` / `app.js` / `app.css`), gzip-embedded into the firmware byte-stably by the build script; Playwright tests drive the real pages against a mocked backend
- **主机侧单元测试** — `tests/` 下的主机测试将 `main/` 源码在 PC 上用 g++（C++20，ASan + UBSan）编译运行，覆盖 core、BMS、充电器、配置、HTTP、通知、电源、USB、米家各模块；发布脚本校验镜像结构、分区表与 1.x 的一致性并生成整盘镜像与 SHA256SUMS
  **Host unit tests** — `tests/` compiles the `main/` sources on the PC with g++ (C++20, ASan + UBSan), covering the core, BMS, charger, config, HTTP, notify, power, USB, and Xiaomi modules; the release script validates image structure and partition-table parity with 1.x and emits a merged factory image plus SHA256SUMS

### v1 与 v2 硬件区别
### Differences between v1 and v2 Hardware

硬件板级的迭代在固件 1.x 时期即已完成，2.0 固件原样继承对两种板型的支持。**v2 贴片板与 v1 开发板板型共用同一套 2.0 固件**：启动时由 `detectBoardRevision()` 根据 GPIO47 的上下拉状态自动识别板级版本，v1 保留 GPIO48 的 RGB 灯，v2 将 GPIO47/GPIO48 用作米家传感器桥接的 I2C Slave。
Board revisions were finalized during the firmware 1.x era, and firmware 2.0 inherits support for both. **The v2 SMT board and the v1 dev-board design share one 2.0 firmware**: `detectBoardRevision()` detects the board revision at boot from the pull-up/pull-down state of GPIO47; v1 keeps the GPIO48 RGB LED, while v2 uses GPIO47/GPIO48 as the I2C slave for the Xiaomi sensor bridge.

v2 与 v1 最大的区别是从开发板换成了贴片模块，去掉了一个 USB 口，缩小了整体体积。
The biggest difference between v2 and v1 is switching from a development board to a SMT module, removing one USB port, and reducing overall size.

v1 与 v2 都支持 **BQ24780S** 与 **BQ24800**，两者引脚兼容。区别是 BQ24800 支持升压输出，可在市电掉电时维持设定的输出电压。
Both v1 and v2 support **BQ24780S** and **BQ24800**, which are pin-compatible. BQ24800 additionally supports boost output to maintain a configured output voltage during power loss.

> v2 采用 **4 层板**，另有 6 层板打样版本作为历史版本保留。硬件设计文件（原理图/PCB/Gerber/BOM）位于 `hardware/v2/` 目录。
> v2 uses a **4-layer PCB**; a 6-layer prototype was also fabricated and is kept as a historical revision. Hardware design files (schematic/PCB/Gerber/BOM) are in the `hardware/v2/` directory.

### 首次下载程序
### First-Time Programming

启动时按住 **BOOT** 按键（从上到下第二个按钮），再按第三个按钮 **REBOOT**，即可进入下载模式。之后都可以直接通过网页 OTA 更新；已运行 1.x 固件的设备直接在网页上传 2.0 的 OTA 镜像 `openups-2.0.0-ota.bin` 即可跨版本升级。
Hold the **BOOT** button (second button from top) during startup, then press the third button **REBOOT** to enter download mode. Afterwards, updates can be done directly via web OTA; devices already running 1.x can cross-grade by uploading the 2.0 OTA image `openups-2.0.0-ota.bin` on the web page.

### 焊接提示
### Soldering Tips

焊接板子时，**LDO 5V→3.3V 先不要焊**，先确认 5V 供电正常后再焊上去，以免 5V 异常时损坏 3.3V 后级芯片。
When soldering the board, **do not solder the LDO 5V→3.3V first** — verify 5V power before soldering it to avoid damaging downstream 3.3V chips.

## 硬件
## Hardware

### 关键参数
### Key Specifications

| 参数 / Parameter | 值 / Value |
|---|---|
| 输入电压 | 12-19V DC |
| Input Voltage | 12-19V DC |
| 充电电流 | 最高 8128mA（BQ24780S/BQ24800） |
| Charge Current | Up to 8128mA (BQ24780S/BQ24800) |
| 放电电流 | 最高 20A |
| Discharge Current | Up to 20A |
| 输入电流 | 最高 8064mA |
| Input Current | Up to 8064mA |
| 电池类型 | 3-5 串 Li-ion / LiFePO4 |
| Battery Type | 3-5 cell Li-ion / LiFePO4 |
| 电流采样电阻 | 10mΩ（充电侧）/ 5mΩ（放电侧） |
| Current Sense Resistor | 10mΩ (charge side) / 5mΩ (discharge side) |
| I2C 总线 | GPIO11(SDA) / GPIO12(SCL)，100kHz |
| I2C Bus | GPIO11(SDA) / GPIO12(SCL), 100kHz |

### 输出特性说明
### Output Characteristics

这个 UPS 本质上是**电源直通输出**，不具备变压、稳压功能，但可以在电源输出不足的时候，由电池来一起混合输出。当电源掉电的时候，输出的电压实际上就是电池本身的电压，这一点要注意。当然，现在的光猫、路由器、小主机本质上也是宽电压设备，比如 12V 的设备，9-13V 也没什么问题。
This UPS is essentially a **pass-through power output** without voltage conversion or regulation, but it can hybrid-output with the battery when the power supply is insufficient. When power fails, the output voltage is actually the battery's own voltage — keep this in mind. Of course, modern ONTs, routers, and mini PCs are typically wide-voltage devices; for example, a 12V device works fine at 9-13V.

主控 BQ24780S 是可以直接换成 **BQ24800** 的，两者引脚兼容。BQ24800 支持设定一个目标电压，可以让电池升压输出，从而在电源掉电时维持稳定的输出电压。v1 与 v2 均支持 BQ24800（详见[版本说明](#版本说明)）。
The main charger BQ24780S can be directly replaced with **BQ24800** — they are pin-compatible. BQ24800 supports setting a target voltage, enabling boost output from the battery to maintain stable output voltage during power loss. Both v1 and v2 support BQ24800 (see [Version Notes](#version-notes)).

### ESP32 开发板（v1）
### ESP32 Development Board (v1)

v1 使用 **ESP32-S3 N16R8** 版本的开发板（16MB Flash / 8MB PSRAM）。插入时**注意核对引脚排列和插入方向**，反接可能损坏开发板或主板。
v1 uses the **ESP32-S3 N16R8** development board (16MB Flash / 8MB PSRAM). **Verify pin arrangement and insertion direction** — reverse insertion may damage the board or mainboard.

> v2 使用贴片模块，无需开发板，详见[版本说明](#版本说明)。
> v2 uses an SMT module, no development board needed. See [Version Notes](#version-notes).

### 电池夹选择
### Battery Holder Selection

电池组有条件的**尽量选择直接点焊成组**，接触电阻最小、最可靠。
If possible, **directly spot-weld battery packs** — this provides the lowest contact resistance and highest reliability.

如果使用电池夹，建议如下：
If using battery holders, the recommendations are as follows:

| 类型 / Type | 材质 / Material | 优缺点 / Pros/Cons |
|---|---|---|
| 插针电池夹 | 钢片 | 夹持力强，但**过紧**，拆装困难 |
| Pin battery holder | Steel | Strong grip, but **too tight**, difficult to install/remove |
| 贴片电池夹 | 铜材质 | 导电好，但**过松**，接触不可靠 |
| SMT battery holder | Copper | Good conductivity, but **too loose**, unreliable contact |
| **贴片铜弹片 + 螺旋弹簧**（推荐） | 黄铜/紫铜 | 导电好，弹簧提供足够的回弹力，**推荐方案** |
| **SMT copper spring + coil spring** (Recommended) | Brass/Copper | Good conductivity, spring provides sufficient rebound force, **recommended solution** |

推荐方案：[贴片铜弹片](https://item.taobao.com/item.htm?id=833701074625) + 线径 0.8mm × 外径 5mm × 长度 50mm 的螺旋弹簧配合使用。弹片负责导电，弹簧负责提供夹持力。
Recommended: [SMT copper spring](https://item.taobao.com/item.htm?id=833701074625) + coil spring (wire diameter 0.8mm × outer diameter 5mm × length 50mm). The copper spring handles conductivity, the coil spring provides clamping force.

> **不建议使用钢片电池夹**，夹持力过大容易损伤电池外壳；纯铜弹片弹力不足，需要搭配螺旋弹簧。
> **Not recommended: steel battery holders** — excessive clamping force can damage battery casing; pure copper springs lack sufficient elasticity and need coil spring pairing.

### 硬件注意事项
### Hardware Notes

- **电池选择** — 电池最好选择品质一致的，并保证初始电压一致。BQ76920 内置的平衡速度极慢，每天大概 20mV 不到。如果是大容量电池，要考虑在线路上增加外部平衡电路，BQ76920 也是支持的
- **Battery Selection** — Choose batteries with consistent quality and matching initial voltages. The BQ76920's built-in balancing is extremely slow, about 20mV per day. For large-capacity batteries, consider adding external balancing circuits on the lines — BQ76920 supports this
- **R27、R66** — 正常情况下**不需要焊接**，这两个电阻用于选择 NTC 与隔离 I2C 芯片的供电源
- **R27, R66** — Normally **do not need soldering** — these resistors select the power source for NTC and isolated I2C chip
- **I2C 隔离芯片** — PCB 设计使用 ISO1640BDR，也可以更换为 ISO1540DR。虽然 ISO1640 标称支持热拔插而 ISO1540 不支持，但实测 ISO1540DR 同样可以正常工作
- **I2C Isolation Chip** — PCB designed for ISO1640BDR, can also use ISO1540DR. Although ISO1640 nominally supports hot-swap while ISO1540 doesn't, testing shows ISO1540DR works fine
- **SW_activate 按键** — 电池刚接入或 BQ76920 进入运输模式后，需要按下此按键一次激活芯片
- **SW_activate Button** — After battery connection or when BQ76920 enters ship mode, press this button once to activate the chip
- **SW_reset 按键** — 长按数秒进入 WiFi AP 模式（重置网络）；开机时持续按住则重新进入配置模式
- **SW_reset Button** — Hold for several seconds to enter WiFi AP mode (reset network); hold during startup to re-enter configuration mode
- **H6、H7 跳线** — 使用 3S 电池需短接 H6，4S 电池需短接 H7（取决于电池串数），**请务必仔细确认后再上电**
- **H6, H7 Jumpers** — Short H6 for 3S batteries, short H7 for 4S batteries (depends on cell count), **please verify carefully before powering on**
- **LDO 焊接顺序（v2）** — 焊接板子时，LDO 5V→3.3V **先不要焊**，先确认 5V 供电正常后再焊上去，以免损坏芯片
- **LDO Soldering Order (v2)** — When soldering, **do not solder LDO 5V→3.3V first** — verify 5V power is normal before soldering to avoid chip damage
- **v1 飞线** — 电池正极与下方的 R010 检流电阻之间需要额外焊接一根导线，用于扩充导电能力，背面的 PCB 走线负载能力不够
- **v1 Wire Jumper** — An additional wire must be soldered between the battery positive terminal and the R010 sense resistor below to supplement conductivity — the backside PCB trace capacity is insufficient
- PCB 设计文件位于 `hardware/` 目录（EasyEDA Pro 格式），v2 设计文件在 `hardware/v2/`
- PCB design files are in the `hardware/` directory (EasyEDA Pro format), v2 design files in `hardware/v2/`
- 3D 打印外壳基于贴片电路板设计，文件位于 `hardware/ups外壳.stl` 等格式
- 3D printed enclosure is designed for the SMT board; files available in `hardware/ups外壳.stl` and other formats

### 引脚定义
### Pin Definitions

<details>
<summary>点击展开完整引脚表 / Click to expand full pin table</summary>

| 功能 / Function | GPIO | 说明 / Description |
|---|---|---|
| **I2C** | | |
| I2C_SDA | 11 | I2C 数据线 / I2C data line |
| I2C_SCL | 12 | I2C 时钟线 / I2C clock line |
| **BQ24780S/BQ24800** | | |
| ACOK | 13 | 电源适配器接入检测 / Power adapter detection |
| PROCHOT# | 14 | 芯片报警状态 / Chip alert status |
| TB_STAT# | 15 | 混合供电状态 / Hybrid power status |
| IADP | 1 | 输入电流 ADC / Input current ADC |
| IDCHG | 2 | 放电电流 ADC / Discharge current ADC |
| PMON | 9 | 系统功率监控 ADC / System power monitor ADC |
| **BQ76920** | | |
| ALERT | 16 | 电池管理报警中断 / Battery management alert interrupt |
| I2C_VCC | 6 | I2C 隔离芯片供电控制 / I2C isolation chip power control |
| **电压/温度 / Voltage/Temperature** | | |
| INPUT_VOLTAGE | 4 | 输入电压（1:10 分压） / Input voltage (1:10 divider) |
| BATTERY_VOLTAGE | 5 | 电池电压（1:10 分压） / Battery voltage (1:10 divider) |
| BOARD_TEMP | 7 | 板载温度（NTC 10K） / Board temperature (NTC 10K) |
| ENV_TEMP | 8 | 环境温度（NTC 10K） / Environment temperature (NTC 10K) |
| TEMP_POWER | 21 | NTC 供电使能 / NTC power enable |
| **LED 指示 / LED Indicators** | | |
| POWER_LED | 42 | 电源指示灯 / Power indicator |
| CHARGING_LED | 41 | 充电指示灯 / Charging indicator |
| DISCHARGING_LED | 40 | 放电指示灯 / Discharging indicator |
| WIFI_FAIL_LED | 39 | WiFi 连接失败 / WiFi connection failed |
| WIFI_OK_LED | 38 | WiFi 连接成功 / WiFi connection OK |
| RGB_LED | 48 | WS2812B 可编程 RGB（仅 v1，v2 与 I2C Slave 复用） / WS2812B programmable RGB (v1 only, shared with I2C slave on v2) |
| **米家传感器桥接（v2） / Xiaomi Sensor Bridge (v2)** | | |
| XIAOMI_SDA | 47 | I2C Slave 数据线（带外部上拉） / I2C slave data line (external pull-up) |
| XIAOMI_SCL | 48 | I2C Slave 时钟线（与 RGB_LED 复用，带外部上拉） / I2C slave clock line (shared with RGB_LED, external pull-up) |
| XIAOMI_POWER | 10 | 米家传感器供电控制 / Xiaomi sensor power control |
| **控制 / Control** | | |
| BUZZER | 18 | 蜂鸣器 / Buzzer |
| RESET_BTN | 17 | 重置按键（长按恢复出厂） / Reset button (hold for factory reset) |

</details>

## 快速开始
## Quick Start

### 编译环境
### Build Environment

1. 安装 [ESP-IDF](https://docs.espressif.com/projects/esp-idf/zh_CN/latest/esp32s3/get-started/) **v5.5.x**（`>=5.5.6 <6.0.0`）
1. Install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/zh_CN/latest/esp32s3/get-started/) **v5.5.x** (`>=5.5.6 <6.0.0`)
2. 首次构建时 IDF 组件管理器自动拉取唯一外部依赖 `espressif/esp_tinyusb`，无需手工安装任何库
2. The IDF component manager fetches the only external dependency, `espressif/esp_tinyusb`, on first build — nothing to install by hand

### 编译烧录
### Compile and Flash

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p <端口> flash
```

- 前端资源 `main/http/ui_assets.h` 已随仓库提交；修改 `ui/` 下前端文件后由构建系统自动调用 `ui/build.py` 重新生成，无需手工步骤
- SDK 配置由 `sdkconfig.defaults` 与 `main/usb/sdkconfig.defaults`、`main/xiaomi/sdkconfig.defaults` 分层合并，分区使用仓库自带 `partitions.csv`
- `tools/release.py` 从构建产物生成整盘镜像 `openups-2.0.0-factory-0x0.bin`，可用 esptool 从 `0x0` 一次写入，适合全新板子；发布镜像不入库，随 GitHub Release 附件分发
- 辅助脚本：`tools/build.sh`（构建并把日志收敛为 error/warning/尺寸摘要）、`tools/check.ps1`（登录后逐接口巡检）、`tools/ota.ps1`（SHA256 核对后网页 OTA 并轮询验证）、`tools/release.py`（镜像结构校验 + 整盘镜像 + SHA256SUMS）
- Frontend assets `main/http/ui_assets.h` are committed; after editing files under `ui/` the build regenerates them via `ui/build.py` automatically
- SDK configuration is layered from `sdkconfig.defaults`, `main/usb/sdkconfig.defaults` and `main/xiaomi/sdkconfig.defaults`; the build uses the repository's `partitions.csv`
- `tools/release.py` generates a merged factory image `openups-2.0.0-factory-0x0.bin`, flashable in one shot at `0x0` for brand-new boards; release images are not committed and ship as GitHub Release assets
- Helper scripts: `tools/build.sh` (build with a condensed error/warning/size log), `tools/check.ps1` (authenticated endpoint sweep), `tools/ota.ps1` (SHA256-checked web OTA with post-update polling), `tools/release.py` (image validation, merged image, SHA256SUMS)

### 测试
### Tests

```bash
python3 tests/bms/run.py        # 主机侧单元测试（g++ + ASan/UBSan），各模块同理
cd ui && npm install && npm test  # 前端测试（Node + playwright-core）
```

### OTA 更新
### OTA Update

在 Web 仪表盘的固件升级面板拖拽上传 `.bin` 固件，对应接口为 `POST /firmware`（`/update` 与 `/config` 由前端接管）。上传需要 Web 登录认证，固件须包含标识前缀 `SIG:OPENUPS-ESP32S3:VER:<版本号>`；校验通过后双分区升级并进入试验证状态，新固件健康评估失败会自动回滚。`tools/release.py` 可从构建产物生成 OTA 包、整盘镜像与 `SHA256SUMS`，发布镜像随 GitHub Release 附件分发。
Drag-drop the `.bin` firmware in the Firmware Update panel of the web dashboard (`POST /firmware`; `/update` and `/config` are handled by the SPA). Upload requires web authentication, and the image must contain the identifier prefix `SIG:OPENUPS-ESP32S3:VER:<version>`; after verification, dual-partition upgrade starts in trial mode and the device auto-rolls back if the new firmware fails health evaluation. Release images (OTA, merged factory, `SHA256SUMS`) are generated by `tools/release.py` and ship as GitHub Release assets.

## 首次使用
## First Use

### 按键操作说明
### Button Operations

| 按键 / Button | 操作 / Operation | 效果 / Effect |
|---|---|---|
| **SW_activate** | 短按 / Short press | 激活 BQ76920（电池接入或退出运输模式后使用） / Activate BQ76920 (after battery connection or exiting ship mode) |
| **SW_reset** | 长按数秒（运行中） / Hold for seconds (during operation) | 重置网络配置，进入 WiFi AP 热点模式 / Reset network config, enter WiFi AP hotspot mode |
| **SW_reset** | 开机时持续按住 / Hold during startup | 重新进入初始配置模式（清除 NVS 配置） / Re-enter initial configuration mode (clears NVS config) |
| **BOOT + REBOOT**（v2） | 启动时按住 BOOT，再按 REBOOT / Hold BOOT then press REBOOT at startup | 进入下载模式（首次烧录使用，之后可直接 OTA） / Enter download mode (for first flash, then use OTA) |

### 1. 硬件准备
### 1. Hardware Preparation

1. 选择 **ESP32-S3 N16R8** 开发板，插入主板时注意引脚方向（v2 使用贴片模块，无需此步骤）
1. Select **ESP32-S3 N16R8** development board, verify pin direction when inserting (v2 uses SMT module, skip this step)
2. 根据电池串数短接对应跳线：
2. Short the corresponding jumpers based on cell count:
   - 3S 电池 → 短接 **H6** / 3S battery → short **H6**
   - 4S 电池 → 短接 **H7** / 4S battery → short **H7**
   - 5S 电池 → 无需短接 / 5S battery → no jumper needed
3. 连接电池，按下 **SW_activate** 按键一次激活 BQ76920
3. Connect battery, press **SW_activate** once to activate BQ76920
4. 连接电源适配器（12-19V）
4. Connect power adapter (12-19V)

> **3S 电池用户注意**：3S 电池满电电压为 12.6V，如果使用 12V 电源适配器，由于充电芯片需要一定的压差才能工作，电池将无法充满。建议使用 **13V 左右**的电源适配器。当然，充不满也无大碍——锂电池保持 40%-80% 电量区间反而更有利于延长电池寿命。
> **3S battery users note**: 3S full charge voltage is 12.6V. If using a 12V adapter, the charger IC requires a voltage differential to operate, so the battery won't fully charge. Use a **~13V** adapter. Not fully charging is actually fine — keeping lithium batteries at 40%-80% SOC extends battery life.

### 2. 网络配置
### 2. Network Configuration

刷机后首次启动（NVS 无配置时），系统自动进入配置模式：
On first boot after flashing (when NVS has no config), the system automatically enters configuration mode:

1. 搜索并连接 WiFi 热点 **`OpenUPS-XXXX`**（`XXXX` 为设备随机标识，默认密码 `12345678`）
1. Search and connect to WiFi hotspot **`OpenUPS-XXXX`** (`XXXX` is a random device identifier; default password `12345678`)
2. 浏览器访问 `http://192.168.4.1` 进入配置向导
2. Visit `http://192.168.4.1` in browser to enter configuration wizard
3. 按向导依次配置：WiFi → 网络 → 电池参数（含化学类型 NCM/LFP）→ 硬件 → MQTT（可选），并设置 Web 管理账号
3. Follow the wizard: WiFi → Network → Battery parameters (including NCM/LFP chemistry) → Hardware → MQTT (optional), then set the web admin account
4. 配置完成后系统自动重启，连接到你配置的 WiFi 网络，之后访问设备 IP 需登录
4. After configuration, the system auto-restarts and connects to your configured WiFi network; log in when accessing the device IP afterwards

> WiFi 热点默认密码定义在 `main/WiFiManager.h`，公开部署前建议修改。如果需要重新进入配置模式，开机时**持续按住 SW_reset** 即可。
> The default WiFi hotspot password is defined in `main/WiFiManager.h` and should be changed before public deployment. To re-enter configuration mode, **hold SW_reset during startup**.

### 3. 电池保护参数配置
### 3. Battery Protection Parameters

**系统启动后，务必在配置页面正确设置电池保护参数，所有单位均为 mV 和 mA：**
**After system startup, you must correctly set battery protection parameters on the configuration page. All units are mV and mA:**

| 参数 / Parameter | 说明 / Description | 示例（3S NCM） / Example (3S NCM) |
|---|---|---|
| 电池串数 | 3 / 4 / 5 | 3 |
| Cell Count | 3 / 4 / 5 | 3 |
| 标称容量 | 电池标称容量 (mAh) | 2500 |
| Nominal Capacity | Battery nominal capacity (mAh) | 2500 |
| 过压阈值 (OV) | 单体过压保护 (mV) | 4250 |
| OV Threshold | Cell overvoltage protection (mV) | 4250 |
| 过压恢复 | 单体过压恢复 (mV) | 4150 |
| OV Recovery | Cell overvoltage recovery (mV) | 4150 |
| 欠压阈值 (UV) | 单体欠压保护 (mV) | 2800 |
| UV Threshold | Cell undervoltage protection (mV) | 2800 |
| 欠压恢复 | 单体欠压恢复 (mV) | 3000 |
| UV Recovery | Cell undervoltage recovery (mV) | 3000 |
| 最大充电电流 | 充电电流上限 (mA) | 2000 |
| Max Charge Current | Charge current limit (mA) | 2000 |
| 最大放电电流 | 放电电流上限 (mA) | 5000 |
| Max Discharge Current | Discharge current limit (mA) | 5000 |
| 短路保护阈值 | 短路电流阈值 (mA) | 10000 |
| SCD Threshold | Short circuit current threshold (mA) | 10000 |
| 过温阈值 | 过温保护温度 (°C) | 55 |
| OT Threshold | Overtemperature protection (°C) | 55 |

> **请务必根据你所使用的电池规格设置这些参数，错误的参数可能导致电池损坏或安全事故！**
> **You must set these parameters according to your battery specifications. Incorrect parameters may cause battery damage or safety incidents!**

## Web 界面
## Web Interface

系统运行后，浏览器访问设备 IP 即可查看仪表盘：
After the system is running, visit the device IP in a browser to view the dashboard:

- **状态总览** — SOC 进度条、电压/电流/温度、单体电压（高亮最大/最小值）、均衡状态、充放电模式
- **Status Overview** — SOC progress bar, voltage/current/temperature, cell voltages (max/min highlighted), balancing status, charge/discharge mode
- **BMS 状态** — 详细电池信息、电池电压统计、BQ76920 寄存器转储
- **BMS Status** — Detailed battery info, cell voltage statistics, BQ76920 register dump
- **电源状态** — 输入/输出功率、充电控制状态、BQ24780S/BQ24800 寄存器转储
- **Power Status** — Input/output power, charge control status, BQ24780S/BQ24800 register dump
- **Webhook 告警** — 自定义端点、32 条预置模板、值/状态触发器、异步测试与投递统计
- **Webhook Alerts** — Custom endpoints, 32 preset templates, value/state triggers, async test, and delivery statistics
- **系统配置** — WiFi、网络、BMS 参数与化学类型、充放电管理、定时充电窗口、硬件控制、米家蓝牙广播与传感器桥接（配对窗、解绑）、ADC 校准
- **System Config** — WiFi, network, BMS parameters and chemistry, charge/discharge management, scheduled charging windows, hardware control, Mi Home BLE beacon and sensor bridge (pairing window, unbind), ADC calibration
- **固件升级** — OTA 在线更新（自动回滚保护）
- **Firmware Update** — OTA online update (with rollback protection)
- **日志与诊断** — 按日日志文件下载、flash coredump 下载、堆与 BLE/WiFi 诊断、语言切换
- **Logs and Diagnostics** — Daily log download, flash coredump download, heap and BLE/WiFi diagnostics, language switch

## API 接口
## API Endpoints

除静态页面（`/`、`/app.css`、`/app.js`、`/config`、`/update`）、`/metrics`、`/api/bootstrap` 与认证接口（`/api/auth/login`、`/api/auth/setup`、`/api/auth/logout`）外，下列接口均需 Web 登录认证（Cookie 会话或 Basic Auth）；首次配置向导阶段 `/save` 与 `/api/set-lang` 例外放行。`/api/auth/change` 需已登录。
All endpoints below require web authentication (Cookie session or Basic Auth), except the static pages (`/`, `/app.css`, `/app.js`, `/config`, `/update`), `/metrics`, `/api/bootstrap`, and the auth endpoints (`/api/auth/login`, `/api/auth/setup`, `/api/auth/logout`); during the first-run wizard, `/save` and `/api/set-lang` are exempt. `/api/auth/change` requires a logged-in session.

| 端点 / Endpoint | 方法 / Method | 说明 / Description |
|---|---|---|
| `/` | GET | Web 仪表盘（`/config`、`/update` 由前端路由接管） / Web dashboard (`/config` and `/update` handled by the SPA) |
| `/api/bootstrap` | GET | 页面首屏数据（免认证） / First-payload data (no auth) |
| `/api/status` | GET | 系统状态 JSON / System status JSON |
| `/api/bms` | GET | BMS 数据 JSON / BMS data JSON |
| `/api/power` | GET | 电源数据 JSON / Power data JSON |
| `/api/diag` | GET | 堆、BLE/WiFi 共存与米家频控诊断 / Heap, BLE/WiFi coexistence, and MiBeacon flow-control diagnostics |
| `/api/diag/auth`, `/api/diag/authlog` | GET | 认证链路记录 / Authentication trace records |
| `/metrics` | GET | Prometheus 文本格式指标（免认证） / Prometheus text format metrics (no auth) |
| `/api/auth/login`, `/api/auth/setup`, `/api/auth/change`, `/api/auth/logout` | POST | 登录、首次设置账号、修改口令、登出 / Login, initial account setup, password change, logout |
| `/api/calibration` | GET/POST | ADC 校准读写 / ADC calibration read/write |
| `/api/set-lang` | POST | 切换 Web 界面语言（zh/en） / Switch web UI language (zh/en) |
| `/api/webhook/presets` | GET | 获取预置告警模板 / List webhook alert presets |
| `/api/webhook` | GET/POST | Webhook 端点与触发器配置读写 / Webhook endpoints and triggers read/write |
| `/api/webhook/test`, `/api/webhook/test-result` | POST/GET | 异步测试投递与结果轮询 / Async test delivery and result polling |
| `/api/miot/pair`, `/api/miot/unbind` | POST | 开启米家配对窗、解绑身份 / Open Mi Home pairing window, unbind identity |
| `/api/raw-files`, `/api/raw-file`, `/api/log-files`, `/api/log-file` | GET | SPIFFS 原始采样与日志文件列表/下载 / SPIFFS raw sample and log file listing/download |
| `/api/coredump` | GET | flash coredump 流式下载（下载即擦除） / Streaming flash coredump download (erase-on-read) |
| `/save` | POST | 保存配置（整体校验，部分变更需重启） / Save configuration (all-or-nothing validation, some changes require restart) |
| `/firmware` | POST | OTA 固件上传 / OTA firmware upload |
| `/bms/shipmode` | POST | 进入 BMS 运输模式 / Enter BMS ship mode |
| `/bms/reset-data` | POST | 重置 BMS 统计数据 / Reset BMS statistical data |
| `/api/restart` | POST | 重启设备 / Restart device |
| `/api/clear-tips` | POST | 清除前端提示 / Clear UI tips |
| `/ws` | WebSocket | 状态推送通道（握手期鉴权，Origin 校验） / Status push channel (handshake auth, origin check) |

## 架构概览
## Architecture Overview

```
┌────────────────────────────────────────────────────────────┐
│                     main/app.cpp (app_main)                │
│   板型识别 → 模块装配 → 主循环 → OTA 试验证与健康重评 /      │
│   board detect → module wiring → main loop → OTA trial     │
├────────────────────────────────────────────────────────────┤
│           system_management（状态聚合 / FSM 中枢） /         │
│           state aggregation & FSM hub                      │
├──────────────┬──────────────┬──────────────┬───────────────┤
│ main/power/  │ main/http/   │ main/notify/ │ main/usb/     │
│ BMS+充电管理 │ Web/WS/OTA/  │ MQTT+Webhook │ USB HID UPS   │
│ BQ76920/     │ metrics/auth │ HA discovery │ USB HID UPS   │
│ BQ24780S     │ files/协转   │ delivery     │               │
├──────────────┼──────────────┼──────────────┴───────────────┤
│ main/xiaomi/ │ main/config/（NVS 双槽快照 / Webhook 配置）/ │
│ 米家广播与   │ NVS dual-slot snapshots & webhook config     │
│ SHTC3 桥接   │                                              │
├──────────────┴─────────────────────────────────────────────┤
│  EventBus（事件环） / event loop  ·  i18n  ·  debug（文件日志/脱敏） │
├────────────────────────────────────────────────────────────┤
│  Driver Layer (I2C + CRC)                                  │
│  BQ24780S/BQ24800 Driver | BQ76920 Driver                  │
└────────────────────────────────────────────────────────────┘
```

**ESP-IDF 组件与框架服务：**
**ESP-IDF components and framework services:**
- **esp_http_server** — Web/REST/WebSocket（预/后握手回调实现鉴权），gzip 前端资源由构建脚本嵌入 / web/REST/WebSocket (pre/post-handshake callbacks for auth), gzip frontend assets embedded at build time
- **esp-mqtt** — MQTT 客户端，availability 遗嘱为保留消息 / MQTT client with a retained availability LWT
- **TinyUSB (esp_tinyusb)** — USB HID UPS 设备 / USB HID UPS device
- **NimBLE** — MiBeacon 广播与 GATT 认证，静态转动态堆分配 / MiBeacon advertising and GATT auth with static-to-dynamic heap
- **OTA / 回滚** — `esp_ota_ops` 试验证 + `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` / OTA trial state with bootloader rollback
- **flash coredump** — ELF 现场存于 coredump 分区，`/api/coredump` 读取 / ELF crash scene in the coredump partition, served by `/api/coredump`
- **esp_task_wdt** — 5 秒任务看门狗，超时 panic / 5 s task watchdog with panic

## 分区布局
## Partition Layout

与 1.x 完全一致，保证跨版本 OTA 兼容：
Identical to 1.x to guarantee cross-version OTA compatibility:

| 分区 / Partition | 类型 / Type | 大小 / Size | 说明 / Description |
|---|---|---|---|
| nvs | data | 20KB | 配置存储 / Config storage |
| otadata | data | 8KB | OTA 数据 / OTA data |
| app0 | app | 4.5MB | 固件槽 A / Firmware slot A |
| app1 | app | 4.5MB | 固件槽 B / Firmware slot B |
| coredump | data | 64KB | 崩溃转储 / Crash dump |
| spiffs | data | 6MB | 文件系统 / File system |

## 目录结构
## Directory Structure

```
├── CMakeLists.txt                   # IDF 工程定义（版本、目标芯片、sdkconfig 分层） / IDF project definition
├── sdkconfig.defaults               # 主 SDK 配置（分区/回滚/coredump/看门狗/NimBLE 等） / main SDK config
├── partitions.csv                   # 分区表（与 1.x 一致） / partition table (identical to 1.x)
├── dependencies.lock                # 托管组件锁定（esp_tinyusb） / managed component lock
├── main/                            # 固件唯一应用组件 / the single application component
│   ├── app.cpp                      # 启动流程、主循环、OTA 试验证 / boot flow, main loop, OTA trial verify
│   ├── system_management.*          # 状态聚合与 FSM 中枢 / state aggregation and FSM hub
│   ├── config/                      # NVS 双槽快照、Webhook 配置持久化 / NVS snapshots, webhook config
│   ├── power/                       # BMS（NCM/LFP）、BQ76920/BQ24780S 驱动、充放电管理、硬件 IO / BMS, drivers, charge mgmt, HW IO
│   ├── http/                        # Web 服务、认证、遥测、metrics、文件、OTA、ui_assets.h / web server and assets
│   ├── notify/                      # MQTT 与 Webhook 告警投递 / MQTT and webhook delivery
│   ├── usb/                         # TinyUSB HID UPS 服务与描述符 / TinyUSB HID UPS service
│   ├── xiaomi/                      # MiBeacon 广播、SHTC3 模拟、miot/ 协议栈 / MiBeacon, SHTC3 emulation, miot stack
│   ├── i18n*.h/.cpp                 # 中英文语言包 / Chinese/English strings
│   └── WiFiManager.*  time_utils.*  utils.*  debug.* 等 / shared utilities
├── ui/                              # Web 前端源码（index.html/app.js/app.css + build.py + 测试） / frontend sources
├── tools/                           # build/idf/check/ota/release 脚本 / helper scripts
├── tests/                           # 主机侧单元测试（g++ + ASan/UBSan，按模块分目录） / host unit tests
├── hardware/                        # 硬件设计与实物图片（EasyEDA 工程/Gerber/PDF/BOM/3D 外壳） / hardware design files and photos
└── managed_components/              # 组件管理器拉取（已 gitignore） / fetched components (gitignored)
```

> 硬件设计文件（原理图/PCB 图/Gerber/BOM/EasyEDA 工程/3D 外壳）位于本仓库 `hardware/` 目录。
> Hardware design files (schematic/PCB PDF/Gerber/BOM/EasyEDA projects/3D enclosure) live in this repository's `hardware/` directory.

## 已知问题
## Known Issues

- **绑定后 BLE 栈常驻占用内部 RAM** — 换取米家曲线连续更新（15 秒帧）；未绑定时协议栈完全拆除，无占用。Web/MQTT/API 监控在常驻态实测无感知。
  **Resident BLE stack after binding costs internal RAM** — traded for continuous Mi Home curves (15 s frames); when unbound the stack is fully torn down. Web/MQTT/API monitoring is unaffected in practice.
- **MQTT TLS 由端口决定** — 端口 8883 时自动启用 TLS 并以内置 CA 证书包校验服务器证书，其余端口为明文 TCP。
  **MQTT TLS is port-driven** — port 8883 enables TLS with server certificate verification via the built-in CA bundle; other ports are plain TCP.
- **USB HID 不处理主机下发的 SET_FEATURE** — 仅向上位机上报低电量与关机预警状态，主机需自行实现关机策略。
  **USB HID does not handle host SET_FEATURE** — it only reports low-battery and shutdown-imminent status; the host must implement its own shutdown policy.
- **Webhook 预置阈值为静态值** — 一键应用的模板不会随用户自定义的电池保护阈值自动调整，每个端点最多 3 个触发器。
  **Webhook preset thresholds are static** — applied presets do not track custom battery protection thresholds; each endpoint supports at most 3 triggers.

## 已知限制
## Known Limitations

- 当前发布版本为 **2.0.0**（镜像由 `tools/release.py` 生成），仍处于持续开发阶段
- Current release is **2.0.0** (images generated by `tools/release.py`); development is ongoing
- **支持 NCM（默认）与 LiFePO4**：LFP 首次使用需要满电/空电锚点校准，锚点之间不进行 SOH 学习；切换化学类型会清除已学习的电池数据并重启设备
- **Both NCM (default) and LiFePO4 are supported**: LFP requires full/empty anchor calibration on first use and performs no SOH learning between anchors; changing chemistry clears learned battery data and restarts the device
- SOC 计算首次使用需要一次完整充放电循环（或满电/空电锚点）进行校准
- SOC calculation requires one full charge/discharge cycle (or full/empty anchor) for calibration on first use
- SPIFFS 挂载失败时不会自动格式化已有分区，Webhook 与文件日志功能依赖 SPIFFS；恢复出厂确认后可重新格式化
- SPIFFS mount failure does not auto-format existing data; Webhook and file logging require SPIFFS, which can be reformatted after factory-reset confirmation
- 硬件设计基于 EasyEDA Pro，暂无 KiCad 版本（设计文件位于 `hardware/`）
- Hardware design is based on EasyEDA Pro, no KiCad version yet (design files are in `hardware/`)
- WiFi AP 默认密码定义在 `main/WiFiManager.h`，公开部署前应修改；Web 管理账号在首次配置向导中设置
- The default WiFi AP password is defined in `main/WiFiManager.h` and should be changed before public deployment; the web account is set in the first-run wizard

## 安全提示
## Safety Notice

> **本项目涉及锂电池充放电管理，操作不当可能存在安全风险。请确保你：**
> **This project involves lithium battery charge/discharge management. Improper operation may pose safety risks. Please ensure you:**
> - 了解锂电池安全知识
> - Understand lithium battery safety
> - 能够正确设置电池保护参数（OV/UV/OCD/SCD）
> - Can correctly set battery protection parameters (OV/UV/OCD/SCD)
> - 有基本的电子电路调试能力
> - Have basic electronic circuit debugging skills
> - 能够承担实验风险
> - Can accept experimental risks
>
> 作者不对因使用本项目造成的任何损失负责。
> The author is not responsible for any damages caused by using this project.

## 参与贡献
## Contributing

欢迎提交 Issue 和 Pull Request！
Issues and Pull Requests are welcome!

AI 时代，人人都是高级程序员。无论是代码优化、Bug 修复、功能增强还是文档改进，都欢迎参与。改动请先跑对应模块的主机测试（`tests/<模块>/run.py`）与前端测试（`ui/` 下 `npm test`）。
In the AI era, everyone is a senior programmer. Whether it's code optimization, bug fixes, feature enhancements, or documentation improvements — all contributions are welcome. Please run the host tests for the affected module (`tests/<module>/run.py`) and the frontend tests (`npm test` under `ui/`) before submitting.

![webpage](./hardware/webpage.png)

![HomeAssistant](./hardware/HomeAssistant.png)

![PCB_正面](./hardware/PCB_正面.png)

![PCB_背面](./hardware/PCB_背面.png)

![实物](./hardware/实物.png)

![实物1](./hardware/实物1.png)

![v1与v2](./hardware/v2/v1与v2.png)

![v2实物](./hardware/v2/v2实物.png)

![历史版本](./hardware/历史版本.png)

## 致谢
## Acknowledgments

本项目从硬件设计到嵌入式软件开发，几乎全部由 AI 辅助完成。作者此前没有任何硬件开发和嵌入式编程经验，没有 AI 的帮助，这个项目不可能实现。
This project, from hardware design to embedded software development, was almost entirely assisted by AI. The author had no prior hardware development or embedded programming experience — without AI, this project would not have been possible.

特别感谢：
Special thanks to:

- **阿里巴巴通义千问（Qwen）**
- **Alibaba Qwen (Tongyi Qianwen)**
- **小米 MiMo 大模型**
- **Xiaomi MiMo LLM**

排名不分先后，都是伟大的公司！
In no particular order — all great companies!

感谢 **嘉立创 EDA** 和 **嘉立创集团**。没有这样免费的软件、免费的打板、方便的器件购买，是无法低成本完成这件事情的。整个过程除去时间成本（这是乐趣，不能算成本）外，其实也才几百元。无法想象。感谢中国的产业链！
Thanks to **EasyEDA** and **JLCPCB Group**. Without free software, free PCB fabrication, and convenient component purchasing, this could not have been done at low cost. Excluding time cost (which is fun and doesn't count), the total was only a few hundred RMB. Unbelievable. Thanks to China's manufacturing ecosystem!

米家接入功能（`main/xiaomi/miot/` 协议栈与 `XiaomiBeaconBridge` 胶水层）移植自开源项目 **[miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)**——一套纯 C 的 MiBeacon v5 / MIoT BLE Spec v2 设备端 SDK，以 44 台真机验证的设备档案著称。本项目使用的领普 KS2（KS2BB）档案（含对象号、按键事件帧格式）即来自该项目的 `esp32/ks2_adv` 工程。感谢作者把米家蓝牙伪装协议从"黑魔法"变成了可读的文档和代码。
The Mi Home integration (`main/xiaomi/miot/` protocol stack and the `XiaomiBeaconBridge` glue layer) is ported from **[miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)** — a pure-C device-side SDK for MiBeacon v5 / MIoT BLE Spec v2, known for its 44 real-device-verified profiles. The Linptech KS2 (KS2BB) profile used here (object IDs, button-event frame formats) comes from its `esp32/ks2_adv` project. Thanks to the author for turning Mi Home BLE spoofing from black magic into readable docs and code.

AI 时代，人人都是高级程序员。
In the AI era, everyone is a senior programmer.

## 许可证
## License

本项目为开源项目，详见仓库许可信息。
This is an open source project. See repository license information for details.
