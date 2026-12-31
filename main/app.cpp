#include "runtime.h"
#include <driver/gpio.h>
#include <esp_task_wdt.h>
#include <esp_ota_ops.h>
#include <esp_log.h>
#include <nvs_flash.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <unistd.h>
#include <cstring>
#include <new>
#include "debug.h"
#include "battery_chemistry.h"
#include "data_structures.h"
#include "pins_config.h"
#include "config_manager.h"
#include "hardware_interface.h"
#include "web_server.h"
#include "i2c_interface.h"
#include "bq24780s.h"
#include "bq76920.h"
#include "bms.h"
#include "power_management.h"
#include "system_management.h"
#include "WiFiManager.h"
#include "time_utils.h"
#include <esp_spiffs.h>
#include <esp_partition.h>
#include "ups_hid_service.h"
#include "mqtt_service.h"
#include "XiaomiSensorBridge.h"
#include "XiaomiBeaconBridge.h"
#include "shtc3.h"
#include "webhook_manager.h"

static const char versionTag[] __attribute__((section(".rodata_custom_desc"))) = "SIG:OPENUPS-ESP32S3:VER:2.0.0";
char FIRMWARE_ID_TAG[50];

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
std::atomic<WebhookManager*> publishedWebhook{nullptr};
bool g_spiffs_available = false;

bool checkFactoryReset() {
  constexpr auto pin = gpio_num_t(RESET_BUTTON_PIN);
  gpio_set_direction(pin, GPIO_MODE_INPUT);
  gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
  const unsigned long detectionTimeout = 3000;
  const unsigned long minPressDuration = 2500;
  unsigned long startTime = millis();
  unsigned long pressStartTime = 0;
  bool buttonPressed = false;

  while (millis() - startTime < detectionTimeout) {
    if (gpio_get_level(pin) == 0) {
      if (!buttonPressed) {
        pressStartTime = millis();
        buttonPressed = true;
        DBG.println("Reset button pressed, timing...");
      }
      if (millis() - pressStartTime >= minPressDuration) {
        DBG.println("Factory Reset Triggered!");
        return true;
      }
    } else if (buttonPressed) {
      DBG.println("Button released too early (< 2.5s)");
      buttonPressed = false;
    }
    delay(1);
  }

  DBG.println("Normal Boot");
  return false;
}

bool detectBoardRevision() {
    constexpr auto pin = gpio_num_t(XIAOMI_SDA_PIN);
    gpio_set_direction(pin,GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin,GPIO_PULLUP_ONLY);
    delay(2);
    bool up = gpio_get_level(pin);
    gpio_set_pull_mode(pin,GPIO_PULLDOWN_ONLY);
    delay(2);
    bool down = gpio_get_level(pin);
    gpio_set_pull_mode(pin,GPIO_FLOATING);
    return !up || down;
}

bool spiffsPartitionNeverFormatted() {
  const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
  if (!part) return false;
  uint8_t buf[512];
  for (size_t off=0; off<part->size; off+=sizeof(buf)) {
    if (esp_partition_read(part, off, buf, sizeof(buf)) != ESP_OK) return false;
  for (size_t i = 0; i < sizeof(buf); i++) {
    if (buf[i] != 0xFF) return false;
  }
  }
  return true;
}

template<typename T>
bool initModule(T*& module, const char* name) {
  unsigned long startTime = millis();
  DBG.printf("%s::begin() started\n", name);

  if (!module || !module->begin()) {
    DBG.printf("%s::begin() failed after %lu ms\n", name, millis() - startTime);
    return false;
  }

  DBG.printf("%s::begin() completed in %lu ms\n", name, millis() - startTime);
  return true;
}

bool initializeSystemModules() {
  DBG.println("=== Starting System Module Initialization ===");

  DBG.println("Step 1: Initializing ConfigManager...");
  configManager.begin();
  bool needsConfig = configManager.loadConfiguration(g_force_factory_reset);
  DBG.println(needsConfig ? "ConfigManager: CONFIG MODE" : "ConfigManager: NORMAL MODE");
  delay(1);

  systemConfig = configManager.getSystemConfig();
  bmsConfig = configManager.getBMSConfig();
  powerConfig = configManager.getPowerConfig();

  if (!systemConfig || !bmsConfig || !powerConfig) {
    DBG.println("ERROR: Failed to get configuration pointers");
    return false;
  }

  DBG.println("Step 2: Initializing HardwareInterface...");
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

  if (needsConfig) {
    DBG.println("=== CONFIG MODE: Skipping BMS/Power/System modules ===");
    bms = nullptr;
    powerManagement = nullptr;
    systemManager = nullptr;

    DBG.println("Step 6: Initializing WebServer (CONFIG MODE)...");
    webServer = new WebServer(&configManager, nullptr, 80);

    DBG.println("Step 7: Initializing WiFiManager...");
    wifiManager = new WiFiManager(hardware);
    delay(1);

    hardware->setLED(POWER_LED_PIN, LED_MODE_BLINK_SLOW);
    hardware->setRGBLED(RGB_MODE_BREATHING, {0, 0, 255});
    DBG.println("=== CONFIG MODE Initialization Complete ===");
    return true;
  }

  DBG.println("Step 3: Initializing BMS...");
  bms = BMS::create(static_cast<BatteryChemistry_t>(bmsConfig->chemistry),
                    hardware->getI2CInterface(), *bmsConfig);

  if (!initModule(bms, "BMS")) {
    DBG.println("WARNING: BMS not found, running in limited mode");
    delete bms;
    bms = nullptr;
  }

  DBG.println("Step 3.5: Initializing SHTC3...");
  shtc3 = new (std::nothrow) SHTC3(hardware->getI2CInterface());
  if (!shtc3 || !shtc3->begin()) {
    DBG.println("WARNING: SHTC3 not found, skipping");
    delete shtc3;
    shtc3 = nullptr;
  }
  delay(1);

  DBG.println("Step 4: Initializing PowerManagement...");
  DBG.printf("PowerManagement: BMS pointer is %s\n", bms ? "valid" : "nullptr");
  powerManagement = new PowerManagement(*powerConfig, *hardware);
  if (!initModule(powerManagement, "PowerManagement")) {
    DBG.println("WARNING: PowerManagement not found, running without charging control");
    delete powerManagement;
    powerManagement = nullptr;
  }
  delay(1);

  DBG.println("Step 5: Initializing UPS HID Service...");
  upsHidService = new (std::nothrow) UPS_HID_Service();
  if (upsHidService) {
  upsHidService->setDeviceIdentifier(systemConfig->identifier);
  upsHidService->setCapacityMode(systemConfig->hid_report_mode);
  upsHidService->setBatteryConfig(bmsConfig->cell_count,
      getChemistryLimits((BatteryChemistry_t)bmsConfig->chemistry).nominal_cell_mV,
      bmsConfig->nominal_capacity_mAh);
  }

  XiaomiSensorBridge* xiaomiBridge = nullptr;
  if (g_is_new_board && systemConfig->xiaomi_sensor_enabled) {
      DBG.println("Step 5.5: Xiaomi Sensor Bridge (will start delayed)...");
      xiaomiBridge = new (std::nothrow) XiaomiSensorBridge();
      if (xiaomiBridge) xiaomiBridge->setConfig(systemConfig);
  } else {
      if (!g_is_new_board) {
          DBG.println("Xiaomi Sensor Bridge: skipped (old board)");
      } else {
          DBG.println("Xiaomi Sensor Bridge: disabled in config");
      }
  }
  delay(1);

  DBG.println("Step 5.6: Initializing MiBeacon bridge...");
  g_xiaomi_beacon = new (std::nothrow) XiaomiBeaconBridge();
  delay(1);

  DBG.println("Step 6: Initializing SystemManagement...");

  if (systemConfig->mqtt_broker[0] != 0 && systemConfig->mqtt_port > 0) {
    mqttService = new (std::nothrow) MQTTService();
  }

  systemManager = new SystemManagement(*hardware, bms, powerManagement, configManager, upsHidService, mqttService, xiaomiBridge, shtc3, g_xiaomi_beacon);
  if (!systemManager->initialize()) {
    DBG.println("ERROR: Failed to initialize SystemManagement");
    delete systemManager;
    systemManager = nullptr;
    delete shtc3;
    shtc3 = nullptr;
    return false;
  }
  DBG.println("SystemManagement initialized successfully");
  delay(1);

  delay(1);

  DBG.println("Step 7: Initializing WebServer...");
  webServer = new WebServer(&configManager, systemManager, 80);
  delay(1);

  DBG.println("Step 8: Initializing WiFiManager...");
  wifiManager = new WiFiManager(hardware);
  delay(1);

  DBG.println("=== All System Modules Initialized Successfully ===");
  return true;
}

static bool mountStorage() {
    esp_vfs_spiffs_conf_t fs{};
    fs.base_path="/spiffs";
    fs.partition_label="spiffs";
    fs.max_files=8;
    if (esp_vfs_spiffs_register(&fs)==ESP_OK) return true;
    if (!g_force_factory_reset && !spiffsPartitionNeverFormatted()) return false;
    fs.format_if_mount_failed=true;
    return esp_vfs_spiffs_register(&fs)==ESP_OK;
}

extern "C" void app_main() {
    strlcpy(FIRMWARE_ID_TAG,versionTag,sizeof(FIRMWARE_ID_TAG));
    g_force_factory_reset=checkFactoryReset();
    g_is_new_board=detectBoardRevision();
    esp_err_t nvs=nvs_flash_init();
    if (g_force_factory_reset && (nvs==ESP_ERR_NVS_NO_FREE_PAGES || nvs==ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs=nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    g_spiffs_available=mountStorage();
#if DEBUG_MODE
    if (!DBG.begin()) ESP_LOGW("ups","Debug logger unavailable");
#endif
    if (g_spiffs_available) {
        constexpr auto backup="/spiffs/raw/burst.bak";
        constexpr auto burst="/spiffs/raw/burst.bin";
        if (access(burst,F_OK)!=0) rename(backup,burst);
        else remove(backup);
    }
    if (!g_spiffs_available) ESP_LOGE("ups","SPIFFS unavailable, existing data preserved");
    if (g_force_factory_reset) XiaomiBeaconBridge::erasePersisted();
    I18n::loadLanguage();
    if (!initializeSystemModules()) {
        ESP_LOGE("ups","Startup failed");
        esp_restart();
    }
    wifiManager->begin(systemConfig);
    bool webOk=webServer->begin();
    initTimeSystem(28800,systemConfig->ntp_server);
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));
    esp_ota_img_states_t state;
    bool trial=esp_ota_get_state_partition(esp_ota_get_running_partition(),&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY;
    uint32_t started=millis();
    uint32_t lastWeb=started;
    for (;;) {
        esp_task_wdt_reset();
        wifiManager->loop();
        updateTimeSystem();
        if (systemManager) systemManager->update();
        else hardware->update();
        if (millis()-lastWeb >= (webOk ? 1000u : 10000u)) {
            lastWeb=millis();
            if (webOk) webServer->notifyClients(true);
            else webOk=webServer->begin();
        }
        if (trial && millis()-started>=15000) {
            // 15s 起周期重评，60s 宽限内任一时刻健康即确认；I2C 芯片应答慢、WiFi 瞬断
            // 都不应触发误滚回（原一次性判定，瞬时不健康即静默回退旧镜像）
            const auto health=systemManager ? systemManager->getGlobalState() : System_Global_State{};
            const bool healthy=webOk && wifiManager->isStarted() && (!systemManager || (health.bms.is_connected && health.power.bq24780s_connected));
            if (healthy || millis()-started>=60000) {
                if (healthy || !esp_ota_check_rollback_is_possible()) {
                    if (!healthy) ESP_LOGE("ups","Startup degraded 60s, no valid rollback image available");
                    ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
                } else {
                    ESP_LOGE("ups","Startup unhealthy 60s, rolling back");
                    ESP_ERROR_CHECK(esp_ota_mark_app_invalid_rollback_and_reboot());
                }
                trial=false;
            }
        }
        delay(systemManager ? 10 : 50);
    }
}

