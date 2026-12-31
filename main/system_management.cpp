#include "system_management.h"
#include "config_manager.h"
#include "data_structures.h"
#include "hardware_interface.h"
#include "i2c_interface.h"
#include "bms.h"
#include "power_management.h"
#include <dirent.h>
#include <sys/stat.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cstdarg>
#include "battery_chemistry.h"
#include "webhook_manager.h"
#include "pins_config.h"
#include "ups_hid_service.h"
#include "mqtt_service.h"
#include "XiaomiSensorBridge.h"
#include "XiaomiBeaconBridge.h"
#include "shtc3.h"
#include "utils.h"
#include "debug.h"
#include <esp_wifi.h>
#include <esp_system.h>
#include "WiFiManager.h"
#include <esp_heap_caps.h>
#include <new>
#include <esp_timer.h>

extern std::atomic<WebhookManager*> publishedWebhook;
extern bool g_spiffs_available;
#include <math.h>
#include "time_utils.h"

extern SystemManagement* systemManager;
extern Configuration* systemConfig;
extern bool g_is_new_board;

SemaphoreHandle_t g_spiffs_mutex = nullptr;

SystemManagement::SystemManagement(
    HardwareInterface& hw,
    BMS* battery,
    PowerManagement* pm,
    ConfigManager& cm,
    UPS_HID_Service* upsHid,
    MQTTService* mqtt,
    XiaomiSensorBridge* xiaomi,
    SHTC3* shtc,
    XiaomiBeaconBridge* miotBeacon
) : hardware(&hw)
    , bms(battery)
    , powerManagement(pm)
    , configManager(&cm)
    , upsHidService(upsHid)
    , mqttService(mqtt)
    , xiaomiBridge(xiaomi)
    , miotBeacon(miotBeacon)
    , shtc3(shtc)
    , currentState(SYS_STATE_INIT)
    , previousState(SYS_STATE_INIT)
    , systemInitialized(false)
    , isShutdownRequested(false)
    , lastStatusUpdateTime(0)
    , lastIndicatorUpdateTime(0)
    , lastStateChangeTime(0)
    , lastSlowDataUpdate(0)
    , lastPowerModeChangeTime(0)
    , lastRegisterCheckTime(0)
    , regMismatchCountBQ24780s(0)
    , regMismatchCountBQ76920(0)
    , bq24780sRegWarning(false)
    , bq76920RegWarning(false)
    , emergency_discharge_disabled_(false)
    , discharge_buzzer_active_(false)
    , delayedStartTime_(0)
    , delayedStartDelay_(5000)
    , delayedStartExecuted_(false)
    , sc_analysis_task_handle_(nullptr)
    , last_sc_analysis_time_(0) {

    memset(&globalState, 0, sizeof(System_Global_State));

   if (!bms) {
        DBG.println("SystemManagement: BMS is nullptr - will run in WARNING mode");
        globalState.overall_status = 1;
    }
   if (!powerManagement) {
        DBG.println("SystemManagement: PowerManagement is nullptr - will run in WARNING mode");
        globalState.overall_status = 1;
    }
}

SystemManagement::~SystemManagement() {

}

bool SystemManagement::initialize() {
    DBG.println("=== System Management FSM Initializing ===");

    lastStateChangeTime = millis();


    Utils::parseFirmwareVersion(FIRMWARE_ID_TAG,
                                globalState.system.firmware_version, sizeof(globalState.system.firmware_version),
                                globalState.system.hardware_version, sizeof(globalState.system.hardware_version));

    EventBus::getInstance().subscribe(EVT_CONFIG_SYSTEM_CHANGED, onConfigChanged);
    EventBus::getInstance().subscribe(EVT_CONFIG_UPS_CHANGED, onConfigChanged);
    EventBus::getInstance().subscribe(EVT_CONFIG_BMS_CHANGED, onConfigChanged);
    EventBus::getInstance().subscribe(EVT_CONFIG_POWER_CHANGED, onConfigChanged);

    EventBus::getInstance().subscribe(EVT_BTN_LONG_PRESS, onBtnLongPress);

    EventBus::getInstance().subscribe(EVT_BMS_FAULT_DETECTED, onBmsFaultDetected);

    EventBus::getInstance().subscribe(EVT_BMS_SHIPMODE_REQUEST, onBmsShipModeRequest);

    EventBus::getInstance().subscribe(EVT_BMS_RESET_BATTERY_DATA, onBmsResetBatteryData);

    EventBus::getInstance().subscribe(EVT_PM_CHARGE_STARTED, onChargeStarted);
    EventBus::getInstance().subscribe(EVT_PM_CHARGE_COMPLETE, onChargeComplete);

    EventBus::getInstance().subscribe(EVT_BMS_BALANCING_STARTED, onBalancingStarted);
    EventBus::getInstance().subscribe(EVT_BMS_BALANCING_STOPPED, onBalancingStopped);

    configManager->snapshotConfigurations(activeSystem,activeBms,activePower);
    hidEnabled=activeSystem.hid_enabled;
    hardware->syncInitialState();

    syncChargeVoltageHardMax();

    transitionToState(SYS_STATE_INIT);

    systemInitialized = true;
    hardware->setBuzzer(BUZZER_MODE_BEEP_ONCE);

    if (!g_spiffs_mutex) {
        g_spiffs_mutex = xSemaphoreCreateMutex();
    }

    if (g_spiffs_available && bms && g_spiffs_mutex) xTaskCreatePinnedToCore(
        scAnalysisTask,
        "sc_analysis",
        8192,
        this,
        1,
        &sc_analysis_task_handle_,
        0
    );

    DBG.println("=== System Management FSM Ready ===");
    return true;
}

void SystemManagement::update() {
    std::lock_guard guard(controlLock);
    if (!systemInitialized) {
        return;
    }

    applyConfig();
    if (clearRequest.exchange(false)) {
        memset(globalState.tips,0,sizeof(globalState.tips));
        globalState.tip_index=globalState.tip_count=0;
    }
    if (resetRequest.exchange(false)) handleBmsResetBatteryData();
    if (shipRequest.exchange(false)) handleBmsShipModeRequest();
    if (hardware) {
        hardware->update();
    }

    checkAndExecuteDelayedStart();

    collectData();

    auto desired=protection::severity(globalState,bq24780sRegWarning || bq76920RegWarning);
    auto next=recovery.update(static_cast<protection::Severity>(currentState),desired,millis());
    transitionToState(static_cast<SystemState>(next));
    checkEmergencyShutdown();
    updateDischargeIndicator();
    switch (currentState) {
        case SYS_STATE_NORMAL: applyIndicatorNormal(); break;
        case SYS_STATE_WARNING: applyIndicatorWarning(); break;
        case SYS_STATE_CRITICAL: applyIndicatorCritical(); break;
        default: break;
    }
    executeStateActions();
    std::lock_guard publish(snapshotLock);
    snapshot=globalState;
}

void SystemManagement::collectData() {
    unsigned long current_time = millis();
    globalState.system.uptime = (uint32_t)(esp_timer_get_time() / 1000000);
    globalState.system.led_brightness=activeSystem.led_brightness;
    globalState.system.buzzer_volume=activeSystem.buzzer_volume;
    globalState.system.buzzer_enabled=activeSystem.buzzer_enabled;
    globalState.system.last_update_time=current_time;



    if (bms != nullptr) {

        bms->update(globalState);

        globalState.self_consumption_mA = bms->getSelfConsumption_mA();
        globalState.sc_segment_count = bms->getSCSegmentCount();
        globalState.sc_total_segments = bms->getSCTotalSegments();
        globalState.sc_last_update = bms->getSCLastUpdate();
        globalState.sc_last_check = bms->getSCLastCheck();

        const float* ir = bms->getInternalResistance();
        for (uint8_t i = 0; i < 5; i++) {
            globalState.bms.cell_internal_resistance[i] = ir[i];
        }
        globalState.bms.ir_sample_count = bms->getIRSampleCount();
    } else {

        globalState.bms.is_connected = false;
        globalState.bms.soc = 0;
        globalState.bms.voltage = 0;
        globalState.bms.current = 0;
    }

    if (powerManagement != nullptr) {

        powerManagement->setChargePathReady(bms && bms->chargePathReady());
        powerManagement->update(globalState);
    } else {

        globalState.power.ac_present = false;
    }

    globalState.over_current_protection = globalState.power.fault_type==POWER_FAULT_OVER_CURRENT || globalState.bms.fault_type==BMS_FAULT_OVER_CURRENT;
    globalState.short_circuit_protection = globalState.power.fault_type==POWER_FAULT_SHORT_CIRCUIT || globalState.bms.fault_type==BMS_FAULT_SHORT_CIRCUIT;
    globalState.timestamp=getTimestamp();
    globalState.system.current_time=globalState.timestamp;
    if (shtc3) {
        shtc3->update();
        globalState.system.board_temperature_sht = shtc3->getTemperature();
        globalState.system.board_humidity = shtc3->getHumidity();
    }

    if (current_time - lastSlowDataUpdate >= 2000) {
        wifi_ap_record_t ap{};
        auto &net = globalState.system;
        net.wifi_connected = wifiManager && wifiManager->isConnected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
        net.wifi_rssi = net.wifi_connected ? ap.rssi : 0;
        net.wifi_status = net.wifi_connected ? 3 : 6;
        strlcpy(net.wifi_ssid, net.wifi_connected ? (const char*)ap.ssid : "", sizeof(net.wifi_ssid));
        lastSlowDataUpdate = current_time;
    }

    updatePowerMode();

    if (current_time - lastRegisterCheckTime >= 60000) {
        lastRegisterCheckTime = current_time;
        checkBQ24780sRegisters();
        checkBQ76920Registers();
    }
}

void SystemManagement::executeStateActions() {

    if (upsHidService && hidEnabled) {
        upsHidService->update(globalState);
    }

    if (mqttService) mqttService->loop(globalState);

    if (xiaomiBridge != nullptr) {
        xiaomiBridge->update(globalState);
    }

    if (miotBeacon != nullptr) {
        miotBeacon->update(globalState);
    }

    if (auto *webhookManager = publishedWebhook.load()) {
        webhookManager->setFsmState((uint8_t)currentState);
        webhookManager->evaluateTriggers(globalState);
    }
}

void SystemManagement::onStateEnter(SystemState newState) {
    DBG.printf("FSM: Entering state: %s\n",
                   newState == SYS_STATE_INIT ? "INIT" :
                   newState == SYS_STATE_NORMAL ? "NORMAL" :
                   newState == SYS_STATE_WARNING ? "WARNING" : "CRITICAL");

    if (newState == SYS_STATE_CRITICAL) {
        if (!globalState.bms.is_connected) {
            addTip(STR_TIP_BMS_OFFLINE);
        } else if (!globalState.power.bq24780s_connected) {
            addTip(STR_TIP_BQ24780S_OFFLINE);
        } else if (globalState.bms.fault_type != BMS_FAULT_NONE) {
            addTip(STR_TIP_BMS_FAULT, static_cast<int>(globalState.bms.fault_type));
        } else {
            addTip(STR_TIP_SYSTEM_CRITICAL);
        }
    } else if (newState == SYS_STATE_WARNING) {
        if (globalState.power.fault_type != POWER_FAULT_NONE) {
            addTip(STR_TIP_POWER_FAULT, static_cast<int>(globalState.power.fault_type));
        } else if (globalState.over_current_protection) {
            addTip(STR_TIP_OVER_CURRENT);
        } else if (globalState.over_temp_protection) {
            addTip(STR_TIP_OVER_TEMP);
        } else if (bq24780sRegWarning) {
            addTip(STR_TIP_BQ24780S_REG_MISMATCH);
        } else if (bq76920RegWarning) {
            addTip(STR_TIP_BQ76920_REG_MISMATCH);
        } else {
            addTip(STR_TIP_SYSTEM_WARNING);
        }
    }

    switch (newState) {
        case SYS_STATE_NORMAL:
            hardware->setBuzzer(BUZZER_MODE_OFF);
            break;
        case SYS_STATE_WARNING:
            hardware->setBuzzer(BUZZER_MODE_WARNING_BEEP);
            break;
        case SYS_STATE_CRITICAL:
            hardware->setBuzzer(BUZZER_MODE_ALARM);
            break;
        default:
            break;
    }
}

void SystemManagement::onStateExit(SystemState oldState) {
    discharge_buzzer_active_=false;
    hardware->setBuzzer(BUZZER_MODE_OFF);
}

void SystemManagement::onBtnLongPress(EventType type, void* param) {
    if (systemManager && systemManager->systemInitialized) {

        if (systemManager->configManager != nullptr) {
            systemManager->hardware->setBuzzer(BUZZER_MODE_BEEP_ONCE);
            systemManager->configManager->resetWiFiConfig();
        }
    }
}

void SystemManagement::transitionToState(SystemState newState) {
    if (currentState != newState) {
        SystemState oldState = currentState;
        onStateExit(oldState);
        currentState = newState;
        lastStateChangeTime = millis();
        syncOverallStatus();
        onStateEnter(currentState);
    }
}

bool SystemManagement::isSystemReady() const {
   return systemInitialized;
}

SystemManagement::SystemState SystemManagement::getState() const {
    return currentState;
}

const char* SystemManagement::getStateString() const {
    switch (currentState) {
        case SYS_STATE_INIT: return "INIT";
        case SYS_STATE_NORMAL: return "NORMAL";
        case SYS_STATE_WARNING: return "WARNING";
        case SYS_STATE_CRITICAL: return "CRITICAL";
        default: return "UNKNOWN";
    }
}

void SystemManagement::applyIndicatorNormal() {
    hardware->setRGBLED(RGB_MODE_BREATHING, {0, 255, 0});
    hardware->setLED(POWER_LED_PIN,LED_MODE_ON);

}

void SystemManagement::applyIndicatorWarning() {
    hardware->setRGBLED(RGB_MODE_BREATHING, {255, 165, 0});
    hardware->setLED(POWER_LED_PIN,LED_MODE_BLINK_SLOW);

}

void SystemManagement::applyIndicatorCritical() {
    hardware->setRGBLED(RGB_MODE_BREATHING, {255, 0, 0});
    hardware->setLED(POWER_LED_PIN,LED_MODE_BLINK_FAST);

}

void SystemManagement::checkEmergencyShutdown() {
    if (bms == nullptr || powerManagement == nullptr || !globalState.bms.is_connected) {
        return;
    }

    const bool ready=bms->socReady() && powerManagement->acSampleReady();
    auto action=protection::discharge(globalState,activePower.discharge_soc_stop,emergency_discharge_disabled_,globalState.emergency_shutdown,ready,static_cast<protection::Severity>(currentState));
    if (action==protection::Discharge::Disable) emergency_discharge_disabled_=true;
    if (action==protection::Discharge::Enable) emergency_discharge_disabled_=false;
    const bool uvOnly=globalState.bms.fault_type==BMS_FAULT_UNDER_VOLTAGE && globalState.power.ac_present &&
        globalState.power.bq24780s_connected && globalState.power.fault_type==POWER_FAULT_NONE &&
        !globalState.over_temp_protection && !bq24780sRegWarning && !bq76920RegWarning &&
        globalState.bms.temperature>=activePower.charge_temp_low_limit && globalState.bms.temperature<=activePower.charge_temp_high_limit;
    bms->reconcileFets(powerManagement->acSampleReady() && currentState==SYS_STATE_NORMAL,emergency_discharge_disabled_,uvOnly);
}

void SystemManagement::updateDischargeIndicator() {

    bool is_discharging = globalState.bms.current < DISCHARGE_CURRENT_THRESHOLD;

    if (is_discharging) {
        hardware->setLED(DISCHARGING_LED_PIN, LED_MODE_ON);
    } else {
        hardware->setLED(DISCHARGING_LED_PIN, LED_MODE_OFF);
    }

    if (currentState == SYS_STATE_NORMAL && !globalState.power.ac_present) {
        if (is_discharging && !discharge_buzzer_active_) {
            hardware->setBuzzer(BUZZER_MODE_SLOW_BEEP);
            discharge_buzzer_active_ = true;
        } else if (!is_discharging && discharge_buzzer_active_) {
            hardware->setBuzzer(BUZZER_MODE_OFF);
            discharge_buzzer_active_ = false;
        }
    } else if (discharge_buzzer_active_) {

        hardware->setBuzzer(BUZZER_MODE_OFF);
        discharge_buzzer_active_ = false;
    }
}

void SystemManagement::onConfigChanged(EventType type, void *param) {
    if (!systemManager || !param) return;
    systemManager->pendingConfig.fetch_or(1u << (type-EVT_CONFIG_SYSTEM_CHANGED));
}

void SystemManagement::applyConfig() {
    const auto changes=pendingConfig.exchange(0);
    if (!changes) return;
    Configuration sys{};
    BMS_Config_t cells{};
    Power_Config_t power{};
    configManager->snapshotConfigurations(sys,cells,power);
    activeSystem=sys;
    auto changed=[changes](EventType type) {return changes & (1u << (type-EVT_CONFIG_SYSTEM_CHANGED));};
    if (changed(EVT_CONFIG_SYSTEM_CHANGED)) {
        hardware->setBuzzerEnabled(sys.buzzer_enabled);
        hardware->setBuzzerVolume(sys.buzzer_volume);
        hardware->setLEDBrightness(sys.led_brightness);
        // NTP 服务器热更新：仅服务器实际变更才 deinit+重 init（initTimeSystem 自带重入），
        // 蜂鸣器/亮度等无关项的保存不再白白重置对时
        static char lastNtp[sizeof(sys.ntp_server)];
        if (strcmp(lastNtp, sys.ntp_server) != 0) {
            strlcpy(lastNtp, sys.ntp_server, sizeof(lastNtp));
            initTimeSystem(28800, sys.ntp_server);
        }
    }
    if (changed(EVT_CONFIG_UPS_CHANGED)) {
        hidEnabled=sys.hid_enabled;
        if (upsHidService) {
            upsHidService->setCapacityMode(sys.hid_report_mode);
            upsHidService->setDeviceIdentifier(sys.identifier);
            if (!hidEnabled) upsHidService->end();
            else if (delayedStartExecuted_) upsHidService->begin();
        }
    }
    if (cells.chemistry!=activeBms.chemistry || cells.cell_count!=activeBms.cell_count) {
        if (powerManagement) powerManagement->inhibitForRestart();
        return;
    }
    if (changed(EVT_CONFIG_BMS_CHANGED) && bms && bms->applyNewConfig(cells)) {
        activeBms=cells;
        if (upsHidService) upsHidService->setBatteryConfig(cells.cell_count,getChemistryLimits(static_cast<BatteryChemistry_t>(cells.chemistry)).nominal_cell_mV,cells.nominal_capacity_mAh);
    }
    if (changed(EVT_CONFIG_POWER_CHANGED) && powerManagement && powerManagement->applyNewConfig(power)) activePower=power;
    syncChargeVoltageHardMax();
}

void SystemManagement::syncChargeVoltageHardMax() {
    if (!powerManagement || !configManager) return;

    const BMS_Config_t* bmsCfg = &activeBms;

    uint8_t cells = bmsCfg->cell_count;
    if (cells < 1) cells = 1;
    if (cells > 5) cells = 5;

    uint16_t cell_max = getChemistryLimits(
        static_cast<BatteryChemistry_t>(bmsCfg->chemistry)).recommended_charge_cell_mV;
    uint16_t hard_max = (uint16_t)((uint32_t)cells * cell_max);

    powerManagement->setChargeVoltageHardMax(hard_max);
    DBG.printf("[SysMgr] Charge voltage hard max = %u mV (chem=%u cells=%u)\n",
                 hard_max, bmsCfg->chemistry, cells);
}

void SystemManagement::checkAndExecuteDelayedStart() {
    if (delayedStartExecuted_) {
        return;
    }

    if (delayedStartTime_ == 0) {
        delayedStartTime_ = millis();
        return;
    }

    unsigned long elapsed = millis() - delayedStartTime_;
    if (elapsed >= delayedStartDelay_) {
        onDelayedStart();
        delayedStartExecuted_ = true;
    }
}

void SystemManagement::syncOverallStatus() {
    uint8_t new_status;

    switch (currentState) {
        case SYS_STATE_NORMAL:
            new_status = OVERALL_STATUS_NORMAL;
            break;
        case SYS_STATE_WARNING:
            new_status = OVERALL_STATUS_WARNING;
            break;
        case SYS_STATE_CRITICAL:
            new_status = OVERALL_STATUS_FAULT;
            break;
        default:
            new_status = OVERALL_STATUS_NORMAL;
            break;
    }

    if (globalState.overall_status != new_status) {
        globalState.overall_status = new_status;
    }
}

void SystemManagement::updatePowerMode() {
    uint8_t new_mode;

    if (globalState.power.ac_present) {

        if (globalState.power.charger_enabled &&
            globalState.bms.current > CHARGING_CURRENT_THRESHOLD) {
            new_mode = POWER_MODE_CHARGING;
        } else if (globalState.power.hybrid_mode) {
            new_mode = POWER_MODE_HYBRID;
        } else {
            new_mode = POWER_MODE_AC;
        }
    } else {

        new_mode = POWER_MODE_BATTERY;
    }

    if (globalState.power_mode != new_mode) {
        unsigned long current_time = millis();
        if (new_mode==POWER_MODE_BATTERY || current_time - lastPowerModeChangeTime >= POWER_MODE_DEBOUNCE_TIME) {
            globalState.power_mode = new_mode;
            lastPowerModeChangeTime = current_time;
        }
    }
}

void SystemManagement::onBmsFaultDetected(EventType type, void* param) {
    if (systemManager && systemManager->systemInitialized) {
        BMS_Fault_t fault_type;

        if (param != nullptr) {
            fault_type = static_cast<BMS_Fault_t>(*static_cast<int*>(param));
        } else {

            fault_type = systemManager->globalState.bms.fault_type;
        }
        systemManager->handleBmsFault(fault_type);
    }
}

void SystemManagement::handleBmsFault(BMS_Fault_t fault_type) {
    switch (fault_type) {
        case BMS_FAULT_OVER_TEMP:
            DBG.println("[SysMgr] OVER TEMP protection: Disabling both charge and discharge");
            addTip(STR_TIP_BMS_OVER_TEMP);
            if (bms) bms->disableBothFETs();
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_OVER_VOLTAGE:
            DBG.println("[SysMgr] OVER VOLTAGE protection: Disabling charge");
            addTip(STR_TIP_BMS_OVER_VOLTAGE);
            if (bms) bms->disableCharge();
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_UNDER_VOLTAGE:
            DBG.println("[SysMgr] UNDER VOLTAGE protection: Disabling discharge");
            addTip(STR_TIP_BMS_UNDER_VOLTAGE);
            if (bms) bms->disableDischarge();
            break;

        case BMS_FAULT_OVER_CURRENT:
            DBG.println("[SysMgr] OVER CURRENT protection: Disabling both charge and discharge");
            addTip(STR_TIP_BMS_OVER_CURRENT);
            if (bms) bms->disableBothFETs();
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_SHORT_CIRCUIT:
            DBG.println("[SysMgr] SHORT CIRCUIT protection: Emergency shutdown!");
            addTip(STR_TIP_BMS_SHORT_CIRCUIT);
            if (bms) bms->emergencyShutdown();
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_CHIP_ERROR:
            DBG.println("[SysMgr] CHIP ERROR protection: Disabling both charge and discharge");
            if (bms) bms->disableBothFETs();
            addTip(STR_TIP_BMS_CHIP_ERROR);
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_PASSIVE_SHUTDOWN:
            DBG.println("[SysMgr] PASSIVE SHUTDOWN protection: Disabling both charge and discharge");
            addTip(STR_TIP_BMS_PASSIVE_SHUTDOWN);
            if (bms) bms->disableBothFETs();
            if (powerManagement) powerManagement->stopCharging();
            break;

        case BMS_FAULT_NONE:
            DBG.println("[SysMgr] BMS fault cleared");
            break;

        default:
            DBG.printf("[SysMgr] Unknown BMS fault type: %d, taking safe action\n",
                           static_cast<int>(fault_type));
            addTip(STR_TIP_BMS_UNKNOWN_FAULT, static_cast<int>(fault_type));
            if (bms) bms->disableBothFETs();
            if (powerManagement) powerManagement->stopCharging();
            break;
    }
}

void SystemManagement::onDelayedStart() {
    if (upsHidService && hidEnabled) {

        upsHidService->begin();
    }

    if (xiaomiBridge != nullptr) {
        xiaomiBridge->begin();
    }

    if (miotBeacon != nullptr) {
        miotBeacon->begin();
    }

    if (mqttService != nullptr) {
        auto *systemConfig=&activeSystem;

        if (strlen(systemConfig->mqtt_broker) > 0 && systemConfig->mqtt_port > 0) {
            DBG.println("[SysMgr] Starting MQTT service...");
            mqttService->setBrokerAddress(systemConfig->mqtt_broker);
            mqttService->setBrokerPort(systemConfig->mqtt_port);
            if (strlen(systemConfig->mqtt_username) > 0) {
                mqttService->setBrokerCredentials(
                    systemConfig->mqtt_username,
                    systemConfig->mqtt_password);
            }
            mqttService->setDeviceIdentifier(systemConfig->identifier);
            bool begin_ok = mqttService->begin(systemConfig, &globalState);
            bool connect_ok = begin_ok && mqttService->connect();
            if (!connect_ok) {
                DBG.println("[SysMgr] WARNING: MQTT connect failed, will retry in loop()");
            }
        } else {
            DBG.println("[SysMgr] MQTT not configured, skipping");
        }
    } else {
        DBG.println("[SysMgr] MQTT service not created (config not enabled)");
    }

    if (!publishedWebhook.load() && g_spiffs_available) {
        auto *webhookManager = new (std::nothrow) WebhookManager(*configManager);
        if (!webhookManager || !webhookManager->begin()) {
            DBG.println("[SysMgr] WARNING: Webhook start failed");
            delete webhookManager;
        } else publishedWebhook.store(webhookManager);
    }
}

void SystemManagement::checkBQ24780sRegisters() {
    if (!powerManagement || !configManager) return;
    if (!globalState.power.bq24780s_connected) {
        regMismatchCountBQ24780s = 0;
        bq24780sRegWarning = false;
        return;
    }

    Power_Config_t* config = &activePower;
    uint16_t* regs = globalState.power.bq24780s_registers;

    if (regs[9] == 0x0000 || regs[10] == 0x0000) {
        regMismatchCountBQ24780s = 0;
        bq24780sRegWarning = false;
        return;
    }

    bool mismatch = false;

    int reg_discharge = Utils::parseBQ24780sDischargeCurrent(regs[9]);
    if (reg_discharge > 0 && abs(reg_discharge - (int)config->max_discharge_current) > config->max_discharge_current * 0.05f) {
        mismatch = true;
        if (bq24780sRegWarning || regMismatchCountBQ24780s >= 2)
            addTip(STR_TIP_REG_MISMATCH_mA, reg_discharge, config->max_discharge_current);
    }

    int reg_input = Utils::parseBQ24780sInputCurrent(regs[10]);
    if (reg_input > 0 && abs(reg_input - (int)config->over_current_threshold) > config->over_current_threshold * 0.05f) {
        mismatch = true;
        if (bq24780sRegWarning || regMismatchCountBQ24780s >= 2)
            addTip(STR_TIP_REG_MISMATCH_mA, reg_input, config->over_current_threshold);
    }

    if (mismatch) {
        if (++regMismatchCountBQ24780s >= 3) bq24780sRegWarning = true;
    } else {
        regMismatchCountBQ24780s = 0;
        bq24780sRegWarning = false;
    }
}

void SystemManagement::checkBQ76920Registers() {
    if (!bms || !configManager) return;
    if (!globalState.bms.is_connected) {
        regMismatchCountBQ76920 = 0;
        bq76920RegWarning = false;
        return;
    }

    BMS_Config_t* config = &activeBms;
    uint8_t* regs = globalState.bms.bq76920_registers;

    if (regs[4] == 0x00 || regs[5] == 0x00 || regs[7] == 0x00 ||
        regs[8] == 0x00 || regs[10] == 0x00) {
        regMismatchCountBQ76920 = 0;
        bq76920RegWarning = false;
        return;
    }

    bool mismatch = false;

    int reg_scd = Utils::parseBQ76920Protect1(regs[4]);
    if (reg_scd > 0 && config->short_circuit_threshold > 0 && abs(reg_scd - (int)config->short_circuit_threshold) > config->short_circuit_threshold * 0.15f) {
        mismatch = true;
        if (bq76920RegWarning || regMismatchCountBQ76920 >= 2)
            addTip(STR_TIP_REG_MISMATCH_mA, reg_scd, config->short_circuit_threshold);
    }

    int reg_ocd = Utils::parseBQ76920Protect2(regs[5], regs[4]);
    if (reg_ocd > 0 && config->max_discharge_current > 0 && abs(reg_ocd - (int)config->max_discharge_current) > config->max_discharge_current * 0.15f) {
        mismatch = true;
        if (bq76920RegWarning || regMismatchCountBQ76920 >= 2)
            addTip(STR_TIP_REG_MISMATCH_mA, reg_ocd, config->max_discharge_current);
    }

    float reg_ov = Utils::parseBQ76920OvTrip(regs[7], regs[10], regs[11]);
    if (reg_ov > 0 && config->cell_ov_threshold > 0 && fabs(reg_ov - config->cell_ov_threshold) > config->cell_ov_threshold * 0.02f) {
        mismatch = true;
        if (bq76920RegWarning || regMismatchCountBQ76920 >= 2)
            addTip(STR_TIP_REG_MISMATCH_mV, (int)reg_ov, config->cell_ov_threshold);
    }

    float reg_uv = Utils::parseBQ76920UvTrip(regs[8], regs[10], regs[11]);
    if (reg_uv > 0 && config->cell_uv_threshold > 0 && fabs(reg_uv - config->cell_uv_threshold) > config->cell_uv_threshold * 0.02f) {
        mismatch = true;
        if (bq76920RegWarning || regMismatchCountBQ76920 >= 2)
            addTip(STR_TIP_REG_MISMATCH_mV, (int)reg_uv, config->cell_uv_threshold);
    }

    if (mismatch) {
        if (++regMismatchCountBQ76920 >= 3) bq76920RegWarning = true;
    } else {
        regMismatchCountBQ76920 = 0;
        bq76920RegWarning = false;
    }
}

void SystemManagement::onBmsShipModeRequest(EventType type, void* param) {
    if (systemManager && systemManager->systemInitialized) {
        DBG.println("[SysMgr] BMS Ship Mode Request event received");
        systemManager->shipRequest=true;
    }
}

void SystemManagement::handleBmsShipModeRequest() {
    if (!bms) {
        DBG.println("[SysMgr] ERROR: Cannot enter ship mode - BMS is null");
        return;
    }

    DBG.println("[SysMgr] Executing BMS enterShipMode command...");

    bool result = bms->enterShipMode();

    if (result) {
        DBG.println("[SysMgr] BMS entered ship mode successfully");

        globalState.bms.is_connected = false;
        DBG.println("[SysMgr] BMS marked as offline");
    } else {
        DBG.println("[SysMgr] ERROR: Failed to enter BMS ship mode");
    }
}

void SystemManagement::onBmsResetBatteryData(EventType type, void* param) {
    if (systemManager && systemManager->systemInitialized) {
        DBG.println("[SysMgr] BMS Reset Battery Data event received");
        systemManager->resetRequest=true;
    }
}

void SystemManagement::handleBmsResetBatteryData() {
    if (!bms) {
        DBG.println("[SysMgr] ERROR: Cannot reset battery data - BMS is null");
        return;
    }

    DBG.println("[SysMgr] Executing BMS resetBatteryData...");

    bool result = bms->resetBatteryData();

    if (result) {

        globalState.bms.soh = 100.0f;
        globalState.bms.cycle_count = 0;
        globalState.bms.balancing_events_total = 0;
        for (int i = 0; i < 5; i++) {
            globalState.bms.cell_balancing_count[i] = 0;
        }
        addTip(STR_TIP_BATTERY_RESET);
        DBG.println("[SysMgr] BMS battery data reset successfully");
    } else {
        DBG.println("[SysMgr] ERROR: Failed to reset BMS battery data");
    }
}

void SystemManagement::onChargeStarted(EventType type, void* param) {
    if (!systemManager || !systemManager->systemInitialized) return;
    uint32_t info = param ? *static_cast<uint32_t*>(param) : 0;
    uint16_t current = info & 0xFFFF;
    uint16_t voltage = (info >> 16) & 0xFFFF;
    systemManager->addTip(STR_TIP_CHARGING,
                          systemManager->globalState.bms.soc, current, voltage);
}

void SystemManagement::onChargeComplete(EventType type, void* param) {
    if (!systemManager || !systemManager->systemInitialized) return;
    auto& st = systemManager->globalState;
    systemManager->addTip(STR_TIP_CHARGE_STOPPED, st.bms.soc);
}

void SystemManagement::onBalancingStarted(EventType type, void* param) {
    if (!systemManager || !systemManager->systemInitialized) return;
    uint8_t mask = param ? *static_cast<uint8_t*>(param) : 0;
    char cells[32] = {0};
    int pos = 0;
    for (int i = 0; i < 5; i++) {
        if (mask & (1 << i)) {
            if (pos > 0) cells[pos++] = ',';
            pos += snprintf(cells + pos, sizeof(cells) - pos, "%d", i + 1);
        }
    }
    systemManager->addTip(STR_TIP_BALANCE_START, systemManager->globalState.bms.soc, cells);
}

void SystemManagement::onBalancingStopped(EventType type, void* param) {
    if (!systemManager || !systemManager->systemInitialized) return;
    systemManager->addTip(STR_TIP_BALANCE_STOP, systemManager->globalState.bms.soc);
}

const uint8_t* SystemManagement::getADCCalibration() {
    return hardware ? hardware->getADCCalibration() : nullptr;
}

void SystemManagement::setADCCalibration(uint8_t pin, uint8_t coefficient) {
    if (hardware) {
        hardware->setADCCalibration(pin, coefficient);
    }
}

void SystemManagement::saveAllData() {
    std::lock_guard guard(controlLock);
    DBG.println("[SysMgr] Saving all module data...");
    if (bms) {
        bms->saveToStorage();
    }
    if (configManager) {
        configManager->saveConfiguration();
    }
    DBG.println("[SysMgr] All module data saved");
}

void SystemManagement::addTip(StrId fmtId, ...) {
    std::lock_guard guard(controlLock);
    if (fmtId >= STR_COUNT) return;

    char buf[SYSTEM_TIP_MAX_LEN];
    time_t now = time(nullptr);
    struct tm local{};
    auto *t = localtime_r(&now,&local);
    if (!t) return;

    const char* timeFmt = I18n::get(STR_TIP_TIME_FMT);
    int off = snprintf(buf, sizeof(buf), timeFmt,
                       t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min);

    if (off<0 || size_t(off)>=sizeof(buf)) return;
    const char* fmt = I18n::get(fmtId);
    va_list args;
    va_start(args, fmtId);
    vsnprintf(buf + off, sizeof(buf) - off, fmt, args);
    va_end(args);

    uint8_t idx = globalState.tip_index;
    globalState.tips[idx].timestamp = (uint32_t)now;
    strlcpy(globalState.tips[idx].message, buf, SYSTEM_TIP_MAX_LEN);

    globalState.tip_index = (idx + 1) % SYSTEM_TIPS_MAX;
    if (globalState.tip_count < SYSTEM_TIPS_MAX) {
        globalState.tip_count++;
    }
}

void SystemManagement::addTipRaw(const char* fmt, ...) {
    std::lock_guard guard(controlLock);
    if (fmt == nullptr || fmt[0] == '\0') return;

    char buf[SYSTEM_TIP_MAX_LEN];
    time_t now = time(nullptr);
    struct tm local{};
    auto *t = localtime_r(&now,&local);
    if (!t) return;
    int off = snprintf(buf, sizeof(buf), "[%d/%d %02d:%02d]",
                       t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min);

    if (off<0 || size_t(off)>=sizeof(buf)) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf + off, sizeof(buf) - off, fmt, args);
    va_end(args);

    uint8_t idx = globalState.tip_index;
    globalState.tips[idx].timestamp = (uint32_t)now;
    strlcpy(globalState.tips[idx].message, buf, SYSTEM_TIP_MAX_LEN);

    globalState.tip_index = (idx + 1) % SYSTEM_TIPS_MAX;
    if (globalState.tip_count < SYSTEM_TIPS_MAX) {
        globalState.tip_count++;
    }
}

void SystemManagement::clearTips() {
    clearRequest=true;
}

static constexpr uint16_t MIN_BLOCK_MINS = 480;
static constexpr uint32_t MIN_TOTAL_DURATION = 28800;

void SystemManagement::scAnalysisTask(void* param) {
    SystemManagement* self = static_cast<SystemManagement*>(param);

    vTaskDelay(pdMS_TO_TICKS(300000));

    while (true) {
        uint32_t now = getTimestamp();
        uint32_t cutoff_ts = (now > 1000000000) ? now - (7 * 86400) : 0;

        RawScanResult scan_result = {};
        if (self->scanRawSamples(cutoff_ts, scan_result)) {
            self->runSelfConsumptionAnalysis(scan_result);
        }

        self->analyzeBurstIR();

        UBaseType_t stack_hwm = uxTaskGetStackHighWaterMark(nullptr);
        DBG.printf("SC: done, stack min free=%u bytes\n",
                     (unsigned)stack_hwm * sizeof(StackType_t));

        for (int i = 0; i < 24; i++) {
            vTaskDelay(pdMS_TO_TICKS(3600000));
        }
    }
}

void SystemManagement::runSelfConsumptionAnalysis(const RawScanResult& scan_result) {
    std::lock_guard guard(controlLock);
    if (!bms) return;

    DBG.printf("SC: free heap=%u bytes\n", (unsigned)esp_get_free_heap_size());

    uint32_t now = getTimestamp();
    if (now < 1000000000) return;

    SCAnalysisResult result = {};
    if (!findQuiescentSegments(now, scan_result, result)) {

        bms->updateSCLastCheck(now, result.total_segments);
        DBG.printf("SC: 分析未通过，共 %d 段, free heap=%u\n", result.total_segments, (unsigned)esp_get_free_heap_size());
        return;
    }

    if (result.valid) {
        bms->updateSelfConsumption(result.self_consumption_mA, result.segment_count,
                                   result.total_segments, now, now);
    }

    DBG.printf("SC: done, free heap=%u\n", (unsigned)esp_get_free_heap_size());
}

static void* allocateAnalysisBuffer(size_t bytes) {
    constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (heap_caps_get_total_size(external)) return heap_caps_calloc(1, bytes, external);
    if (heap_caps_get_free_size(internal) < bytes + 16384 ||
        heap_caps_get_largest_free_block(internal) < bytes + 4096) return nullptr;
    return heap_caps_calloc(1, bytes, internal);
}

bool SystemManagement::scanRawSamples(uint32_t cutoff_ts, RawScanResult& result) {
    result.seg_count = 0;

    static const int MAX_RAW_FILES = 32;
    const int CHUNK = 32;
    char (*filenames)[32] = (char(*)[32])allocateAnalysisBuffer(MAX_RAW_FILES * 32);
    RawSample* buf = (RawSample*)allocateAnalysisBuffer(CHUNK * sizeof(RawSample));
    if (!filenames || !buf) {
        free(filenames);
        free(buf);
        DBG.println("SCAN: malloc failed");
        return false;
    }

    int file_count = 0;
    if (g_spiffs_mutex) xSemaphoreTake(g_spiffs_mutex, portMAX_DELAY);
    {
        DIR *dir = opendir("/spiffs/raw");
        if (dir) {
            while (file_count < MAX_RAW_FILES) {
                auto *ent = readdir(dir);
                if (!ent) break;
                const char *name = ent->d_name;
                if (strlen(name) != 12 || strspn(name,"0123456789") != 8 || strcmp(name+8,".bin")) continue;
                snprintf(filenames[file_count++],32,"/spiffs/raw/%.12s",name);
            }
            closedir(dir);
        }
    }
    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);

    for (int i = 0; i < file_count - 1; i++) {
        for (int j = i + 1; j < file_count; j++) {
            if (strcmp(filenames[i], filenames[j]) > 0) {
                char tmp[32];
                strlcpy(tmp, filenames[i], 32);
                strlcpy(filenames[i], filenames[j], 32);
                strlcpy(filenames[j], tmp, 32);
            }
        }
    }

    static const int MAX_SCAN_DAYS = 7;
    if (file_count > MAX_SCAN_DAYS) {
        int skip = file_count - MAX_SCAN_DAYS;
        memmove(filenames, filenames + skip, MAX_SCAN_DAYS * 32);
        file_count = MAX_SCAN_DAYS;
    }

    if (file_count == 0) {
        free(filenames);
        free(buf);
        return false;
    }

    uint32_t prev_ts = 0;

    bool in_block = false;
    uint32_t blk_start_ts = 0, blk_end_ts = 0;
    int16_t blk_temp_min = 127, blk_temp_max = -127;
    uint16_t blk_mins = 0;

    uint32_t longest_start_ts = 0, longest_end_ts = 0;
    uint16_t longest_mins = 0;

    auto finalizeBlock = [&]() {
        if (!in_block) return;
        if (blk_mins >= MIN_BLOCK_MINS && blk_mins > longest_mins) {
            longest_mins = blk_mins;
            longest_start_ts = blk_start_ts;
            longest_end_ts = blk_end_ts;
        }
        in_block = false;
    };

    for (int fi = 0; fi < file_count; fi++) {
        if (g_spiffs_mutex) xSemaphoreTake(g_spiffs_mutex, portMAX_DELAY);

        FILE *f = fopen(filenames[fi], "rb");
        if (!f) {
            if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
            continue;
        }

        while (int to_read = fread(buf, sizeof(RawSample), CHUNK, f)) {

            for (int i = 0; i < to_read; i++) {
                RawSample& s = buf[i];

                if (s.timestamp < cutoff_ts) {
                    prev_ts = s.timestamp;
                    continue;
                }

                if (prev_ts > 0 && s.timestamp > prev_ts + 600) {
                    finalizeBlock();
                }

                bool is_quiet = (abs(s.current_mA) < 5);

                if (is_quiet) {
                    if (!in_block) {
                        in_block = true;
                        blk_start_ts = s.timestamp;
                        blk_temp_min = 127;
                        blk_temp_max = -127;
                        blk_mins = 0;
                    }
                    blk_end_ts = s.timestamp;
                    blk_mins++;
                    if (s.temperature < blk_temp_min) blk_temp_min = s.temperature;
                    if (s.temperature > blk_temp_max) blk_temp_max = s.temperature;
                } else {
                    finalizeBlock();
                }

                prev_ts = s.timestamp;
            }
        }

        fclose(f);
        if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
    }

    finalizeBlock();

    if (longest_mins == 0) {
        free(filenames);
        free(buf);
        return true;
    }

    static constexpr int TRIM = 10;
    static constexpr int AVG_N = 10;
    float v_first_sum = 0, v_last_sum = 0;
    uint16_t v_first_cnt = 0, v_last_cnt = 0;
    uint32_t trimmed_ts_start = 0, trimmed_ts_end = 0;
    int16_t trimmed_temp_min = 127, trimmed_temp_max = -127;
    uint16_t sample_in_block = 0;
    uint16_t block_total = longest_mins;

    uint16_t skip_start = TRIM;
    uint16_t avg_start_end = TRIM + AVG_N;
    uint16_t avg_end_start = (block_total > TRIM + AVG_N) ? block_total - TRIM - AVG_N : avg_start_end;
    uint16_t skip_end = (block_total > TRIM) ? block_total - TRIM : block_total;

    uint8_t cell_count;
    {
        std::lock_guard guard(controlLock);
        cell_count=bms->config_.cell_count;
    }
    if (!cell_count || cell_count>5) { free(filenames); free(buf); return false; }

    for (int fi = 0; fi < file_count; fi++) {
        if (g_spiffs_mutex) xSemaphoreTake(g_spiffs_mutex, portMAX_DELAY);

        FILE *f = fopen(filenames[fi], "rb");
        if (!f) {
            if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
            continue;
        }

        while (int to_read = fread(buf, sizeof(RawSample), CHUNK, f)) {

            for (int i = 0; i < to_read; i++) {
                RawSample& s = buf[i];
                if (s.timestamp < longest_start_ts || s.timestamp > longest_end_ts) continue;
                if (abs(s.current_mA) >= 5) continue;

                if (sample_in_block == 0) {
                    trimmed_ts_start = s.timestamp;
                }
                trimmed_ts_end = s.timestamp;
                if (s.temperature < trimmed_temp_min) trimmed_temp_min = s.temperature;
                if (s.temperature > trimmed_temp_max) trimmed_temp_max = s.temperature;

                float sample_cell_avg = 0;
                for (int c = 0; c < cell_count && c < 5; c++) sample_cell_avg += s.cell_mv[c];
                sample_cell_avg /= (float)cell_count;

                if (sample_in_block >= skip_start && sample_in_block < avg_start_end) {
                    v_first_sum += sample_cell_avg;
                    v_first_cnt++;
                }
                if (sample_in_block >= avg_end_start && sample_in_block < skip_end) {
                    v_last_sum += sample_cell_avg;
                    v_last_cnt++;
                }

                sample_in_block++;
            }
        }

        fclose(f);
        if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
    }

    if (v_first_cnt > 0 && v_last_cnt > 0 && bms) {
        std::lock_guard guard(controlLock);
        float v_first_avg = v_first_sum / v_first_cnt;
        float v_last_avg = v_last_sum / v_last_cnt;

        result.seg_count = 1;
        QuiescentSegment& seg = result.segments[0];
        seg.start_ts = trimmed_ts_start;
        seg.end_ts = trimmed_ts_end;
        seg.soc_start = bms->calculateSOC_FromVoltage(v_first_avg);
        seg.soc_end = bms->calculateSOC_FromVoltage(v_last_avg);
        seg.temp_min = trimmed_temp_min;
        seg.temp_max = trimmed_temp_max;
        seg.block_mins = sample_in_block;
    }

    free(filenames);
    free(buf);
    return true;
}

bool SystemManagement::findQuiescentSegments(uint32_t now_ts, const RawScanResult& scan_result, SCAnalysisResult& result) {
    result.total_segments = scan_result.seg_count;

    if (scan_result.seg_count == 0) return false;

    const QuiescentSegment& seg = scan_result.segments[0];
    result.total_segments = 1;

    if (seg.soc_start < 10 || seg.soc_start > 90) return false;
    if (seg.soc_end < 10 || seg.soc_end > 90) return false;

    uint32_t total_quiet_secs = (uint32_t)seg.block_mins * 60;
    if (total_quiet_secs < MIN_TOTAL_DURATION) return false;

    if (seg.end_ts<=seg.start_ts || seg.end_ts>now_ts) return false;
    float span_hours = (float)(seg.end_ts - seg.start_ts) / 3600.0f;
    if (span_hours <= 0.01f) return false;

    float q_nominal = (float)bms->config_.nominal_capacity_mAh;
    float soh = globalState.bms.soh;
    if (soh <= 0 || soh > 100) soh = 100.0f;
    float q_actual = q_nominal * soh / 100.0f;

    float delta_soc = seg.soc_start - seg.soc_end;
    if (!(delta_soc > 0) || seg.temp_max - seg.temp_min > 5) return false;
    if (bms->chemistry() == CHEM_LFP && seg.soc_start >= 87 && seg.soc_end <= 22) return false;
    float soc_rate = delta_soc / span_hours;
    float sc_current = q_actual * soc_rate / 100.0f;

    float t_avg = (seg.temp_min + seg.temp_max) / 2.0f;
    float sc_25c = sc_current / (1.0f + 0.015f * (t_avg - 25.0f));

    if (!(sc_25c > 0 && sc_25c <= 20.0f)) return false;

    DBG.printf("SC: %.4f%%->%.4f%% dSOC:%.4f%% t:%.1fh sc:%.3fmA\n",
                 seg.soc_start, seg.soc_end, delta_soc, span_hours, sc_25c);

    result.self_consumption_mA = sc_25c;
    result.segment_count = 1;
    result.valid = true;

    return true;
}

void SystemManagement::analyzeBurstIR() {
    if (!bms) return;

    if (g_spiffs_mutex) xSemaphoreTake(g_spiffs_mutex, portMAX_DELAY);

    constexpr char path[] = "/spiffs/raw/burst.bin";
    constexpr uint32_t MAX_BURST_SAMPLES = 50;
    constexpr uint8_t IR_RECENT_COUNT = 10;
    auto *recent_buf = (BurstSample*)allocateAnalysisBuffer(MAX_BURST_SAMPLES * sizeof(BurstSample));
    uint32_t recent_count = 0, entry_count = 0;
    FILE *file = recent_buf ? fopen(path, "rb") : nullptr;
    if (file) {
        if (!fseek(file,0,SEEK_END)) {
            long length = ftell(file);
            long skip = length - long(MAX_BURST_SAMPLES * sizeof(BurstSample));
            if (length > 0 && length % sizeof(BurstSample) == 0 && !fseek(file,skip > 0 ? skip : 0,SEEK_SET)) {
                entry_count = length / sizeof(BurstSample);
                recent_count = fread(recent_buf,sizeof(BurstSample),MAX_BURST_SAMPLES,file);
                if (skip > 0 && recent_count == MAX_BURST_SAMPLES) {
                    fclose(file);
                    file = fopen("/spiffs/raw/burst.tmp", "wb");
                    if (file) {
                        bool ok = fwrite(recent_buf,sizeof(BurstSample),recent_count,file) == recent_count;
                        if (!fclose(file) && ok && !rename(path,"/spiffs/raw/burst.bak")) {
                            if (!rename("/spiffs/raw/burst.tmp",path)) remove("/spiffs/raw/burst.bak");
                            else rename("/spiffs/raw/burst.bak",path);
                        }
                        file = nullptr;
                    }
                }
            }
        }
        if (file) fclose(file);
    }
    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
    if (!recent_count) { free(recent_buf); return; }

    std::lock_guard guard(controlLock);
    if (!bms->config_.cell_count || bms->config_.cell_count>5) { free(recent_buf); return; }
    float ir_sum[5] = {};
    uint8_t ir_valid_count[5] = {};
    uint8_t ir_start = (recent_count > IR_RECENT_COUNT) ? recent_count - IR_RECENT_COUNT : 0;

    for (uint32_t i = ir_start; i < recent_count; i++) {
        BurstSample& bs = recent_buf[i];
        int32_t delta_current = bs.current_after - bs.current_before;
        if (abs(delta_current) < bms->limits().burst_min_delta_mA) continue;

        for (uint8_t ch = 0; ch < 5; ch++) {
            if (!bs.cell_after[ch] || !bs.cell_before[ch]) continue;

            int16_t delta_mv = (int16_t)bs.cell_after[ch] - (int16_t)bs.cell_before[ch];
            float r_mΩ = (float)delta_mv / (float)delta_current * 1000.0f;

            if (r_mΩ > 0.5f && r_mΩ < 500.0f) {
                ir_sum[ch] += r_mΩ;
                ir_valid_count[ch]++;
            }
        }
    }

    float ir_result[5] = {};
    bool all_valid = true;
    for (uint8_t i = 0; i < bms->config_.cell_count; i++) {
        if (ir_valid_count[i] >= 1) {
            ir_result[i] = ir_sum[i] / ir_valid_count[i];
        } else {
            all_valid = false;
        }
    }

    if (all_valid) {
        bms->updateInternalResistance(ir_result, entry_count>255 ? 255 : entry_count);
        DBG.printf("IR: %.1f/%.1f/%.1f/%.1f/%.1fmΩ %d样本\n",
                     ir_result[0], ir_result[1], ir_result[2], ir_result[3], ir_result[4], entry_count);
    } else {
        DBG.printf("IR: burst样本不足 %d 条\n", entry_count);
    }

    free(recent_buf);
}
