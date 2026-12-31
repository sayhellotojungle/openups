/*
 * UPS Control System for ESP32 with BQ24780S and BQ76920
 */

#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <time.h>
#include <esp_task_wdt.h>

#include "src/debug.h"
#include "src/battery_chemistry.h"
#include "src/data_structures.h"
#include "src/pins_config.h"
#include "src/config_manager.h"
#include "src/hardware_interface.h"
#include "src/web_server.h"
#include "src/i2c_interface.h"
#include "src/bq24780s.h"
#include "src/bq76920.h"
#include "src/bms.h"
#include "src/power_management.h"
#include "src/system_management.h"
#include "src/WiFiManager.h"
#include "src/time_utils.h"
#include <SPIFFS.h>
#include <esp_partition.h>
#include "src/ups_hid_service.h"
#include "src/mqtt_service.h"
#include "src/XiaomiSensorBridge.h"
#include "src/XiaomiBeaconBridge.h"
#include <new>
#include "src/shtc3.h"
#include "src/webhook_manager.h"
#include "src/crash_ring.h"

// =============================================================================
// OTA 固件特征标签
// 格式: "SIG:<PROJECT_NAME>:VER:<VERSION>"
// =============================================================================
char FIRMWARE_ID_TAG[50];

// =============================================================================
// Global Objects
// =============================================================================

ConfigManager configManager;
HardwareInterface* hardware = nullptr;
BMS* bms = nullptr;
PowerManagement* powerManagement = nullptr;
SystemManagement* systemManager = nullptr;
WebServer* webServer = nullptr;
WiFiManager* wifiManager = nullptr;

Configuration* systemConfig = nullptr;
BMS_Config_t* bmsConfig = nullptr;
Power_Config_t* powerConfig = nullptr;

bool g_force_factory_reset = false;
bool g_is_new_board = false;

UPS_HID_Service* upsHidService = nullptr;
MQTTService* mqttService = nullptr;
SHTC3* shtc3 = nullptr;
WebhookManager* webhookManager = nullptr;
bool g_spiffs_available = false;

// =============================================================================
// Helper Functions
// =============================================================================

bool checkFactoryReset() {
  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);
  char version[] = "SIG:OPENUPS-ESP32S3:VER:1.5.16";
  strcpy(FIRMWARE_ID_TAG, version);
  DBG.println(F("Checking for factory reset button..."));
  
  const unsigned long detectionTimeout = 3000;
  const unsigned long minPressDuration = 2500;
  unsigned long startTime = millis();
  unsigned long pressStartTime = 0;
  bool buttonPressed = false;
  
  while (millis() - startTime < detectionTimeout) {
    if (digitalRead(RESET_BUTTON_PIN) == LOW) {
      if (!buttonPressed) {
        pressStartTime = millis();
        buttonPressed = true;
        DBG.println(F("Reset button pressed, timing..."));
      }
      if (millis() - pressStartTime >= minPressDuration) {
        DBG.println(F("Factory Reset Triggered!"));
        return true;
      }
    } else if (buttonPressed) {
      DBG.println(F("Button released too early (< 2.5s)"));
      buttonPressed = false;
    }
    delay(1);
  }
  
  DBG.println(F("Normal Boot"));
  return false;
}

// 板型检测: GPIO47新板有外部上拉或下拉，旧板浮空
// 浮空: PULLUP读HIGH, PULLDOWN读LOW (跟随内部电阻)
// 有外部上下拉: 内部电阻被外部覆盖，两个读值不会同时满足浮空特征
bool detectBoardRevision() {
    pinMode(XIAOMI_SDA_PIN, INPUT_PULLUP);
    delay(2);
    bool valUp = digitalRead(XIAOMI_SDA_PIN);

    pinMode(XIAOMI_SDA_PIN, INPUT_PULLDOWN);
    delay(2);
    bool valDown = digitalRead(XIAOMI_SDA_PIN);

    pinMode(XIAOMI_SDA_PIN, INPUT);

    bool isFloating = valUp && !valDown;
    bool isNew = !isFloating;
    DBG.printf_P(PSTR("Board: PULLUP=%d PULLDOWN=%d -> %s board\n"),
                   valUp, valDown, isNew ? "NEW" : "OLD");
    return isNew;
}

bool spiffsPartitionNeverFormatted() {
  const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
  if (!part) return false;
  uint8_t buf[16];
  if (esp_partition_read(part, 0, buf, sizeof(buf)) != ESP_OK) return false;
  for (size_t i = 0; i < sizeof(buf); i++) {
    if (buf[i] != 0xFF) return false;
  }
  return true;
}

template<typename T>
bool initModule(T*& module, const char* name) {
  unsigned long startTime = millis();
  DBG.printf_P(PSTR("%s::begin() started\n"), name);
  
  if (!module->begin()) {
    DBG.printf_P(PSTR("%s::begin() failed after %lu ms\n"), name, millis() - startTime);
    return false;
  }
  
  DBG.printf_P(PSTR("%s::begin() completed in %lu ms\n"), name, millis() - startTime);
  return true;
}

// =============================================================================
// System Initialization
// =============================================================================

bool initializeSystemModules() {
  DBG.println(F("=== Starting System Module Initialization ==="));
  
  // Step 1: ConfigManager
  DBG.println(F("Step 1: Initializing ConfigManager..."));
  configManager.begin();
  bool needsConfig = configManager.loadConfiguration(g_force_factory_reset);
  DBG.println(needsConfig ? F("ConfigManager: CONFIG MODE") : F("ConfigManager: NORMAL MODE"));
  delay(1);
  
  systemConfig = configManager.getSystemConfig();
  bmsConfig = configManager.getBMSConfig();
  powerConfig = configManager.getPowerConfig();
  
  if (!systemConfig || !bmsConfig || !powerConfig) {
    DBG.println(F("ERROR: Failed to get configuration pointers"));
    return false;
  }
  
  // Step 2: HardwareInterface
  DBG.println(F("Step 2: Initializing HardwareInterface..."));
  hardware = new HardwareInterface(*systemConfig, !g_is_new_board);
  if (!initModule(hardware, "HardwareInterface")) {
    delete hardware;
    hardware = nullptr;
    return false;
  }
  if (g_force_factory_reset) {
    hardware->setBuzzer(BUZZER_MODE_BEEP_ONCE);
  }
  
  delay(1);
  
  // Config mode: skip heavy modules
  if (needsConfig) {
    DBG.println(F("=== CONFIG MODE: Skipping BMS/Power/System modules ==="));
    bms = nullptr;
    powerManagement = nullptr;
    systemManager = nullptr;
    
    DBG.println(F("Step 6: Initializing WebServer (CONFIG MODE)..."));
    webServer = new WebServer(&configManager, nullptr, 80);
    
    DBG.println(F("Step 7: Initializing WiFiManager..."));
    wifiManager = new WiFiManager(hardware);
    delay(1);
    
    hardware->setLED(POWER_LED_PIN, LED_MODE_BLINK_SLOW);
    hardware->setRGBLED(RGB_MODE_BREATHING, {0, 0, 255});
    DBG.println(F("=== CONFIG MODE Initialization Complete ==="));
    return true;
  }
  
  // Normal mode: full initialization
  // Step 3: BMS
  DBG.println(F("Step 3: Initializing BMS..."));
  bms = BMS::create(static_cast<BatteryChemistry_t>(bmsConfig->chemistry),
                    hardware->getI2CInterface(), *bmsConfig);
  
  if (!initModule(bms, "BMS")) {
    DBG.println(F("WARNING: BMS not found, running in limited mode"));
    delete bms;
    bms = nullptr;
  }

  // Step 3.5: SHTC3 温湿度传感器（可选，共用 BMS 的 I2C 总线）
  DBG.println(F("Step 3.5: Initializing SHTC3..."));
  shtc3 = new SHTC3(hardware->getI2CInterface());
  if (!shtc3->begin()) {
    DBG.println(F("WARNING: SHTC3 not found, skipping"));
    delete shtc3;
    shtc3 = nullptr;
  }
  delay(1);

  // Step 4: PowerManagement
  DBG.println(F("Step 4: Initializing PowerManagement..."));
  DBG.printf_P(PSTR("PowerManagement: BMS pointer is %s\n"), bms ? "valid" : "nullptr");
  powerManagement = new PowerManagement(*powerConfig, *hardware);
  if (!initModule(powerManagement, "PowerManagement")) {
    DBG.println(F("WARNING: PowerManagement not found, running without charging control"));
    delete powerManagement;
    powerManagement = nullptr;
  }
  delay(1);
  
  // Step 5: UPS HID Service (conditional based on config)
  DBG.println(F("Step 5: Initializing UPS HID Service..."));
  if (systemConfig->hid_enabled) {
    upsHidService = new UPS_HID_Service();
    upsHidService->setDeviceIdentifier(systemConfig->identifier);
    upsHidService->setCapacityMode(systemConfig->hid_report_mode);
    upsHidService->setBatteryConfig(bmsConfig->cell_count,
        getChemistryLimits((BatteryChemistry_t)bmsConfig->chemistry).nominal_cell_mV,
        bmsConfig->nominal_capacity_mAh);
    //暂不启动，等待系统启动稳定后启动
  } else {
    DBG.println(F("UPS HID Service disabled in configuration"));
    upsHidService = nullptr;
  }
  delay(1);

  // Step 5.5: Xiaomi Sensor Bridge (仅新板, 条件创建, 延迟启动)
  XiaomiSensorBridge* xiaomiBridge = nullptr;
  if (g_is_new_board && systemConfig->xiaomi_sensor_enabled) {
      DBG.println(F("Step 5.5: Xiaomi Sensor Bridge (will start delayed)..."));
      xiaomiBridge = new XiaomiSensorBridge();
      xiaomiBridge->setConfig(systemConfig);
  } else {
      if (!g_is_new_board) {
          DBG.println(F("Xiaomi Sensor Bridge: skipped (old board)"));
      } else {
          DBG.println(F("Xiaomi Sensor Bridge: disabled in config"));
      }
  }
  delay(1);

  // Step 5.6: MiBeacon 蓝牙广播 (伪装领普温湿度计 KS2 / KS2BB)
  // 额外通道：新旧板均启用，与 I2C 传感器桥接并存（桥接是独立的实体设备）
  DBG.println(F("Step 5.6: Initializing MiBeacon bridge..."));
  g_xiaomi_beacon = new (std::nothrow) XiaomiBeaconBridge();
  if (!g_xiaomi_beacon) DBG.println(F("MiBeacon: insufficient memory, disabled"));
  delay(1);

  // Step 6: SystemManagement
  DBG.println(F("Step 6: Initializing SystemManagement..."));
  // MQTT Service initialization (conditional based on config)
  if (systemConfig->mqtt_broker[0] != 0 && systemConfig->mqtt_port > 0) {
    mqttService = new MQTTService();
  }

  // SystemManagement with optional MQTT service
  systemManager = new SystemManagement(*hardware, bms, powerManagement, configManager, upsHidService, mqttService, xiaomiBridge, shtc3, g_xiaomi_beacon);
  if (!systemManager->initialize()) {
    DBG.println(F("ERROR: Failed to initialize SystemManagement"));
    delete systemManager;
    systemManager = nullptr;
    delete shtc3;
    shtc3 = nullptr;
    return false;
  }
  DBG.println(F("SystemManagement initialized successfully"));
  delay(1);

  // Step 6.5: WebhookManager 延迟启动
  // 与 HID / MQTT / XiaomiBridge 一致，在 SystemManagement::onDelayedStart() 中启动
  delay(1);

  // Step 7: WebServer
  DBG.println(F("Step 7: Initializing WebServer..."));
  webServer = new WebServer(&configManager, systemManager, 80);
  delay(1);
  
  // Step 8: WiFiManager
  DBG.println(F("Step 8: Initializing WiFiManager..."));
  wifiManager = new WiFiManager(hardware);
  delay(1);
  
  DBG.println(F("=== All System Modules Initialized Successfully ==="));
  return true;
}

// =============================================================================
// Arduino Setup
// =============================================================================

void setup() {
  CrashRing::begin();   // 黑匣子最先初始化：RTC 环形缓冲跨 panic/WDT 复位保留
  DBG.begin(115200);

  // 任务看门狗说明：
  // - IDF 启动时已自动初始化 task WDT（CONFIG_ESP_TASK_WDT_INIT=y, 超时 5s, 超时 panic 重启），
  //   再调 esp_task_wdt_init 是二次初始化（返回 INVALID_STATE，无效）
  // - 注册必须放在 setup() 末尾（enableLoopWDT 为 core 函数，见 esp32-hal）：此时 WiFi/SPIFFS 等长初始化已完成，
  //   否则 setup 阻塞超 5s 就会触发看门狗复位

  // 初始化 SPIFFS 文件系统
  g_force_factory_reset = checkFactoryReset();
  g_is_new_board = detectBoardRevision();

  bool spiffsReady = SPIFFS.begin(false);
  if (!spiffsReady) {
    bool neverFormatted = spiffsPartitionNeverFormatted();
    if (neverFormatted) {
      DBG.println(F("SPIFFS: No filesystem on partition, first-time format"));
    } else if (g_force_factory_reset) {
      DBG.println(F("SPIFFS: Mount failed, factory reset confirmed, formatting"));
    } else {
      DBG.println(F("SPIFFS: Mount failed, existing data preserved (hold reset at boot to force format)"));
    }
    if (neverFormatted || g_force_factory_reset) {
      if (SPIFFS.format()) {
        spiffsReady = SPIFFS.begin(false);
      } else {
        DBG.println(F("SPIFFS: Format failed"));
      }
    }
  }
  g_spiffs_available = spiffsReady;
  DBG.println(spiffsReady ? F("SPIFFS: Mounted OK") : F("SPIFFS: UNAVAILABLE, SPIFFS-backed features disabled"));

  // 初始化日志系统（DEBUG_MODE=1时生效）
  #if DEBUG_MODE
  if (spiffsReady) {
    DebugLogger::getInstance().begin(SPIFFS, DEFAULT_LOG_MODE);
    DBG.println(F("DebugLogger: Initialized"));
  }
  #endif

  if (g_force_factory_reset) {
    XiaomiBeaconBridge::erasePersisted();
    DBG.println(F("MiBeacon: binding identity erased (factory reset)"));
  }

  DBG.println(F("=== UPS Control System Starting ==="));
  DBG.printf_P(PSTR("Build: %s %s\n"), __DATE__, __TIME__);

  if (!initializeSystemModules()) {
    DBG.println(F("FATAL Error: System initialization failed"));
    DBG.println(F("Restarting in 500ms..."));
    delay(500);
    // 此处尚未 enableLoopWDT()，while(1) 不会触发看门狗，设备会永久挂死
    ESP.restart();
  }
  
  // WiFi setup - 统一使用begin()处理所有情况
  DBG.println(F("Initializing WiFi Manager..."));
  wifiManager->begin(systemConfig);
  
  DBG.println(F("Starting WebServer..."));
  webServer->begin();
  
  initTimeSystem(28800, systemConfig->ntp_server);

  // 注册 loopTask 到任务看门狗：core 主循环每次进入 loop() 前自动喂狗。
  // 必须在所有长耗时初始化（WiFi 连接/扫描、SPIFFS 格式化）之后，
  // 否则 setup() 阻塞超过 5s（IDF 默认超时）会触发看门狗复位
  enableLoopWDT();

  DBG.println(F("=== System Setup Complete ==="));
}

// =============================================================================
// Arduino Loop
// =============================================================================

void loop() {
  // 喂狗由 core 主循环在每次 loop() 前自动执行（enableLoopWDT 注册后生效）
  CrashRing::heartbeat(!systemManager ? 2 : (systemManager->isSystemReady() ? 0 : 1));
#if DEBUG_MODE
  DebugLogger::getInstance().service();
#endif
  if (wifiManager) wifiManager->loop();
  updateTimeSystem();
  
  // Config mode: only basic services, reduced frequency to save power
  if (!systemManager) {
    hardware->update();
    delay(500);  // 降低循环频率，减少芯片发热
    return;
  }
  
  if (!systemManager->isSystemReady()) {
    delay(100);
    return;
  }
  
  systemManager->update();
  
  // WebSocket 数据推送已移至客户端 "get" 消息驱动（onWsEvent 中处理），
  // 避免从主循环跨任务调用 ws.textAll() 导致数据竞争
  
  // 定期清理断开的 WebSocket 客户端，防止 20+ 天运行后内存泄漏
  static unsigned long lastWsCleanup = 0;
  if (millis() - lastWsCleanup > 60000) {
    webServer->cleanupWsClients();
    lastWsCleanup = millis();
  }

  delay(10);
}
