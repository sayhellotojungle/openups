# OpenUPS-ESP32S3

基于 ESP32-S3 的智能锂电池 UPS 控制系统，使用 BQ24780S/BQ24800 充电管理芯片与 BQ76920 电池监控芯片实现BMS管理，支持 3-5 串锂离子/磷酸铁锂电池，12-19V 宽电压输入。

以下英文为机翻：

An intelligent lithium battery UPS control system based on ESP32-S3, using BQ24780S/BQ24800 charger IC and BQ76920 battery monitor IC for BMS management, supporting 3-5 cell Li-ion/LiFePO4 batteries with 12-19V wide voltage input.

> **为什么不用铅酸 UPS？** 铅酸 UPS 待机功耗 10W+，体积笨重。本项目面向小功率主机、NAS、软路由、网络设备等场景，锂电池方案更小巧、更省电、更安静。
> **Why not lead-acid UPS?** Lead-acid UPS has 10W+ standby power consumption and bulky size. This project targets low-power hosts, NAS, soft routers, and network devices — lithium battery solutions are smaller, more energy-efficient, and quieter.

> **安全性设计** 项目从电池管理与状态透明两方面降低风险。管理上不采用持续浮充，可设定充电起止 SOC（默认 40%–80%）、充电电压与电流上限及定时充电窗口，并使用 BQ76920 与 BQ24780S/BQ24800 等精度较高的管理芯片。状态上通过 Web、MQTT/Home Assistant 与米家公开遥测数据和告警信息。电池长期保持在中间电量区间，可显著减少循环次数。
> **Safety Design** The project reduces risk through battery management and transparent status reporting. Instead of continuous float charging, it provides configurable charge start/stop SOC (40%–80% by default), voltage/current limits, and scheduled charging windows, using BQ76920 and BQ24780S/BQ24800 management ICs. Telemetry and alerts are exposed via the Web UI, MQTT/Home Assistant, and Xiaomi Home. Keeping the battery in the mid-SOC range greatly reduces cycle count.

> **电池化学体系选择** 本项目支持三元锂（NCM，默认）与磷酸铁锂（LiFePO4）。三元锂的 OCV-SOC 曲线斜率较明显，更适用于长期浅充浅放场景下的电量估算。磷酸铁锂电压平台平坦，浅循环中库仑计的累计误差难以通过 OCV 消除，因此固件为 LFP 单独实现了以库仑计为主、满电/空电锚点校准的 `BMS_LFP` 算法；锚点之间不进行 SOH 学习，首次使用需要完成锚点校准。综合浅充浅放的使用方式，默认推荐三元锂。
> **Battery Chemistry Selection** Both ternary lithium (NCM, default) and LiFePO4 are supported. NCM has a steeper OCV-SOC slope, which suits long-term shallow charge/discharge estimation. LiFePO4 has a flat voltage plateau where accumulated coulomb-counter error cannot be corrected by OCV; the firmware therefore provides a dedicated `BMS_LFP` algorithm based on coulomb counting with full/empty anchor calibration, without SOH learning between anchors. First use requires anchor calibration. NCM remains the default recommendation for shallow-cycle UPS use.

> **怎么接入米家？** 主板原生伪装成领普智能温湿度计 KS2（KS2BB），通过 MiBeacon 加密蓝牙广播上报，无需任何额外硬件：电池温度→温度、SOC→湿度、SOH→电量；另外**断电→单击、市电恢复→双击、告警(警告/故障)→长按**三个按键事件帧可直接作为米家自动化的触发条件。BLE 采用**潮汐制**：广播栈默认整体拆除（BLE 栈与 GATT 合计占用约 86KB 内部 RAM，96KB 可用内存作为开窗闸门；常驻会挤压 Web 和 lwIP 内存），米家"添加设备"或重配对前，先在 Web 页 **系统设置 → 米家蓝牙广播 → "开启配对(2分钟)"** 打开发现窗，到期自动关闭；绑定后数据经每 2 分 15 秒一次的 45 秒遥测窗上报（米家曲线最长约 2 分 15 秒延迟），断电/恢复/告警事件自动开启约 7.5 秒事件窗快播。未绑定时 BLE 栈不常驻。旧方案（拆掉米家温湿度计上的传感器，经 I2C 连接主板，系统模拟 SHTC3 Slave 把电池温度和 SOC 用湿度字段传给温湿度计）仍然保留，可与新方案并存，但已不推荐。协议实现移植自开源项目 [miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)，详见[致谢](#致谢)。详见 [版本说明 - v2 特性变化](#v2-特性变化)。
> **How to integrate with Xiaomi Home?** The mainboard natively spoofs a Linptech Smart Temperature/Humidity Monitor KS2 (KS2BB) and reports via encrypted MiBeacon BLE advertising, no extra hardware needed: battery temp→Temp, SOC→Humidity, SOH→Battery; plus **power loss→click, power restore→double-click, alert(warning/fault)→long-press** button events that directly trigger Mi Home automations. The BLE stack runs in **duty-cycle mode**: it is torn down by default (BLE stack and GATT occupy ~86 KB of internal RAM; opening a window requires 96 KB free). Before "Add device" or re-pairing in Mi Home, open a 2-minute discovery window via **Settings → Mi Home BLE Beacon → "Start Pairing (2 min)"** on the web page; it closes itself on expiry. After binding, data is reported through a 45-second telemetry window every 2 min 15 s (Mi Home curves may lag up to ~2 min 15 s), and events open a ~7.5-second broadcast window automatically. When unbound, the stack stays down. The legacy solution (remove the sensor from a Xiaomi temperature/humidity monitor, wire it to the mainboard via I2C; the system emulates an SHTC3 slave and feeds battery temperature and SOC through the humidity field) is still supported and can coexist, but is no longer recommended. The protocol stack is ported from the open-source project [miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk), see [Acknowledgments](#acknowledgments). See [Version Notes - v2 Feature Changes](#v2-feature-changes).

> **电池的选择** UPS 多数时间处于待机状态，每年仅充放数次，无须使用全新电池，但应选用可靠的电芯。家庭设备中淘汰下来的电池（吸尘器、扫地机器人、洗地机、手电钻等）可在核对状态后梯次利用。使用前应尽量将各节电芯充至电压一致；BQ76920 内置均衡速度较慢（约 20mV/天），大容量电池组建议增加外部均衡电路。
> **Battery selection** UPS units are mostly idle and only cycle a few times per year; new cells are unnecessary, but reliable cells are. Retired batteries from household devices (vacuums, robot vacuums, floor washers, power drills) can be repurposed after verification. Charge all cells to matching voltages before use — the BQ76920's built-in balancing is slow (about 20 mV/day); for large-capacity packs, add external balancing circuitry.

## 功能特性
## Features

### 核心功能
### Core Features

- **USB HID UPS** — ESP32-S3 原生 USB 接口（VID `0x051D` / PID `0x0002`），Windows/macOS/Linux 识别为标准 UPS，上报剩余容量、运行时间、PresentStatus 与电压；SOC<15% 置低容量位、SOC<3% 置关机预警位，由主机决定关机动作
- **USB HID UPS** — ESP32-S3 native USB interface (VID `0x051D` / PID `0x0002`), recognized as a standard UPS by Windows/macOS/Linux; reports remaining capacity, run time to empty, PresentStatus, and voltage; sets low-capacity bit below 15% SOC and shutdown-imminent bit below 3% SOC for host-side shutdown
- **充放电管理** — BQ24780S/BQ24800 充电控制，默认 SOC 40%–80% 启停、SOC 80% 以上线性降流至 100mA、5–55°C 充电温度门控、最多 5 组跨午夜周计划充电窗口、混合供电与 BQ24800 升压目标电压设定
- **Charge/Discharge Management** — BQ24780S/BQ24800 charging control with default 40%–80% SOC start/stop, linear current taper to 100 mA above 80% SOC, 5–55 °C charge temperature gating, up to 5 cross-midnight weekly windows, hybrid power, and BQ24800 boost target voltage
- **电池管理** — BQ76920 监控；NCM/LFP 双化学体系（`BMS_NCM` / `BMS_LFP`）、库仑计 SOC、锚点校准、SOH 学习、自动均衡、多重保护（OV/UV/OCD/SCD/OT）、运输模式、单体估算内阻与 NVS 学习数据持久化
- **Battery Management** — BQ76920 monitoring; NCM/LFP chemistry classes (`BMS_NCM` / `BMS_LFP`), coulomb-counter SOC, anchor calibration, SOH learning, auto-balancing, multiple protections (OV/UV/OCD/SCD/OT), ship mode, per-cell internal resistance estimation, and NVS persistence of learned data
- **Web 仪表盘** — SPA 单页应用，中英文切换（NVS 持久化），登录认证（SHA-256 口令、Cookie 会话或 Basic Auth），WebSocket 按客户端 3 秒请求返回状态
- **Web Dashboard** — SPA single-page application with Chinese/English i18n (NVS-persisted), login authentication (SHA-256 password, Cookie session or Basic Auth), WebSocket status updates on 3-second client requests
- **OTA 固件更新** — 网页拖拽上传 `.bin` 固件至 `POST /firmware`，校验项目标识前缀与最低版本（非密码学签名），双分区升级，上传前保存全部数据并释放 BLE 栈
- **OTA Firmware Update** — Web drag-and-drop `.bin` upload to `POST /firmware`, checks project identifier prefix and minimum version (not a cryptographic signature), dual-partition upgrade, saves all data and releases the BLE stack before flashing
- **MQTT 集成** — Home Assistant 自动发现（约 25 个传感器、10 个二进制传感器、3 个可控实体），指数退避重连；TLS 需编译期定义 `ASYNC_TCP_SSL_ENABLED`
- **MQTT Integration** — Home Assistant auto-discovery (~25 sensors, 10 binary sensors, 3 controllable entities) with exponential reconnect backoff; TLS requires compile-time `ASYNC_TCP_SSL_ENABLED`
- **Webhook 告警** — 最多 5 个端点 × 每端点 3 个触发器，32 条预置告警模板，值阈值与状态变化触发、迟滞去抖、触发/解除投递生命周期、失败重试、HTTPS 证书校验，配置保存在 SPIFFS
- **Webhook Alerts** — up to 5 endpoints × 3 triggers each, 32 preset alert templates, value-threshold and state-change triggers with hysteresis, trigger/resolve delivery lifecycle, retries, HTTPS certificate verification, SPIFFS config persistence
- **Prometheus 监控** — `/metrics` 端点（约 50 项指标，免认证），可直接接入 Grafana
- **Prometheus Monitoring** — `/metrics` endpoint (~50 metrics, no auth), directly compatible with Grafana
- **米家集成** — 本机伪装领普温湿度计 KS2，MiBeacon 加密广播直连米家（温度/SOC/SOH 三路映射 + 断电/恢复/告警按键事件触发自动化），无需额外硬件；另保留拆机 I2C 桥接旧方案（已不推荐）
- **Xiaomi Home Integration** — Spoofs the Linptech KS2 thermometer, connects natively via encrypted MiBeacon advertising (temp/SOC/SOH + power loss/restore/alert button events for automations), no extra hardware; legacy disassembled-monitor I2C bridge also retained (no longer recommended)
- **日志与诊断** — SPIFFS 按日文件日志（保留 7 天且总量上限 1MB）、原始采样与电流突变快照、RTC 内存崩溃环形缓冲（跨 panic/WDT 复位保留）、`/api/diag` 与 `/api/crash` 诊断接口
- **Logging and Diagnostics** — SPIFFS daily file logs (7-day retention, 1 MB cap), raw samples and current-burst snapshots, RTC-memory crash ring buffer retained across panic/WDT resets, `/api/diag` and `/api/crash` diagnostics

### 保护机制
### Protection Mechanisms

| 保护类型 | 说明 |
| Protection Type | Description |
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

## 已知问题
## Known Issues

- **米家广播窗口期内的短暂共存干扰（已按设计缓解）** — v1.5.0 起 BLE 栈采用潮汐制：默认整体拆除（BLE 栈与 GATT 合计占用约 86KB 内部 RAM，96KB 可用内存作为开窗闸门），未绑定时不常驻；仅在配对窗（Web 按钮触发 2 分钟）、遥测窗（每 2 分 15 秒一次，持续 45 秒）、事件窗（约 7.5 秒）内驻留。窗口期间大 HTTP 响应可能略慢，窗口结束即恢复；小接口与 API/MQTT 监控无感知。绑定后米家曲线数据最长约 2 分 15 秒延迟，按键事件不受影响。
  **Brief coexistence interference during BLE windows (mitigated by design)** — since v1.5.0 the BLE stack is duty-cycled: torn down by default (~86 KB internal RAM for BLE stack and GATT; 96 KB free memory is the window gate), and never resident when unbound; it is active only during the pairing window (2 min, web button), telemetry window (45 s every 2 min 15 s), and event window (~7.5 s). Large HTTP responses may be slightly slower inside a window only; Mi Home curves lag up to ~2 min 15 s by design; button events are unaffected.
- **MQTT TLS 默认未启用** — 代码中的 TLS 分支受 `ASYNC_TCP_SSL_ENABLED` 宏控制，当前依赖库未定义该宏；Webhook 的 HTTPS 证书校验不受此影响。
  **MQTT TLS disabled by default** — the TLS path is guarded by `ASYNC_TCP_SSL_ENABLED`, which is not defined by the current AsyncTCP library; Webhook HTTPS certificate verification is unaffected.
- **USB HID 不处理主机下发的 SET_FEATURE** — 仅向上位机上报低电量与关机预警状态，主机需自行实现关机策略。
  **USB HID does not handle host SET_FEATURE** — it only reports low-battery and shutdown-imminent status; the host must implement its own shutdown policy.
- **Webhook 预置阈值为静态值** — 一键应用的模板不会随用户自定义的电池保护阈值自动调整，每个端点最多 3 个触发器。
  **Webhook preset thresholds are static** — applied presets do not track custom battery protection thresholds; each endpoint supports at most 3 triggers.

## 版本说明
## Version Notes

### v1 与 v2 区别
### Differences between v1 and v2

v2 与 v1 最大的区别是从开发板换成了贴片模块，去掉了一个 USB 口，缩小了整体体积。
The biggest difference between v2 and v1 is switching from a development board to a SMT module, removing one USB port, and reducing overall size.

v1 与 v2 都支持 **BQ24780S** 与 **BQ24800**，两者引脚兼容。区别是 BQ24800 支持升压输出，可在市电掉电时维持设定的输出电压。
Both v1 and v2 support **BQ24780S** and **BQ24800**, which are pin-compatible. BQ24800 additionally supports boost output to maintain a configured output voltage during power loss.

> v2 采用 **4 层板**，另有 6 层板打样版本作为历史版本保留。
> v2 uses a **4-layer PCB**; a 6-layer prototype was also fabricated and is kept as a historical revision.

### v2 特性变化
### v2 Feature Changes

v2 没有使用开发板，因此没有 GPIO48 的 RGB 灯。GPIO47/GPIO48 改为 **I2C Slave** 接口，并加了上拉电阻；GPIO10 用于米家温湿度计供电控制。固件通过 `src/XiaomiSensorBridge.*` 模拟 SHTC3 温湿度传感器从机，向米家温湿度计上报电池温度（温度字段）与 SOC（湿度字段）。新板由 `detectBoardRevision()` 通过 GPIO47 的上下拉状态自动识别，旧板仍使用 GPIO48 的 RGB 灯。
v2 doesn't use a development board, so there's no GPIO48 RGB LED. GPIO47/GPIO48 are changed to a **I2C Slave** interface with pull-up resistors; GPIO10 controls power to the Xiaomi monitor. `src/XiaomiSensorBridge.*` emulates an SHTC3 slave, reporting battery temperature (temperature field) and SOC (humidity field) to the Xiaomi monitor. `detectBoardRevision()` detects new boards from the pull-up/pull-down state of GPIO47; legacy boards keep the GPIO48 RGB LED.

当然，你也可以不用这个功能。米家温湿度计拆下来的传感器可以焊在板子预留的焊盘上，用于替代 CN6 与环境温度 NTC 电阻（该硬件改法尚无对应固件逻辑）。现在固件已原生支持 MiBeacon 蓝牙广播直连米家（伪装领普温湿度计 KS2，见[功能特性](#功能特性)），此 I2C 桥接方案作为旧方案保留，不再推荐。
Of course, you can choose not to use this feature. The sensor removed from the Xiaomi monitor can be soldered to the reserved pads to replace CN6 and the ambient NTC resistor (no dedicated firmware logic for this hardware variant). The firmware now natively supports direct Mi Home integration via MiBeacon BLE advertising (spoofed Linptech KS2, see [Features](#features)); this I2C bridge is kept as a legacy solution and is no longer recommended.

CN6 位置也可以直接把插件 NTC 电阻焊上去，不用那个插座。
The CN6 position can also directly accept a through-hole NTC resistor soldered in place, without using the socket.

> 3D 打印外壳文件位于 `hardware/ups外壳.*`（STL/SKP/DXF/DAE/3DS），按贴片电路板设计。
> 3D printed enclosure files are in `hardware/ups外壳.*` (STL/SKP/DXF/DAE/3DS), designed for the SMT board.

### 首次下载程序
### First-Time Programming

启动时按住 **BOOT** 按键（从上到下第二个按钮），再按第三个按钮 **REBOOT**，即可进入下载模式。之后都可以直接通过网页 OTA 更新。
Hold the **BOOT** button (second button from top) during startup, then press the third button **REBOOT** to enter download mode. After that, updates can be done directly via web OTA.

### 焊接提示
### Soldering Tips

焊接板子时，**LDO 5V→3.3V 先不要焊**，先确认 5V 供电正常后再焊上去，以免 5V 异常时损坏 3.3V 后级芯片。
When soldering the board, **do not solder the LDO 5V→3.3V first** — verify 5V power before soldering it to avoid damaging downstream 3.3V chips.

## 硬件
## Hardware

### 关键参数
### Key Specifications

| 参数 | 值 |
| Parameter | Value |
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

| 类型 | 材质 | 优缺点 |
| Type | Material | Pros/Cons |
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

| 功能 | GPIO | 说明 |
| Function | GPIO | Description |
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
| RGB_LED | 48 | WS2812B 可编程 RGB（仅旧板，新板与 I2C Slave 复用） / WS2812B programmable RGB (legacy boards only, shared with I2C Slave on new boards) |
| **米家传感器桥接（新板） / Xiaomi Sensor Bridge (new boards)** | | |
| XIAOMI_SDA | 47 | I2C Slave 数据线（带外部上拉） / I2C Slave data line (external pull-up) |
| XIAOMI_SCL | 48 | I2C Slave 时钟线（与 RGB_LED 复用，带外部上拉） / I2C Slave clock line (shared with RGB_LED, external pull-up) |
| XIAOMI_POWER | 10 | 米家传感器供电控制 / Xiaomi sensor power control |
| **控制 / Control** | | |
| BUZZER | 18 | 蜂鸣器 / Buzzer |
| RESET_BTN | 17 | 重置按键（长按 2.5s+ 恢复出厂） / Reset button (hold 2.5s+ for factory reset) |

</details>

## 快速开始
## Quick Start

### 环境准备
### Environment Setup

1. 安装 [Arduino IDE](https://www.arduino.cc/en/software)
1. Install [Arduino IDE](https://www.arduino.cc/en/software)
2. 安装 ESP32-S3 开发板支持包（Board Manager 搜索 `esp32`）
2. Install ESP32-S3 board support package (search `esp32` in Board Manager)
3. 安装所需库：
3. Install required libraries:

| 库名 | 用途 |
| Library | Purpose |
|---|---|
| ESPAsyncWebServer | 异步 Web 服务器 / Async web server |
| AsyncTCP | 异步 TCP / Async TCP |
| ArduinoJson | JSON 序列化 / JSON serialization |
| FastLED | WS2812B RGB LED |
| Preferences | NVS Flash 存储 / NVS Flash storage |
| esp_task_wdt | 看门狗定时器 / Watchdog timer |
| **AsyncMQTT_ESP32** | MQTT 客户端（作者 khoih-prog，**请务必安装此版本**） / MQTT client (by khoih-prog, **must install this version**) |

其余依赖（`Wire`、`SPIFFS`、`WiFi`、`HTTPClient`、`WiFiClientSecure`、`BLE`、`USB`/`USBHID`、`Update`、`Ticker`、`esp_task_wdt`、`esp_heap_caps` 等）随 ESP32 开发板包提供。
All other dependencies (`Wire`, `SPIFFS`, `WiFi`, `HTTPClient`, `WiFiClientSecure`, `BLE`, `USB`/`USBHID`, `Update`, `Ticker`, `esp_task_wdt`, `esp_heap_caps`, etc.) ship with the ESP32 board package.

> **注意**：MQTT 库请安装 **AsyncMQTT_ESP32**（作者 khoih-prog），不要安装其他 MQTT 库，API 不兼容。
> **Note**: For MQTT, install **AsyncMQTT_ESP32** (by khoih-prog) — do not install other MQTT libraries, as the API is incompatible.

> **BLE 补丁（使用米家蓝牙广播时必需）**：esp32 Arduino core 3.3.11 的 `BLEDevice::deinit()` 存在 GATT 对象树泄漏，会使 BLE 栈潮汐制持续泄漏内部 RAM。请应用 `patches/ble_core_leak_fix/ble_core_leak_fix.diff`，说明见 `patches/ble_core_leak_fix/README.md`；core 版本升级后需重新应用。
> **BLE patch (required for Mi Home BLE advertising)**: `BLEDevice::deinit()` in esp32 Arduino core 3.3.11 leaks the GATT object tree, so duty-cycling the BLE stack leaks internal RAM every cycle. Apply `patches/ble_core_leak_fix/ble_core_leak_fix.diff` (see `patches/ble_core_leak_fix/README.md`); re-apply after any core upgrade.

### 编译烧录
### Compile and Flash

1. 将 `sketch_jan14a.ino`、`partitions.csv` 与整个 `src/` 目录同步到 Arduino sketchbook 下的 `sketch_jan14a/` 目录，再用 Arduino IDE 打开该 sketch（命令行编译时同样以该目录为 sketch 路径）
1. Copy `sketch_jan14a.ino`, `partitions.csv`, and the entire `src/` directory into `sketch_jan14a/` under your Arduino sketchbook, then open that sketch in Arduino IDE (command-line builds use the same sketch path)
2. 选择开发板：ESP32-S3 Dev Module，并按如下配置（ESP32 core 3.3.11）：
2. Select board: ESP32-S3 Dev Module, with the following configuration (ESP32 core 3.3.11):

   | 选项 | 值 |
   | Option | Value |
   |---|---|
   | USB CDC On Boot | **Disabled** |
   | Flash Mode | **QIO 80MHz** |
   | Flash Size | **16MB** |
   | Partition Scheme | **Custom**（使用项目自带的 `partitions.csv`） / (using project's `partitions.csv`) |
   | PSRAM | **OPI PSRAM** |
   | USB Mode | **USB-OTG** |

3. 编译并烧录。使用 arduino-cli 时可按下列参数指定 FQBN，并用 `--output-dir` 固定固件输出目录；OTA 前核对 `.bin` 时间戳，避免刷入旧固件：
3. Compile and flash. With arduino-cli, use the FQBN below and set `--output-dir` for a deterministic output path; check the `.bin` timestamp before OTA to avoid flashing a stale image:

```bash
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=default,FlashMode=qio,FlashSize=16M,PartitionScheme=custom,PSRAM=opi,USBMode=default" --output-dir <output-dir> <sketchbook>/sketch_jan14a
```

### OTA 更新
### OTA Update

系统运行后，在 Web 仪表盘的固件升级面板拖拽上传 `.bin` 固件，对应接口为 `POST /firmware`（`/update` 与 `/config` 会重定向至根页面）。上传需要 Web 登录认证，固件须包含标识前缀 `SIG:OPENUPS-ESP32S3:VER:<版本号>` 且版本号不低于 `1.0.0`；校验通过后采用双分区升级。上传期间会主动释放 BLE 栈内存并保存全部模块数据。
After the system is running, drag-drop the `.bin` firmware in the Firmware Update panel of the web dashboard (`POST /firmware`; `/update` and `/config` redirect to `/`). Upload requires web authentication, and the image must contain the identifier prefix `SIG:OPENUPS-ESP32S3:VER:<version>` with version >= `1.0.0`; dual-partition OTA is used after verification. The BLE stack is released and all module data is saved before flashing.

## 首次使用
## First Use

### 按键操作说明
### Button Operations

| 按键 | 操作 | 效果 |
| Button | Operation | Effect |
|---|---|---|
| **SW_activate** | 短按 / Short press | 激活 BQ76920（电池接入或退出运输模式后使用） / Activate BQ76920 (after battery connection or exiting ship mode) |
| **SW_reset** | 长按数秒（运行中） / Hold for seconds (during operation) | 重置网络配置，进入 WiFi AP 热点模式 / Reset network config, enter WiFi AP hotspot mode |
| **SW_reset** | 开机时持续按住 / Hold during startup | 重新进入初始配置模式（清除 NVS 配置） / Re-enter initial configuration mode (clears NVS config) |
| **BOOT + RESET**（v2） | 启动时按住 BOOT，再按 RESET / Hold BOOT then press RESET at startup | 进入下载模式（首次烧录使用，之后可直接 OTA） / Enter download mode (for first flash, then use OTA) |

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
3. 按向导依次配置：WiFi → 网络 → 电池参数（含化学类型 NCM/LFP）→ 硬件 → MQTT（可选）
3. Follow the wizard: WiFi → Network → Battery parameters (including NCM/LFP chemistry) → Hardware → MQTT (optional)
4. 配置完成后系统自动重启，连接到你配置的 WiFi 网络；首次进入正常模式时需设置 Web 管理口令，之后访问设备 IP 需登录
4. After configuration, system auto-restarts and connects to your configured WiFi network; set the web admin password on first entry to normal mode, then log in when accessing the device IP

> WiFi 热点默认密码定义在 `src/WiFiManager.h`，公开部署前建议修改。如果需要重新进入配置模式，开机时**持续按住 SW_reset** 即可。
> The default WiFi hotspot password is defined in `src/WiFiManager.h` and should be changed before public deployment. To re-enter configuration mode, **hold SW_reset during startup**.

### 3. 电池保护参数配置
### 3. Battery Protection Parameters

**系统启动后，务必在配置页面正确设置电池保护参数，所有单位均为 mV 和 mA：**
**After system startup, you must correctly set battery protection parameters on the configuration page. All units are mV and mA:**

| 参数 | 说明 | 示例（3S NCM） |
| Parameter | Description | Example (3S NCM) |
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

- **状态总览** — SOC 进度条、电压/电流/温度、5 节电池电压（高亮最大/最小值）、均衡状态、充放电模式
- **Status Overview** — SOC progress bar, voltage/current/temperature, 5 cell voltages (max/min highlighted), balancing status, charge/discharge mode
- **BMS 状态** — 详细电池信息、电池电压统计、BQ76920 寄存器转储
- **BMS Status** — Detailed battery info, cell voltage statistics, BQ76920 register dump
- **电源状态** — 输入/输出功率、充电控制状态、BQ24780S/BQ24800 寄存器转储
- **Power Status** — Input/output power, charge control status, BQ24780S/BQ24800 register dump
- **系统配置** — WiFi、网络、BMS 参数与化学类型、充放电管理、定时充电窗口、硬件控制、米家蓝牙广播与传感器桥接（配对窗、解绑）
- **System Config** — WiFi, network, BMS parameters and chemistry, charge/discharge management, scheduled charging windows, hardware control, Mi Home BLE beacon and sensor bridge (pairing window, unbind)
- **Webhook 告警** — 自定义端点、32 条预置模板、值/状态触发器、异步测试与投递统计
- **Webhook Alerts** — Custom endpoints, 32 preset templates, value/state triggers, async test, and delivery statistics
- **ADC 校准** — 各 ADC 通道独立校准系数
- **ADC Calibration** — Independent calibration coefficients for each ADC channel
- **日志与诊断** — 按日日志文件查看与清理、崩溃环形缓冲、堆与 BLE/WiFi 共存状态、语言切换
- **Logs and Diagnostics** — Daily log viewing and cleanup, crash ring buffer, heap and BLE/WiFi coexistence status, language switch
- **固件升级** — OTA 在线更新
- **Firmware Update** — OTA online update

## API 接口
## API Endpoints

除 `/`、`/metrics` 与 `/api/auth/login`、`/api/auth/setup` 外，下列接口均需 Web 登录认证（Cookie 会话或 Basic Auth）。
All endpoints below require web authentication (Cookie session or Basic Auth), except `/`, `/metrics`, `/api/auth/login`, and `/api/auth/setup`.

| 端点 | 方法 | 说明 |
| Endpoint | Method | Description |
|---|---|---|
| `/` | GET | Web 仪表盘（`/config`、`/update` 重定向至此） / Web dashboard (`/config` and `/update` redirect here) |
| `/api/status` | GET | 系统状态 JSON / System status JSON |
| `/api/bms` | GET | BMS 数据 JSON / BMS data JSON |
| `/api/power` | GET | 电源数据 JSON / Power data JSON |
| `/metrics` | GET | Prometheus 文本格式指标（免认证） / Prometheus text format metrics (no auth) |
| `/api/auth/login`, `/api/auth/setup`, `/api/auth/change`, `/api/auth/logout` | POST | 登录、首次设置密码、修改密码、登出 / Login, initial password setup, password change, logout |
| `/api/calibration` | GET/POST | ADC 校准读写 / ADC calibration read/write |
| `/api/set-lang` | POST | 切换 Web 界面语言（zh/en） / Switch web UI language (zh/en) |
| `/api/webhook/presets` | GET | 获取预置告警模板 / List webhook alert presets |
| `/api/webhook` | GET/POST | Webhook 端点与触发器配置读写 / Webhook endpoints and triggers read/write |
| `/api/webhook/test`, `/api/webhook/test-result` | POST/GET | 异步测试投递与结果轮询 / Async test delivery and result polling |
| `/api/miot/pair`, `/api/miot/unbind` | POST | 开启米家配对窗（120 秒）、解绑身份 / Open Mi Home pairing window (120 s), unbind identity |
| `/api/diag`, `/api/diag/auth`, `/api/diag/authlog` | GET | 堆与 BLE/WiFi 共存诊断、认证链路记录 / Heap and BLE/WiFi coexistence diagnostics, auth trace |
| `/api/crash` | GET | 崩溃环形缓冲报告（跨复位保留） / Crash ring buffer report (retained across resets) |
| `/api/raw-files`, `/api/raw-file`, `/api/log-files`, `/api/log-file` | GET | SPIFFS 原始采样与日志文件列表/下载 / SPIFFS raw sample and log file listing/download |
| `/api/log-delete`, `/api/log-clear` | POST | 删除单个日志或清空全部日志（需 `DEBUG_MODE`） / Delete one log or clear all logs (requires `DEBUG_MODE`) |
| `/save` | POST | 保存配置 / Save configuration |
| `/firmware` | POST | OTA 固件上传 / OTA firmware upload |
| `/bms/shipmode` | POST | 进入 BMS 运输模式 / Enter BMS ship mode |
| `/bms/reset-data` | POST | 重置 BMS 统计数据 / Reset BMS statistical data |
| `/api/restart` | POST | 重启设备 / Restart device |
| `/api/clear-tips` | POST | 清除前端提示 / Clear UI tips |
| `/ws` | WebSocket | 状态订阅；客户端每 3 秒发送 `get`，服务端至少间隔 1 秒响应 / Status channel; client sends `get` every 3 s, server responds with >=1 s spacing |

## 架构概览
## Architecture Overview

```
┌─────────────────────────────────────────────────────────┐
│                    SystemManagement                      │
│              (FSM: INIT → NORMAL → WARNING → CRITICAL)  │
├──────────┬──────────┬──────────┬──────────┬─────────────┤
│   BMS    │  Power   │ Hardware │ WebServer│  WiFiManager│
│ (BQ76920)│(BQ24780S/│Interface │ + OTA    │   STA/AP    │
│          │ BQ24800) │          │          │             │
├──────────┴──────────┴──────────┴──────────┴─────────────┤
│                     EventBus (Pub/Sub)                   │
├─────────────────────────────────────────────────────────┤
│              Global State (Blackboard)                   │
│         System_Global_State (all telemetry)              │
├─────────────────────────────────────────────────────────┤
│            Driver Layer (I2C + CRC)                      │
│      BQ24780S/BQ24800 Driver |  BQ76920 Driver           │
└─────────────────────────────────────────────────────────┘
```

**额外服务：**
**Additional Services:**
- **UPS HID Service** — USB HID 协议，主机识别为标准 UPS / USB HID protocol, host recognizes as standard UPS
- **MQTT Service** — Home Assistant 自动发现 + 指数退避重连 / Home Assistant auto-discovery with exponential reconnect backoff
- **WebhookManager** — 后台告警投递、预置模板、触发/解除生命周期与 HTTPS 校验 / Background alert delivery, presets, trigger/resolve lifecycle, HTTPS verification
- **XiaomiBeaconBridge / XiaomiSensorBridge** — MiBeacon v5 加密广播与 SHTC3 I2C Slave 模拟 / MiBeacon v5 encrypted advertising and SHTC3 I2C slave emulation
- **ConfigManager** — NVS 双槽 CRC32 快照、原子提交与变更分类 / Dual-slot CRC32 NVS snapshots, atomic commit, change classification
- **CrashRing / DebugLogger** — RTC 内存崩溃记录与 SPIFFS 文件日志 / RTC-memory crash records and SPIFFS file logging
- **Web Auth / i18n** — 会话与 Basic Auth 认证、中英文语言包 / Session and Basic Auth login, Chinese/English i18n

## 分区布局
## Partition Layout

| 分区 | 类型 | 大小 | 说明 |
| Partition | Type | Size | Description |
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
├── sketch_jan14a.ino              # 主程序入口 / Main program entry
├── partitions.csv                 # 分区表 / Partition table
├── AGENTS.md                      # 编译与板级配置说明 / Build and board configuration notes
├── aboutme.md                     # 早期设计说明 / Early design notes
├── .gitignore                     # 本地产物忽略规则 / Local build artifact ignore rules
├── src/
│   ├── bq24780s.h/.cpp            # BQ24780S/BQ24800 充电芯片驱动 / BQ24780S/BQ24800 charger driver
│   ├── bq76920.h/.cpp             # BQ76920 电池监控驱动 / BQ76920 battery monitor driver
│   ├── i2c_interface.h/.cpp       # I2C 通信（含 CRC） / I2C communication (with CRC)
│   ├── pins_config.h              # 引脚定义 / Pin definitions
│   ├── data_structures.h          # 数据结构定义 / Data structure definitions
│   ├── battery_chemistry.h        # 电池化学类型定义（NCM/LFP） / Battery chemistry definitions (NCM/LFP)
│   ├── hardware_interface.h/.cpp  # GPIO/ADC/LED/蜂鸣器/按键 / GPIO/ADC/LED/buzzer/button
│   ├── bms.h/.cpp                 # BMS 基类与工厂 / BMS base class and factory
│   ├── bms_ncm.h/.cpp             # 三元锂 BMS 实现 / NCM BMS implementation
│   ├── bms_lfp.h/.cpp             # 磷酸铁锂 BMS 实现 / LFP BMS implementation
│   ├── power_management.h/.cpp    # 充放电管理 / Charge/discharge management
│   ├── work_schedule.h            # 任务调度闸门与 Webhook 积压队列 / Task scheduling gates and Webhook backlog
│   ├── system_management.h/.cpp   # 系统状态机 / System state machine
│   ├── config_manager.h/.cpp      # NVS 配置管理 / NVS configuration management
│   ├── web_server.h/.cpp          # HTTP/WebSocket/Prometheus/OTA/认证 / HTTP/WebSocket/Prometheus/OTA/auth
│   ├── WiFiManager.h/.cpp         # WiFi 管理 / WiFi management
│   ├── event_bus.h                # 事件总线 / Event bus
│   ├── event_types.h              # 事件类型定义 / Event type definitions
│   ├── ups_hid_service.h/.cpp     # USB HID UPS 服务 / USB HID UPS service
│   ├── mqtt_service.h/.cpp        # MQTT + HA 自动发现 / MQTT + HA auto-discovery
│   ├── webhook_manager.h/.cpp     # Webhook 告警投递 / Webhook alert delivery
│   ├── webhook_presets.h/.cpp     # Webhook 预置告警模板 / Webhook alert presets
│   ├── webhook_types.h            # Webhook 数据类型 / Webhook data types
│   ├── crash_ring.h/.cpp          # 崩溃环形缓冲 / Crash ring buffer
│   ├── debug.h/.cpp               # 调试日志（含文件日志） / Debug logging (including file log)
│   ├── i18n.h/.cpp                # 中英文语言包切换 / Chinese/English i18n
│   ├── i18n_strings_zh.h          # 中文文案 / Chinese strings
│   ├── i18n_strings_en.h          # 英文文案 / English strings
│   ├── time_utils.h/.cpp          # NTP 时间管理 / NTP time management
│   ├── utils.h/.cpp               # 工具函数 / Utility functions
│   ├── shtc3.h/.cpp               # SHTC3 温湿度传感器驱动 / SHTC3 sensor driver
│   ├── SHTC3_Simulator.h/.cpp     # SHTC3 温湿度传感器模拟（I2C Slave） / SHTC3 sensor simulation (I2C Slave)
│   ├── XiaomiSensorBridge.h/.cpp  # 米家温湿度计数据桥接 / Xiaomi sensor data bridge
│   ├── XiaomiBeaconBridge.h/.cpp  # 米家 MiBeacon 广播伪装（领普温湿度计 KS2） / Mi Home MiBeacon spoofing (Linptech KS2)
│   ├── miot/                      # MiBeacon v5 认证与广播协议栈（可移植 C + ESP32 端口） / MiBeacon v5 auth & beacon protocol stack (portable C + ESP32 port)
│   └── templates/                 # Web UI 模板 / Web UI templates
│       ├── html_templates.h       # HTML 页面结构 / HTML page structure
│       ├── css_templates.h        # 样式表 / Stylesheet
│       ├── js_templates.h         # JavaScript 逻辑 / JavaScript logic
│       ├── page_templates.h       # 页面模板片段 / Page template fragments
│       └── auth_templates.h       # 登录页面模板 / Login page template
├── hardware/
│   ├── openups_hardware.epro2     # 硬件工程文件(v1) / Hardware project file (v1)
│   ├── openups_gerber.zip         # Gerber 生产文件 / Gerber production files
│   ├── 原理图.pdf / PCB.pdf        # v1 原理图与 PCB 图 / v1 schematic and PCB layout
│   ├── ups外壳.stl 等              # 3D 打印外壳（stl/skp/dxf/dae/3ds） / 3D printed enclosure files
│   ├── ups_backup/                # 历史工程备份 / Historical project backups
│   └── v2/                        # v2 版本硬件文件 / v2 hardware files
│       ├── openups_all.epro2      # v2 硬件工程文件 / v2 hardware project file
│       ├── openups_v2_原理图.pdf   # v2 原理图 / v2 schematic
│       ├── PCB_4层非开发板版本.pdf # v2 PCB 图 / v2 PCB layout
│       ├── Gerber_4层非开发板版本_openups.zip  # v2 Gerber 生产文件 / v2 Gerber production files
│       ├── BOM_4层非开发板版本_openups.xlsx    # v2 物料清单 / v2 Bill of Materials
│       └── readme.txt             # v2 版本说明 / v2 version notes
├── doc/                           # 芯片手册与寄存器文档 / Chip datasheets and register guides
├── docs/                          # 设计审查、LFP 移植与 Webhook 预置文档 / Reviews, LFP porting, Webhook preset docs
│   └── tools/                     # OCV 表校准与日志分析脚本 / OCV calibration and log analysis scripts
├── patches/                       # ESP32 core BLE 内存泄漏修复补丁 / ESP32 core BLE leak fix patch
└── tests/                         # 自动化测试脚本 / Automated test scripts
```

> `build/` 与 `firmware/` 为本地构建产物目录，已由 `.gitignore` 忽略，不属于发布内容。
> `build/` and `firmware/` are local build output directories excluded by `.gitignore`.

## 已知限制
## Known Limitations

- 当前固件版本为 **1.5.16**，仍处于持续开发阶段
- Current firmware version is **1.5.16**; development is ongoing
- **支持 NCM（默认）与 LiFePO4**：LFP 首次使用需要满电/空电锚点校准，锚点之间不进行 SOH 学习；切换化学类型会清除已学习的电池数据并重启设备
- **Both NCM (default) and LiFePO4 are supported**: LFP requires full/empty anchor calibration on first use and performs no SOH learning between anchors; changing chemistry clears learned battery data and restarts the device
- SOC 计算首次使用需要一次完整充放电循环（或满电/空电锚点）进行校准
- SOC calculation requires one full charge/discharge cycle (or full/empty anchor) for calibration on first use
- SPIFFS 挂载失败时不会自动格式化已有分区，Webhook 与文件日志功能依赖 SPIFFS；恢复出厂确认后可重新格式化
- SPIFFS mount failure does not auto-format existing data; Webhook and file logging require SPIFFS, which can be reformatted after factory-reset confirmation
- 硬件设计基于 EasyEDA Pro，暂无 KiCad 版本
- Hardware design is based on EasyEDA Pro, no KiCad version yet
- WiFi AP 默认密码定义在 `src/WiFiManager.h`，公开部署前应修改；Web 管理口令在首次进入正常模式时设置
- The default WiFi AP password is defined in `src/WiFiManager.h` and should be changed before public deployment; the web login password is set on first entry to normal mode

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

AI 时代，人人都是高级程序员。无论是代码优化、Bug 修复、功能增强还是文档改进，都欢迎参与。
In the AI era, everyone is a senior programmer. Whether it's code optimization, bug fixes, feature enhancements, or documentation improvements — all contributions are welcome.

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

米家接入功能（`src/miot/` 协议栈与 `XiaomiBeaconBridge` 胶水层）移植自开源项目 **[miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)**——一套纯 C 的 MiBeacon v5 / MIoT BLE Spec v2 设备端 SDK，以 44 台真机验证的设备档案著称。本项目使用的领普 KS2（KS2BB）档案（含对象号、按键事件帧格式）即来自该项目的 `esp32/ks2_adv` 工程。感谢作者把米家蓝牙伪装协议从"黑魔法"变成了可读的文档和代码。
The Mi Home integration (`src/miot/` protocol stack and the `XiaomiBeaconBridge` glue layer) is ported from **[miot-ble-sdk](https://github.com/haohaozi328-arch/miot-ble-sdk)** — a pure-C device-side SDK for MiBeacon v5 / MIoT BLE Spec v2, known for its 44 real-device-verified profiles. The Linptech KS2 (KS2BB) profile used here (object IDs, button-event frame formats) comes from its `esp32/ks2_adv` project. Thanks to the author for turning Mi Home BLE spoofing from black magic into readable docs and code.

AI 时代，人人都是高级程序员。
In the AI era, everyone is a senior programmer.

## 许可证
## License

本项目为开源项目，详见仓库许可信息。
This is an open source project. See repository license information for details.