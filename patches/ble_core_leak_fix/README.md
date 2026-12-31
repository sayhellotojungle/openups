# Arduino core BLE 泄漏补丁（ble_core_leak_fix）

**适用**：esp32 Arduino core **3.3.11**（`%LOCALAPPDATA%\Arduino15\packages\esp32\hardware\esp32\3.3.11\libraries\BLE\src`）

**为什么**：固件 v1.5.0 起 MiBeacon 广播采用"栈潮汐制"（BLE 栈运行时反复 init/deinit）。core 的 `BLEDevice::deinit()` 只 `delete m_pServer`，而 `BLEServer` 没有析构函数、`~BLEService` 不删特征、`~BLECharacteristic` 不删描述符、`removeDescriptor` 只有声明没实现——每个上栈/拆栈循环泄漏整棵 GATT 对象树（约 4-6KB 内部 RAM，144 周期/天 ≈ 0.6-0.9MB/天），会把"内部 RAM 饿死"病灶以更快节奏引回。本补丁在三层析构里做级联删除（+两处 `delete[]` 修正）。

**内容**：
- `ble_core_leak_fix.diff` — 五个文件的完整 diff（BLEServer.h/.cpp、BLEService.cpp、BLECharacteristic.cpp、BLEDevice.cpp）
- `orig_*` — 补丁前的原文件备份（可用于回退）

**补丁点**：
1. `BLEServer` 新增级联析构（deinit 删 server 时连带 services→characteristics→descriptors）。
2. `~BLEService` 级联删特征；svcdef 三处 `delete`→`delete[]` 修正。
3. `~BLECharacteristic` 级联删描述符。
4. `BLEDevice::deinit` 的对象删除块移到 host/controller 停止之后（关闭"拆除窗口内 host 事件触碰已删对象"的理论 UAF）。
5. `BLECharacteristic::addDescriptor`（v1.5.2 行为修复）：移除 NimBLE 下对 0x2902 的"提前 return 不入 map"——本 core 的 NimBLE **不会**自动创建 CCCD（`BLEService::start()` 严格按 descriptor map 生成 `ble_gatt_dsc_def`），此前米家订阅 CCCD 无处可写、所有 Notify 被 core 以"无订阅者"丢弃（认证 -55 根因之一）。现在 0x2902 与普通描述符一样入 map、随级联析构释放。
6. 工程侧配套（v1.5.2）：`buildGatt_` 为 8 个 notify 特征重新 `addDescriptor(new BLE2902())`；`gapEventCb_` 将 GAP 事件转发 `BLEServer::handleGATTServerEvent`（裸 `ble_gap_adv_start` 起广播时 server 收不到任何 GAP 事件，onConnect/onSubscribe/onMtuChanged 全灭——-55 根因之二）。
7. `BLEServer.h`（v1.5.2 配套）：NimBLE 版 `static handleGATTServerEvent(ble_gap_event*, void*)` 由 private 提升为 public——工程非友元类要直连它做 GAP 转发（审查实证：private 下编译硬报错）。

**应用/恢复**：
- 应用：比对 `ble_core_leak_fix.diff` 手工打回，或 core 升级后用 `orig_*` 对照重打。
- 回退：把 `orig_*` 复制回 core 目录对应文件名（去掉 `orig_` 前缀）。

**验证**：固件 `/api/diag` 的 `cycles`（拆/上栈周期数）与 `int_post_down`（每次拆栈后内部 DRAM）——修复生效时 `int_post_down` 跨周期波动应 ≤±2KB；若随 cycles 单调下移即泄漏未除。

**注意**：core 升级（换版本号）目录不同、补丁不自动带过去；重刷 esp32 平台包后需重新应用，否则潮汐制会退化为每周期泄漏。
