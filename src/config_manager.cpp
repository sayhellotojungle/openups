#include "config_manager.h"
#include "Arduino.h"
#include "pins_config.h"
#include "event_bus.h"
#include "event_types.h"
#include "debug.h"
#include "i18n.h"
#include "webhook_presets.h"
#include <SPIFFS.h>
#include <esp_spiffs.h>
#include <ArduinoJson.h>
#include <SHA2Builder.h>

// SPIFFS 互斥锁（定义于 system_management.cpp，保护 /log /raw 等并发文件访问）
extern SemaphoreHandle_t g_spiffs_mutex;

// Webhook 配置在 SPIFFS 中的存储路径（NVS 20KB 无法容纳 3849 字节的结构体）
#define WEBHOOK_CONFIG_PATH "/webhook_cfg.json"
#define WEBHOOK_BACKUP_PATH WEBHOOK_CONFIG_PATH ".bak"
#define WEBHOOK_TMP_PATH WEBHOOK_CONFIG_PATH ".tmp"
#define WH_SPIFFS_SPACE_MARGIN 4096

// 静态实例指针，供事件回调使用
static ConfigManager* s_configManagerInstance = nullptr;

#define CFG_BLOB_MAGIC 0x55505343UL
#define CFG_BLOB_FMT_VER 1
#define CFG_KEY_SLOT_A "cfg_a"
#define CFG_KEY_SLOT_B "cfg_b"
#define CFG_KEY_ACTIVE "cfg_act"
#define CFG_KEY_SETUP "cfg_setup"

// 仅用于 NVS 迁移的 v1 冻结布局（对应加 config_version/chemistry 之前的 BMS_Config_t）
// 注意：sizeof(BMS_Config_v1_t) == sizeof(BMS_Config_t)（对齐填充抵消了新增字段），
// 因此 v2 使用新 key "bms_cfg2" 区分，绝不能只靠长度判断版本。
typedef struct {
    uint8_t cell_count;
    uint32_t nominal_capacity_mAh;
    uint16_t cell_ov_threshold;
    uint16_t cell_uv_threshold;
    uint16_t cell_ov_recover;
    uint16_t cell_uv_recover;
    uint16_t max_charge_current;
    uint16_t max_discharge_current;
    uint16_t short_circuit_threshold;
    float temp_overheat_threshold;
    bool balancing_enabled;
    float balancing_voltage_diff;
} BMS_Config_v1_t;

ConfigManager::ConfigManager() :
    configMutex(xSemaphoreCreateRecursiveMutex()),
    configCsec(portMUX_INITIALIZER_UNLOCKED),
    nvsMutex(xSemaphoreCreateRecursiveMutex()),
    commitMutex(xSemaphoreCreateRecursiveMutex()),
    m_isConfigModeRequired(false),
    web_pass_sha_valid_(false) {
    web_username_[0] = '\0';
    web_password_[0] = '\0';
    loadDefaults();
}

void ConfigManager::sha256Digest(const char* input, uint8_t out[32]) {
    SHA256Builder sha;
    sha.begin();
    sha.add((const uint8_t*)input, strlen(input));
    sha.calculate();
    sha.getBytes(out);
}

void ConfigManager::begin() {
    s_configManagerInstance = this;
    EventBus::getInstance().subscribe(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, onConfigChangeRequest);
}

bool ConfigManager::loadConfiguration(bool forceReset) {
    DBG.println(F("Loading configuration from flash..."));

    if (!forceReset) {
        NvsLock nlock(nvsMutex);
        if (nlock.locked && preferences.begin("ups_config", true)) {
            size_t ulen = preferences.getBytes("web_user", web_username_, sizeof(web_username_) - 1);
            size_t plen = preferences.getBytes("web_pass", web_password_, sizeof(web_password_) - 1);
            size_t shaLen = preferences.getBytes("web_pass_sha", web_pass_sha_, sizeof(web_pass_sha_));
            preferences.end();
            web_username_[ulen] = '\0';
            web_password_[plen] = '\0';
            web_pass_sha_valid_ = (shaLen == sizeof(web_pass_sha_));
            if (!web_pass_sha_valid_ && plen > 0) {
                sha256Digest(web_password_, web_pass_sha_);
                web_pass_sha_valid_ = true;
                if (preferences.begin("ups_config", false)) {
                    preferences.putBytes("web_pass_sha", web_pass_sha_, sizeof(web_pass_sha_));
                    preferences.end();
                    DBG.println(F("[ConfigMgr] Web password migrated to SHA-256 storage"));
                } else {
                    DBG.println(F("[ConfigMgr] Failed to open NVS for password hash migration"));
                }
            }
        } else {
            DBG.println(F("[ConfigMgr] NVS open failed for web credentials"));
        }
    }

    if (forceReset) {
        DBG.println(F("Force reset requested - resetting to defaults"));
        clearWebCredentials();
        resetToDefaults();
        m_isConfigModeRequired = true;
        setSetupPending();
        if (!persistVersioned(systemConfig, bmsConfig, powerConfig, nullptr, nullptr)) {
            DBG.println(F("[ConfigMgr] Failed to persist defaults after force reset"));
        }
        I18n::loadLanguage();
        return true;
    }

    NvsLock loadLock(nvsMutex);
    if (!loadLock.locked) {
        DBG.println(F("[ConfigMgr] NVS lock timeout on load - booting defaults in config mode"));
        loadDefaults();
        m_isConfigModeRequired = true;
        I18n::loadLanguage();
        return true;
    }

    ConfigBlob blob;
    memset(&blob, 0, sizeof(blob));
    bool fromBackup = false;
    bool combinedOk = readCombinedBlob(blob, fromBackup);

    if (combinedOk) {
        bool sectionsOk = validateSystemConfig(blob.payload.sys) &&
                          validateBMSConfig(blob.payload.bms) &&
                          validatePowerConfig(blob.payload.power);
        if (sectionsOk) {
            if (fromBackup) {
                DBG.println(F("[ConfigMgr] Active config slot invalid - recovered from backup slot"));
            }
            taskENTER_CRITICAL(&configCsec);
            memcpy(&systemConfig, &blob.payload.sys, sizeof(Configuration));
            memcpy(&bmsConfig, &blob.payload.bms, sizeof(BMS_Config_t));
            memcpy(&powerConfig, &blob.payload.power, sizeof(Power_Config_t));
            taskEXIT_CRITICAL(&configCsec);
            if (!validateCrossConfig(blob.payload.bms, blob.payload.power, true)) {
                DBG.println(F("[ConfigMgr] Loaded config fails cross-validation - repair mode"));
                m_isConfigModeRequired = true;
                setSetupPending();
            } else {
                m_isConfigModeRequired = isSetupPending();
                if (m_isConfigModeRequired) {
                    DBG.println(F("[ConfigMgr] Setup pending - wizard not completed yet"));
                }
            }
            DBG.println(m_isConfigModeRequired ? F("Configuration loaded - config mode")
                                               : F("Configuration loaded and validated successfully"));
            I18n::loadLanguage();
            return m_isConfigModeRequired;
        }
        DBG.println(F("[ConfigMgr] Combined config fails section validation - falling back to legacy keys"));
    }

    Configuration loadedSystemConfig;
    BMS_Config_t loadedBMSConfig;
    Power_Config_t loadedPowerConfig;
    memset(&loadedSystemConfig, 0, sizeof(loadedSystemConfig));
    memset(&loadedBMSConfig, 0, sizeof(loadedBMSConfig));
    memset(&loadedPowerConfig, 0, sizeof(loadedPowerConfig));
    BMS_Config_v1_t v1;
    memset(&v1, 0, sizeof(v1));
    size_t systemBytes = 0;
    size_t bmsBytes = 0;
    size_t powerBytes = 0;
    size_t v1Bytes = 0;
    if (preferences.begin("ups_config", true)) {
        systemBytes = preferences.getBytes("sys_config", &loadedSystemConfig, sizeof(Configuration));
        bmsBytes = preferences.getBytes("bms_cfg2", &loadedBMSConfig, sizeof(BMS_Config_t));
        if (bmsBytes != sizeof(BMS_Config_t) ||
            loadedBMSConfig.config_version != BMS_CONFIG_VERSION) {
            v1Bytes = preferences.getBytes("bms_config", &v1, sizeof(BMS_Config_v1_t));
        }
        powerBytes = preferences.getBytes("power_config", &loadedPowerConfig, sizeof(Power_Config_t));
        preferences.end();
    } else {
        DBG.println(F("[ConfigMgr] NVS open failed for legacy config read"));
        loadDefaults();
        m_isConfigModeRequired = true;
        I18n::loadLanguage();
        return true;
    }

    bool bmsMigrated = false;
    if (bmsBytes != sizeof(BMS_Config_t) ||
        loadedBMSConfig.config_version != BMS_CONFIG_VERSION) {
        if (v1Bytes == sizeof(BMS_Config_v1_t) && v1.cell_count >= 3 && v1.cell_count <= 5) {
            memset(&loadedBMSConfig, 0, sizeof(BMS_Config_t));
            loadedBMSConfig.config_version        = BMS_CONFIG_VERSION;
            loadedBMSConfig.chemistry             = CHEM_NCM;
            loadedBMSConfig.cell_count            = v1.cell_count;
            loadedBMSConfig.nominal_capacity_mAh  = v1.nominal_capacity_mAh;
            loadedBMSConfig.cell_ov_threshold     = v1.cell_ov_threshold;
            loadedBMSConfig.cell_uv_threshold     = v1.cell_uv_threshold;
            loadedBMSConfig.cell_ov_recover       = v1.cell_ov_recover;
            loadedBMSConfig.cell_uv_recover       = v1.cell_uv_recover;
            loadedBMSConfig.max_charge_current    = v1.max_charge_current;
            loadedBMSConfig.max_discharge_current = v1.max_discharge_current;
            loadedBMSConfig.short_circuit_threshold = v1.short_circuit_threshold;
            loadedBMSConfig.temp_overheat_threshold = v1.temp_overheat_threshold;
            loadedBMSConfig.balancing_enabled     = v1.balancing_enabled;
            loadedBMSConfig.balancing_voltage_diff = v1.balancing_voltage_diff;
            bmsBytes = sizeof(BMS_Config_t);
            bmsMigrated = true;
            DBG.println(F("BMS config migrated v1 -> v2 (chemistry=NCM)"));
        }
    }

    bool systemValid = true;
    bool bmsValid = true;
    bool powerValid = true;
    if (systemBytes == 0) {
        DBG.println(F("  - System configuration key not found"));
        systemValid = false;
    } else if (systemBytes != sizeof(Configuration)) {
        DBG.println(F("  - System configuration length mismatch"));
        systemValid = false;
    } else if (!validateSystemConfig(loadedSystemConfig)) {
        DBG.println(F("  - System configuration validation failed"));
        systemValid = false;
    }
    if (bmsBytes == 0) {
        DBG.println(F("  - BMS configuration key not found"));
        bmsValid = false;
    } else if (bmsBytes != sizeof(BMS_Config_t)) {
        DBG.println(F("  - BMS configuration length mismatch (version incompatible)"));
        bmsValid = false;
    } else if (!validateBMSConfig(loadedBMSConfig)) {
        DBG.println(F("  - BMS configuration validation failed"));
        bmsValid = false;
    }
    if (powerBytes == 0) {
        DBG.println(F("  - Power configuration key not found"));
        powerValid = false;
    } else if (powerBytes != sizeof(Power_Config_t)) {
        DBG.println(F("  - Power configuration length mismatch"));
        powerValid = false;
    } else if (!validatePowerConfig(loadedPowerConfig)) {
        DBG.println(F("  - Power configuration validation failed"));
        powerValid = false;
    }

    bool crossFail = bmsValid && powerValid &&
                     !validateCrossConfig(loadedBMSConfig, loadedPowerConfig, true);

    bool firstBoot = (systemBytes == 0 && bmsBytes == 0 && v1Bytes == 0 && powerBytes == 0);

    loadDefaults();
    Configuration defSys = systemConfig;
    BMS_Config_t defBms = bmsConfig;
    Power_Config_t defPow = powerConfig;

    if (firstBoot) {
        DBG.println(F("First boot - no configuration found, entering wizard"));
        m_isConfigModeRequired = true;
        setSetupPending();
        if (!persistVersioned(systemConfig, bmsConfig, powerConfig, nullptr, nullptr)) {
            DBG.println(F("[ConfigMgr] Failed to persist first-boot defaults"));
        }
        I18n::loadLanguage();
        return true;
    }

    bool allValid = systemValid && bmsValid && powerValid;
    if (systemValid) {
        systemConfig = loadedSystemConfig;
    } else {
        DBG.println(F("  - System section unusable, safe defaults applied (new identifier)"));
    }
    if (bmsValid) {
        bmsConfig = loadedBMSConfig;
    } else {
        DBG.println(F("  - BMS section unusable, safe battery defaults applied"));
    }
    if (powerValid) {
        powerConfig = loadedPowerConfig;
    } else {
        powerConfig = defPow;
        if (bmsValid) {
            powerConfig.charge_voltage_limit = (uint16_t)(loadedBMSConfig.cell_count *
                getChemistryLimits((BatteryChemistry_t)loadedBMSConfig.chemistry).recommended_charge_cell_mV);
        }
        DBG.println(F("  - Power section unusable, safe defaults applied"));
    }

    m_isConfigModeRequired = !allValid || crossFail;
    if (!allValid) {
        DBG.println(F("Configuration partially invalid - repair mode, valid sections preserved"));
    }
    if (crossFail) {
        DBG.println(F("Loaded BMS/Power combination fails cross-check - repair mode, charging disabled"));
    }

    if (m_isConfigModeRequired) {
        setSetupPending();
    } else {
        clearSetupPending();
    }

    if (persistVersioned(systemConfig, bmsConfig, powerConfig, nullptr, nullptr)) {
        DBG.println(bmsMigrated
            ? F("Legacy config migrated to unified snapshot (legacy keys kept)")
            : F("Legacy config captured into unified snapshot (legacy keys kept)"));
    } else {
        DBG.println(F("[ConfigMgr] Migration write failed - legacy config kept, running from loaded values"));
    }

    I18n::loadLanguage();
    return m_isConfigModeRequired;
}

bool ConfigManager::saveConfiguration() {
    DBG.println(F("Saving all configuration to flash immediately..."));
    SemGuard cguard(commitMutex, pdMS_TO_TICKS(1000));
    if (!cguard.locked) {
        DBG.println(F("[ConfigMgr] saveConfiguration: commit lock timeout"));
        return false;
    }
    Configuration sys;
    BMS_Config_t bms;
    Power_Config_t power;
    snapshotConfigurations(sys, bms, power);
    ConfigPayload prev;
    memset(&prev, 0, sizeof(prev));
    bool hadPrev = false;
    if (!persistVersioned(sys, bms, power, &prev, &hadPrev)) {
        return false;
    }
    if (hadPrev) {
        if (memcmp(&prev.bms, &bms, sizeof(BMS_Config_t)) != 0) {
            EventBus::getInstance().publish(EVT_CONFIG_BMS_CHANGED, &bmsConfig);
        }
        if (memcmp(&prev.power, &power, sizeof(Power_Config_t)) != 0) {
            EventBus::getInstance().publish(EVT_CONFIG_POWER_CHANGED, &powerConfig);
        }
    }
    return true;
}

void ConfigManager::resetWiFiConfig() {
    DBG.println(F("Resetting WiFi configuration to defaults..."));
    Configuration sys;
    BMS_Config_t bms;
    Power_Config_t power;
    snapshotConfigurations(sys, bms, power);
    memset(sys.wifi_ssid, 0, sizeof(sys.wifi_ssid));
    memset(sys.wifi_pass, 0, sizeof(sys.wifi_pass));
    ConfigCommitResult result;
    if (!commitConfiguration(sys, bms, power, result)) {
        DBG.println(F("[ConfigMgr] resetWiFiConfig: commit failed, stored WiFi config kept"));
    }
}

void ConfigManager::resetConfiguration() {
    {
        CfgLock lock(configMutex);
        if (!lock.locked) return;
        DBG.println(F("Resetting configuration to defaults..."));
        NvsLock nlock(nvsMutex);
        if (nlock.locked && preferences.begin("ups_config", false)) {
            preferences.clear();
            preferences.end();
        } else {
            DBG.println(F("[ConfigMgr] resetConfiguration: NVS open failed"));
        }
        web_username_[0] = '\0';
        web_password_[0] = '\0';
        web_pass_sha_valid_ = false;
    }

    resetToDefaults();
    m_isConfigModeRequired = true;
    setSetupPending();
    if (!persistVersioned(systemConfig, bmsConfig, powerConfig, nullptr, nullptr)) {
        DBG.println(F("[ConfigMgr] resetConfiguration: failed to persist defaults"));
    }
}

void ConfigManager::snapshotConfigurations(Configuration& sys, BMS_Config_t& bms, Power_Config_t& power) {
    taskENTER_CRITICAL(&configCsec);
    memcpy(&sys, &systemConfig, sizeof(Configuration));
    memcpy(&bms, &bmsConfig, sizeof(BMS_Config_t));
    memcpy(&power, &powerConfig, sizeof(Power_Config_t));
    taskEXIT_CRITICAL(&configCsec);
}

bool ConfigManager::commitConfiguration(const Configuration& sys, const BMS_Config_t& bms,
                                        const Power_Config_t& power, ConfigCommitResult& result) {
    memset(&result, 0, sizeof(result));
    SemGuard cguard(commitMutex, pdMS_TO_TICKS(1000));
    if (!cguard.locked) {
        DBG.println(F("[ConfigMgr] commit: another commit in progress"));
        return false;
    }

    Configuration curSys;
    BMS_Config_t curBms;
    Power_Config_t curPow;
    snapshotConfigurations(curSys, curBms, curPow);

    bool sysSecChanged = memcmp(&sys, &curSys, sizeof(Configuration)) != 0;
    bool bmsSecChanged = memcmp(&bms, &curBms, sizeof(BMS_Config_t)) != 0;
    bool powSecChanged = memcmp(&power, &curPow, sizeof(Power_Config_t)) != 0;
    result.system_changed = sysSecChanged;
    result.bms_changed = bmsSecChanged;
    result.power_changed = powSecChanged;

    if (!sysSecChanged && !bmsSecChanged && !powSecChanged) {
        if (validateCrossConfig(bms, power, true)) {
            clearSetupPending();
            result.success = true;
            result.applied_immediately = true;
            return true;
        }
        DBG.println(F("[ConfigMgr] commit rejected: stored config still fails cross-validation"));
        return false;
    }

    if (!validateSystemConfig(sys) ||
        !validateBMSConfig(bms) ||
        !validatePowerConfig(power) ||
        !validateCrossConfig(bms, power, true)) {
        DBG.println(F("[ConfigMgr] commit rejected by validation - runtime config unchanged"));
        return false;
    }

    bool netFieldsChanged = strcmp(curSys.wifi_ssid, sys.wifi_ssid) != 0 ||
                            strcmp(curSys.wifi_pass, sys.wifi_pass) != 0 ||
                            curSys.use_static_ip != sys.use_static_ip ||
                            strcmp(curSys.static_ip, sys.static_ip) != 0 ||
                            strcmp(curSys.static_gateway, sys.static_gateway) != 0 ||
                            strcmp(curSys.static_subnet, sys.static_subnet) != 0 ||
                            strcmp(curSys.static_dns, sys.static_dns) != 0;
    bool wifiReconnectNeeded = strcmp(curSys.wifi_ssid, sys.wifi_ssid) != 0 ||
                               strcmp(curSys.wifi_pass, sys.wifi_pass) != 0;
    bool sysIoChanged = curSys.led_brightness != sys.led_brightness ||
                        curSys.buzzer_volume != sys.buzzer_volume ||
                        curSys.buzzer_enabled != sys.buzzer_enabled ||
                        curSys.xiaomi_sensor_enabled != sys.xiaomi_sensor_enabled;
    bool hidChanged = curSys.hid_enabled != sys.hid_enabled ||
                      curSys.hid_report_mode != sys.hid_report_mode;
    bool mqttChanged = strcmp(curSys.mqtt_broker, sys.mqtt_broker) != 0 ||
                       curSys.mqtt_port != sys.mqtt_port ||
                       strcmp(curSys.mqtt_username, sys.mqtt_username) != 0 ||
                       strcmp(curSys.mqtt_password, sys.mqtt_password) != 0;
    bool chemChanged = curBms.chemistry != bms.chemistry;

    if (!persistVersioned(sys, bms, power, nullptr, nullptr)) {
        DBG.println(F("[ConfigMgr] commit persist failed - runtime config unchanged, no events"));
        result.persistence_failed = true;
        return false;
    }

    {
        CfgLock lock(configMutex);
        if (!lock.locked) {
            DBG.println(F("[ConfigMgr] commit: config lock timeout on runtime swap"));
        }
        taskENTER_CRITICAL(&configCsec);
        memcpy(&systemConfig, &sys, sizeof(Configuration));
        memcpy(&bmsConfig, &bms, sizeof(BMS_Config_t));
        memcpy(&powerConfig, &power, sizeof(Power_Config_t));
        taskEXIT_CRITICAL(&configCsec);
    }

    clearSetupPending();

    result.wifi_changed = netFieldsChanged;
    result.system_io_changed = sysIoChanged;
    result.hid_changed = hidChanged;
    result.mqtt_changed = mqttChanged;
    result.chemistry_changed = chemChanged;
    result.network_reconnect_required = wifiReconnectNeeded;

    if (sysSecChanged) {
        if (sysIoChanged) {
            EventBus::getInstance().publish(EVT_CONFIG_SYSTEM_CHANGED, &systemConfig);
        }
        if (netFieldsChanged) {
            EventBus::getInstance().publish(EVT_CONFIG_WIFI_CHANGED, &systemConfig);
        }
        if (hidChanged) {
            EventBus::getInstance().publish(EVT_CONFIG_UPS_CHANGED, &systemConfig);
        }
    }
    if (chemChanged) {
        result.restart_required = true;
        result.applied_immediately = false;
    } else {
        if (bmsSecChanged) {
            EventBus::getInstance().publish(EVT_CONFIG_BMS_CHANGED, &bmsConfig);
        }
        if (powSecChanged) {
            EventBus::getInstance().publish(EVT_CONFIG_POWER_CHANGED, &powerConfig);
        }
        result.restart_required = mqttChanged;
        result.applied_immediately = !mqttChanged;
    }

    DBG.println(F("[ConfigMgr] Configuration committed atomically"));
    return true;
}

bool ConfigManager::updateSystemConfig(const Configuration& config, bool immediate) {
    (void)immediate;
    Configuration curSys;
    BMS_Config_t curBms;
    Power_Config_t curPow;
    snapshotConfigurations(curSys, curBms, curPow);
    ConfigCommitResult result;
    return commitConfiguration(config, curBms, curPow, result);
}

bool ConfigManager::updateBMSConfig(const BMS_Config_t& config, bool immediate) {
    (void)immediate;
    Configuration curSys;
    BMS_Config_t curBms;
    Power_Config_t curPow;
    snapshotConfigurations(curSys, curBms, curPow);
    ConfigCommitResult result;
    return commitConfiguration(curSys, config, curPow, result);
}

bool ConfigManager::updatePowerConfig(const Power_Config_t& config, bool immediate) {
    (void)immediate;
    Configuration curSys;
    BMS_Config_t curBms;
    Power_Config_t curPow;
    snapshotConfigurations(curSys, curBms, curPow);
    ConfigCommitResult result;
    return commitConfiguration(curSys, curBms, config, result);
}

// Private helper methods

void ConfigManager::loadDefaults() {
    loadSystemDefaults();
    loadBMSDefaults();
    loadPowerDefaults();
}

void ConfigManager::loadSystemDefaults() {
    // System configuration defaults
    memset(&systemConfig, 0, sizeof(Configuration));
    
    // 生成随机设备标识符 (4个字符: 0-9a-z)
    generateDeviceIdentifier(systemConfig.identifier, sizeof(systemConfig.identifier));
    DBG.printf_P(PSTR("Generated device identifier: %s\n"), systemConfig.identifier);
    
    systemConfig.buzzer_enabled = true;
    systemConfig.buzzer_volume = 100;  // 100% 音量
    systemConfig.led_brightness = 30; // 30% 亮度
    systemConfig.hid_enabled = true;  // 默认启用 HID 服务
    systemConfig.hid_report_mode = 2; // 默认百分比模式 (0: mAh, 1: mWh, 2: %)

    // 静态 IP 配置默认值 - 默认使用 DHCP
    systemConfig.use_static_ip = false;
    strncpy(systemConfig.static_ip, "192.168.1.100", sizeof(systemConfig.static_ip) - 1);
    strncpy(systemConfig.static_gateway, "192.168.1.1", sizeof(systemConfig.static_gateway) - 1);
    strncpy(systemConfig.static_subnet, "255.255.255.0", sizeof(systemConfig.static_subnet) - 1);
    strncpy(systemConfig.static_dns, "8.8.8.8", sizeof(systemConfig.static_dns) - 1);

    // NTP 服务器默认值
    strncpy(systemConfig.ntp_server, "ntp.aliyun.com", sizeof(systemConfig.ntp_server) - 1);
}

void ConfigManager::loadBMSDefaults() {
    // BMS configuration defaults - 使用安全的保守值
    bmsConfig = BMS::getDefaultConfig(3, CHEM_NCM); // 3 串三元锂默认配置
}

void ConfigManager::loadPowerDefaults() {
    // Power configuration defaults - 使用安全的保守值
    powerConfig = PowerManagement::getDefaultConfig();
    // 充电电压按 BMS 化学与串数派生（loadBMSDefaults 先于本函数执行）
    powerConfig.charge_voltage_limit = (uint16_t)(bmsConfig.cell_count *
        getChemistryLimits((BatteryChemistry_t)bmsConfig.chemistry).recommended_charge_cell_mV);
}

bool ConfigManager::validateSystemConfig(const Configuration& config) {
    // Basic validation
    
    // 验证设备标识符：必须为4个字符，且为0-9a-z
    if (strlen(config.identifier) != 4) {
        DBG.printf_P(PSTR("  Invalid device identifier length: %d (must be 4)\n"), strlen(config.identifier));
        return false;
    }
    
    for (int i = 0; i < 4; i++) {
        char c = config.identifier[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) {
            DBG.printf_P(PSTR("  Invalid device identifier character: '%c' at position %d\n"), c, i);
            return false;
        }
    }
    
    // Validate WiFi SSID (can be empty for AP mode)
    // Validate LED brightness range
    if (config.led_brightness > 100) {
        DBG.println(F("  LED brightness out of range (0-100)"));
        return false;
    }
    
    // Validate buzzer volume range
    if (config.buzzer_volume > 100) {
        DBG.println(F("  Buzzer volume out of range (0-100)"));
        return false;
    }
    
    // Validate hid_report_mode range
    if (config.hid_report_mode > 2) {
        DBG.println(F("  HID report mode out of range (0-2)"));
        return false;
    }
    
    // 验证静态 IP 配置（如果启用）
    if (config.use_static_ip) {
        if (!isValidIPAddress(config.static_ip)) {
            DBG.println(F("  Invalid static IP address format"));
            return false;
        }
        if (!isValidIPAddress(config.static_gateway)) {
            DBG.println(F("  Invalid gateway IP address format"));
            return false;
        }
        if (!isValidIPAddress(config.static_subnet)) {
            DBG.println(F("  Invalid subnet mask format"));
            return false;
        }
        if (!isValidIPAddress(config.static_dns)) {
            DBG.println(F("  Invalid DNS server IP address format"));
            return false;
        }
    }
    
    return true;
}

// IP 地址格式验证辅助函数
bool ConfigManager::isValidIPAddress(const char* ip) {
    if (ip == nullptr || strlen(ip) == 0) {
        return false;
    }
    
    int num, dots = 0;
    const char* ptr = ip;
    
    while (*ptr) {
        // 提取数字
        num = 0;
        while (*ptr && *ptr != '.') {
            if (*ptr < '0' || *ptr > '9') {
                return false; // 非数字字符
            }
            num = num * 10 + (*ptr - '0');
            ptr++;
        }
        
        // 检查数字范围 (0-255)
        if (num < 0 || num > 255) {
            return false;
        }
        
        // 检查点号
        if (*ptr == '.') {
            dots++;
            ptr++;
            if (dots > 3) {
                return false; // 超过 3 个点
            }
        } else if (*ptr != '\0') {
            return false; // 非法字符
        }
    }
    
    // 必须恰好有 3 个点（4 个数字）
    return (dots == 3);
}

// 生成随机设备标识符 (4个字符: 0-9a-z)
void ConfigManager::generateDeviceIdentifier(char* identifier, size_t size) {
    if (size < 5) { // 需要至少5字节空间 (4字符 + 结束符)
        DBG.println(F("Warning: identifier buffer too small"));
        strncpy(identifier, "0000", size - 1);
        identifier[size - 1] = '\0';
        return;
    }
    
    // 字符集: 0-9 (10个) + a-z (26个) = 36个字符
    const char charset[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    const size_t charset_size = sizeof(charset) - 1; // 36
    
    // 使用硬件随机数生成器
    randomSeed(esp_random());
    
    for (int i = 0; i < 4; i++) {
        identifier[i] = charset[random(0, charset_size)];
    }
    identifier[4] = '\0'; // 确保字符串正确终止
}

bool ConfigManager::validateBMSConfig(const BMS_Config_t& config) {
    // 关键业务完整性检查 1: 串数必须在合法范围 (3-5)
    if (config.cell_count < 3 || config.cell_count > 5) {
        DBG.printf_P(PSTR("  Invalid cell count: %d (must be 3-5)\n"), config.cell_count);
        return false;
    }

    if (config.config_version != BMS_CONFIG_VERSION) {
        DBG.println(F("  Invalid BMS config version"));
        return false;
    }
    if (config.chemistry > CHEM_LFP) {
        DBG.println(F("  Invalid battery chemistry"));
        return false;
    }

    // 容量必须有效
    if (config.nominal_capacity_mAh == 0) {
        DBG.println(F("  Invalid nominal capacity: 0"));
        return false;
    }

    // 电压阈值必须合理 (单位：mV)
    if (config.cell_ov_threshold <= config.cell_uv_threshold) {
        DBG.println(F("  OV threshold must be greater than UV threshold"));
        return false;
    }

    // 充电电流必须大于 0
    if (config.max_charge_current == 0) {
        DBG.println(F("  Max charge current is 0"));
        return false;
    }

    return true;
}

bool ConfigManager::validatePowerConfig(const Power_Config_t& config) {
    // 关键业务完整性检查 2: 充电电流必须大于 0
    if (config.max_charge_current == 0) {
        DBG.println(F("  Max charge current is 0"));
        return false;
    }
    
    // 放电电流必须大于 0
    if (config.max_discharge_current == 0) {
        DBG.println(F("  Max discharge current is 0"));
        return false;
    }
    
    // 验证时间窗口配置
    if (config.charging_window_count > 5) {
        DBG.printf_P(PSTR("  Invalid charging window count: %d (max 5)\n"), config.charging_window_count);
        return false;
    }
    
    // 验证每个时间窗口的合法性
    for (uint8_t i = 0; i < config.charging_window_count; i++) {
        const ChargingTimeWindow_t& window = config.charging_windows[i];
        
        // 检查掩码是否有效（至少有一天）
        if (window.day_mask == 0) {
            DBG.printf_P(PSTR("  Window %d has invalid day mask (0)\n"), i);
            return false;
        }
        
        // 检查小时范围
        if (window.start_hour > 23 || window.end_hour > 24) {
            DBG.printf_P(PSTR("  Window %d has invalid hour range (%d-%d)\n"),
                           i, window.start_hour, window.end_hour);
            return false;
        }
        
        // 注：start>=end 合法（start==end 为全天窗口，start>end 为跨午夜窗口），
        // 与 isWithinTimeWindow 的判定语义保持一致
    }
    
    return true;
}

// 交叉校验：充电电压不得高于 串数×(单体OV阈值-10mV)。
// strict=true：违反即拒绝。用于 Web/提交前校验与 NVS 已存配置加载
// （已存配置违反时进修复模式而非静默放行，防止过充）；
// strict=false：仅告警，保留给兼容性调用方
bool ConfigManager::validateCrossConfig(const BMS_Config_t& bms, const Power_Config_t& power, bool strict) {
    uint32_t max_charge_mv = (uint32_t)bms.cell_count * (bms.cell_ov_threshold - 10);
    if (power.charge_voltage_limit > max_charge_mv) {
        DBG.printf_P(PSTR("  Cross-check: charge_voltage %u > cells*(OV-10)=%u %s\n"),
            power.charge_voltage_limit, max_charge_mv, strict ? "(rejected)" : "(warning)");
        return !strict;
    }
    return true;
}

// 内部重置方法 - 将所有参数设置为安全的保守值
void ConfigManager::resetToDefaults() {
    DBG.println(F("Resetting to safe default values..."));
    
    // 使用 loadDefaults() 加载各模块的默认配置
    // 这样可以保持架构一致性，默认配置由各模块自己提供
    loadDefaults();
    
    DBG.println(F("Safe default values loaded"));
}

uint32_t ConfigManager::crc32Calc(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

bool ConfigManager::blobStructOk(const ConfigBlob& blob) {
    if (blob.header.magic != CFG_BLOB_MAGIC) return false;
    if (blob.header.fmt_version != CFG_BLOB_FMT_VER) return false;
    if (blob.header.header_size != sizeof(ConfigBlobHeader)) return false;
    if (blob.header.payload_len != sizeof(ConfigPayload)) return false;
    return blob.header.crc32 == crc32Calc((const uint8_t*)&blob.payload, sizeof(ConfigPayload));
}

bool ConfigManager::readCombinedBlob(ConfigBlob& blob, bool& fromBackup) {
    fromBackup = false;
    if (!preferences.begin("ups_config", true)) {
        DBG.println(F("[ConfigMgr] NVS storage open failed"));
        return false;
    }
    uint8_t active = preferences.getUChar(CFG_KEY_ACTIVE, 0xFF);
    uint8_t first = (active == 1) ? 1 : 0;
    bool ok = false;
    for (int i = 0; i < 2 && !ok; i++) {
        uint8_t slot = (i == 0) ? first : (uint8_t)(1 - first);
        memset(&blob, 0, sizeof(blob));
        size_t n = preferences.getBytes(slot ? CFG_KEY_SLOT_B : CFG_KEY_SLOT_A, &blob, sizeof(blob));
        if (n == sizeof(ConfigBlob) && blobStructOk(blob)) {
            fromBackup = (i == 1);
            ok = true;
        }
    }
    preferences.end();
    return ok;
}

bool ConfigManager::persistVersioned(const Configuration& sys, const BMS_Config_t& bms,
                                     const Power_Config_t& power,
                                     ConfigPayload* prevOut, bool* hadPrev) {
    if (hadPrev) *hadPrev = false;
    NvsLock nlock(nvsMutex);
    if (!nlock.locked) {
        DBG.println(F("[ConfigMgr] persist: NVS lock timeout"));
        return false;
    }
    if (!preferences.begin("ups_config", false)) {
        DBG.println(F("[ConfigMgr] persist: NVS storage open failed"));
        return false;
    }
    bool ok = false;
    ConfigBlob* blob = (ConfigBlob*)malloc(sizeof(ConfigBlob));
    ConfigBlob* verify = (ConfigBlob*)malloc(sizeof(ConfigBlob));
    if (!blob || !verify) {
        DBG.println(F("[ConfigMgr] persist: buffer alloc failed"));
    } else {
        uint8_t active = preferences.getUChar(CFG_KEY_ACTIVE, 0xFF);
        bool activeKnown = (active == 0 || active == 1);
        uint32_t curSeq = 0;
        if (activeKnown) {
            memset(blob, 0, sizeof(ConfigBlob));
            size_t n = preferences.getBytes(active ? CFG_KEY_SLOT_B : CFG_KEY_SLOT_A, blob, sizeof(ConfigBlob));
            if (n == sizeof(ConfigBlob) && blobStructOk(*blob)) {
                curSeq = blob->header.seq;
                if (prevOut) *prevOut = blob->payload;
                if (hadPrev) *hadPrev = true;
            } else {
                activeKnown = false;
            }
        }
        memset(blob, 0, sizeof(ConfigBlob));
        blob->header.magic = CFG_BLOB_MAGIC;
        blob->header.fmt_version = CFG_BLOB_FMT_VER;
        blob->header.header_size = sizeof(ConfigBlobHeader);
        blob->header.seq = curSeq + 1;
        blob->header.payload_len = sizeof(ConfigPayload);
        memcpy(&blob->payload.sys, &sys, sizeof(Configuration));
        memcpy(&blob->payload.bms, &bms, sizeof(BMS_Config_t));
        memcpy(&blob->payload.power, &power, sizeof(Power_Config_t));
        blob->header.crc32 = crc32Calc((const uint8_t*)&blob->payload, sizeof(ConfigPayload));
        uint8_t target = activeKnown ? (uint8_t)(1 - active) : 0;
        size_t written = preferences.putBytes(target ? CFG_KEY_SLOT_B : CFG_KEY_SLOT_A, blob, sizeof(ConfigBlob));
        if (written == sizeof(ConfigBlob)) {
            memset(verify, 0, sizeof(ConfigBlob));
            size_t rd = preferences.getBytes(target ? CFG_KEY_SLOT_B : CFG_KEY_SLOT_A, verify, sizeof(ConfigBlob));
            if (rd == sizeof(ConfigBlob) && memcmp(blob, verify, sizeof(ConfigBlob)) == 0) {
                if (preferences.putUChar(CFG_KEY_ACTIVE, target) == sizeof(uint8_t) &&
                    preferences.getUChar(CFG_KEY_ACTIVE, 0xFF) == target) {
                    ok = true;
                    DBG.println(F("[ConfigMgr] Unified config snapshot persisted"));
                } else {
                    DBG.println(F("[ConfigMgr] persist: active marker switch failed"));
                }
            } else {
                DBG.println(F("[ConfigMgr] persist: readback verify mismatch"));
            }
        } else {
            DBG.println(F("[ConfigMgr] persist: slot write failed"));
        }
    }
    free(blob);
    free(verify);
    preferences.end();
    return ok;
}

void ConfigManager::setSetupPending() {
    NvsLock nlock(nvsMutex);
    if (!nlock.locked || !preferences.begin("ups_config", false)) {
        DBG.println(F("[ConfigMgr] setup flag write skipped - NVS unavailable"));
        return;
    }
    if (preferences.putUChar(CFG_KEY_SETUP, 1) != sizeof(uint8_t)) {
        DBG.println(F("[ConfigMgr] setup flag write failed"));
    }
    preferences.end();
}

void ConfigManager::clearSetupPending() {
    NvsLock nlock(nvsMutex);
    if (!nlock.locked || !preferences.begin("ups_config", false)) return;
    if (preferences.isKey(CFG_KEY_SETUP)) {
        preferences.remove(CFG_KEY_SETUP);
    }
    preferences.end();
}

bool ConfigManager::isSetupPending() {
    NvsLock nlock(nvsMutex);
    if (!nlock.locked || !preferences.begin("ups_config", true)) return true;
    bool pending = preferences.getUChar(CFG_KEY_SETUP, 0) != 0;
    preferences.end();
    return pending;
}

// =============================================================================
// Web 访问凭证管理（独立 NVS key 持久化）
// =============================================================================

bool ConfigManager::setWebCredentials(const char* username, const char* password) {
    CfgLock lock(configMutex);
    if (!lock.locked) return false;
    if (!username || !password) return false;

    size_t ulen = strlen(username);
    size_t plen = strlen(password);
    if (ulen < 1 || ulen > 32) {
        DBG.println(F("[ConfigMgr] Invalid web username length (1-32)"));
        return false;
    }
    if (plen < 8 || plen > 64) {
        DBG.println(F("[ConfigMgr] Invalid web password length (8-64)"));
        return false;
    }

    strlcpy(web_username_, username, sizeof(web_username_));
    strlcpy(web_password_, password, sizeof(web_password_));

    // 主存储为 SHA-256 摘要；明文 key 仅为旧固件降级兼容保留
    sha256Digest(password, web_pass_sha_);
    web_pass_sha_valid_ = true;

    NvsLock nlock(nvsMutex);
    bool ok = false;
    if (nlock.locked && preferences.begin("ups_config", false)) {
        ok = preferences.putBytes("web_user", web_username_, ulen) == ulen &&
             preferences.putBytes("web_pass", web_password_, plen) == plen &&
             preferences.putBytes("web_pass_sha", web_pass_sha_, sizeof(web_pass_sha_)) == sizeof(web_pass_sha_);
        preferences.end();
    }

    DBG.println(ok ? F("[ConfigMgr] Web credentials saved")
                   : F("[ConfigMgr] Failed to save web credentials"));
    return ok;
}

void ConfigManager::clearWebCredentials() {
    CfgLock lock(configMutex);
    if (!lock.locked) return;
    web_username_[0] = '\0';
    web_password_[0] = '\0';
    web_pass_sha_valid_ = false;
    NvsLock nlock(nvsMutex);
    if (nlock.locked && preferences.begin("ups_config", false)) {
        preferences.remove("web_user");
        preferences.remove("web_pass");
        preferences.remove("web_pass_sha");
        preferences.end();
    }
    DBG.println(F("[ConfigMgr] Web credentials cleared"));
}

void ConfigManager::onConfigChangeRequest(EventType type, void* param) {
    (void)type;
    if (!s_configManagerInstance || !param) return;
    const Configuration* requested = static_cast<const Configuration*>(param);
    ConfigManager* mgr = s_configManagerInstance;
    Configuration curSys;
    BMS_Config_t curBms;
    Power_Config_t curPow;
    mgr->snapshotConfigurations(curSys, curBms, curPow);
    Configuration merged = curSys;
    merged.hid_report_mode = requested->hid_report_mode;
    merged.buzzer_volume = requested->buzzer_volume;
    merged.led_brightness = requested->led_brightness;
    merged.xiaomi_sensor_enabled = requested->xiaomi_sensor_enabled;
    ConfigCommitResult result;
    if (!mgr->commitConfiguration(merged, curBms, curPow, result)) {
        DBG.println(F("[ConfigMgr] MQTT config change request rejected"));
    }
}

// =============================================================================
// Webhook 配置管理
// =============================================================================

static void webhookExtractFromDoc(JsonDocument& doc, WebhookConfig_t& config) {
    memset(&config, 0, sizeof(config));
    config.config_version = doc["config_version"] | (uint16_t)WH_CONFIG_VERSION;
    config.global_enabled = doc["global_enabled"] | false;

    JsonArray endpoints = doc["endpoints"].as<JsonArray>();
    uint8_t count = 0;
    for (JsonObject ep : endpoints) {
        if (count >= WH_MAX_ENDPOINTS) break;
        WebhookEndpoint_t& dest = config.endpoints[count];

        dest.enabled = ep["enabled"] | false;
        dest.verify_tls = ep["verify_tls"] | true;
        dest.method = ep["method"] | (uint8_t)WH_METHOD_POST;
        strlcpy(dest.name, ep["name"] | "", sizeof(dest.name));
        strlcpy(dest.url, ep["url"] | "", sizeof(dest.url));
        strlcpy(dest.auth_token, ep["auth_token"] | "", sizeof(dest.auth_token));
        strlcpy(dest.device_key, ep["device_key"] | "", sizeof(dest.device_key));
        strlcpy(dest.auth_header, ep["auth_header"] | "", sizeof(dest.auth_header));
        dest.cooldown_ms = ep["cooldown_ms"] | (uint32_t)WH_DEFAULT_COOLDOWN;
        strlcpy(dest.message_template, ep["message_template"] | "", sizeof(dest.message_template));

        JsonArray triggers = ep["triggers"].as<JsonArray>();
        uint8_t trigCount = 0;
        for (JsonObject t : triggers) {
            if (trigCount >= WH_MAX_TRIGGERS) break;
            WebhookTrigger_t& tDest = dest.triggers[trigCount];

            tDest.enabled = t["enabled"] | false;
            tDest.alert_level = t["alert_level"] | (uint8_t)0;
            tDest.condition.trigger_type = t["trigger_type"] | (uint8_t)0;
            tDest.condition.source = t["source"] | (uint8_t)0;
            tDest.condition.compare_op = t["compare_op"] | (uint8_t)0;
            tDest.condition.threshold = t["threshold"] | 0.0f;
            strlcpy(tDest.dedup_key, t["dedup_key"] | "", sizeof(tDest.dedup_key));
            strlcpy(tDest.title, t["title"] | "", sizeof(tDest.title));
            strlcpy(tDest.description, t["description"] | "", sizeof(tDest.description));
            tDest.fired = false;

            trigCount++;
        }
        dest.trigger_count = trigCount;

        count++;
    }
    config.endpoint_count = count;
}

static bool webhookParseFile(const char* path, DynamicJsonDocument& doc, WebhookConfig_t& config) {
    File f = SPIFFS.open(path, FILE_READ);
    if (!f) return false;
    f.setTimeout(10);
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        DBG.printf("[ConfigMgr] Webhook %s JSON parse failed: %s\n", path, err.c_str());
        return false;
    }
    webhookExtractFromDoc(doc, config);
    return true;
}

static size_t webhookFreeBytes() {
    return SPIFFS.totalBytes() - SPIFFS.usedBytes();
}

static bool webhookFileSize(const char* path, size_t* size) {
    File f = SPIFFS.open(path, FILE_READ);
    if (!f) return false;
    *size = f.size();
    f.close();
    return true;
}

static bool webhookCopyFile(const char* src, const char* dst) {
    File in = SPIFFS.open(src, FILE_READ);
    if (!in) return false;
    size_t total = in.size();
    File out = SPIFFS.open(dst, FILE_WRITE);
    if (!out) {
        in.close();
        return false;
    }
    uint8_t buf[256];
    bool ok = true;
    while (in.available() > 0) {
        int n = in.read(buf, sizeof(buf));
        if (n <= 0) {
            ok = false;
            break;
        }
        if (out.write(buf, n) != (size_t)n) {
            ok = false;
            break;
        }
    }
    out.close();
    in.close();
    size_t dstSize = 0;
    if (ok && (!webhookFileSize(dst, &dstSize) || dstSize != total)) ok = false;
    if (!ok) SPIFFS.remove(dst);
    return ok;
}

bool ConfigManager::loadWebhookConfig(WebhookConfig_t& config) {
    if (!esp_spiffs_mounted(nullptr)) {
        DBG.println(F("[ConfigMgr] SPIFFS not mounted, webhook config unavailable"));
        return false;
    }

    // 有界等待，避免 SPIFFS 锁被长期占用时卡死本任务
    if (g_spiffs_mutex && xSemaphoreTake(g_spiffs_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        DBG.println(F("[ConfigMgr] Webhook config: SPIFFS lock timeout"));
        return false;
    }

    DynamicJsonDocument doc(WH_JSON_DOC_SIZE);
    const char* candidates[3] = {WEBHOOK_CONFIG_PATH, WEBHOOK_BACKUP_PATH, WEBHOOK_TMP_PATH};
    bool ok = false;
    int chosen = -1;
    for (int i = 0; i < 3; i++) {
        if (!webhookParseFile(candidates[i], doc, config)) continue;
        if (!validateWebhookConfig(config)) {
            DBG.printf("[ConfigMgr] Webhook config %s validation failed\n", candidates[i]);
            continue;
        }
        ok = true;
        chosen = i;
        break;
    }

    if (ok && chosen > 0) {
        size_t rewrote = 0;
        size_t want = measureJson(doc);
        File mf = SPIFFS.open(WEBHOOK_CONFIG_PATH, FILE_WRITE);
        if (mf) {
            rewrote = serializeJson(doc, mf);
            mf.close();
        }
        if (rewrote == want) {
            if (chosen == 2) SPIFFS.remove(WEBHOOK_TMP_PATH);
        } else {
            SPIFFS.remove(WEBHOOK_CONFIG_PATH);
        }
        DBG.printf("[ConfigMgr] Webhook config recovered from %s, main rewritten: %u/%u bytes\n",
                   candidates[chosen], (unsigned)rewrote, (unsigned)want);
    }

    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);

    if (ok) DBG.printf("[ConfigMgr] Webhook config loaded from SPIFFS: %u endpoints\n", config.endpoint_count);
    return ok;
}

bool ConfigManager::saveWebhookConfig(const WebhookConfig_t& config) {
    if (!validateWebhookConfig(config)) {
        DBG.println(F("[ConfigMgr] Webhook config validation failed, not saving"));
        return false;
    }
    if (!esp_spiffs_mounted(nullptr)) {
        DBG.println(F("[ConfigMgr] SPIFFS not mounted, webhook config not saved"));
        return false;
    }

    DynamicJsonDocument doc(WH_JSON_DOC_SIZE);
    doc["config_version"] = config.config_version;
    doc["global_enabled"] = config.global_enabled;

    JsonArray endpoints = doc.createNestedArray("endpoints");
    for (uint8_t i = 0; i < config.endpoint_count && i < WH_MAX_ENDPOINTS; i++) {
        const WebhookEndpoint_t& ep = config.endpoints[i];
        JsonObject obj = endpoints.createNestedObject();

        obj["enabled"] = ep.enabled;
        obj["verify_tls"] = ep.verify_tls;
        obj["method"] = ep.method;
        obj["name"] = ep.name;
        obj["url"] = ep.url;
        obj["auth_token"] = ep.auth_token;
        obj["device_key"] = ep.device_key;
        obj["auth_header"] = ep.auth_header;
        obj["cooldown_ms"] = ep.cooldown_ms;
        obj["message_template"] = ep.message_template;

        JsonArray triggers = obj.createNestedArray("triggers");
        for (uint8_t j = 0; j < ep.trigger_count && j < WH_MAX_TRIGGERS; j++) {
            const WebhookTrigger_t& trig = ep.triggers[j];
            JsonObject tObj = triggers.createNestedObject();

            tObj["enabled"] = trig.enabled;
            tObj["alert_level"] = trig.alert_level;
            tObj["trigger_type"] = trig.condition.trigger_type;
            tObj["source"] = trig.condition.source;
            tObj["compare_op"] = trig.condition.compare_op;
            tObj["threshold"] = trig.condition.threshold;
            tObj["dedup_key"] = trig.dedup_key;
            tObj["title"] = trig.title;
            tObj["description"] = trig.description;
        }
    }

    if (doc.overflowed()) {
        DBG.println(F("[ConfigMgr] Webhook config JSON exceeds WH_JSON_DOC_SIZE, not saving"));
        return false;
    }
    size_t expected = measureJson(doc);
    if (expected == 0) {
        DBG.println(F("[ConfigMgr] Webhook config JSON measure failed, not saving"));
        return false;
    }

    size_t mainSize = 0;
    webhookFileSize(WEBHOOK_CONFIG_PATH, &mainSize);
    size_t need = expected + mainSize + WH_SPIFFS_SPACE_MARGIN;
    size_t freeBytes = webhookFreeBytes();
    if (freeBytes < need) {
        DBG.printf("[ConfigMgr] Webhook save aborted: SPIFFS free %u bytes, need %u\n",
                   (unsigned)freeBytes, (unsigned)need);
        return false;
    }

    WebhookConfig_t* verify = (WebhookConfig_t*)malloc(sizeof(WebhookConfig_t));
    if (!verify) {
        DBG.println(F("[ConfigMgr] Webhook save aborted: verify buffer alloc failed"));
        return false;
    }

    if (g_spiffs_mutex && xSemaphoreTake(g_spiffs_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        free(verify);
        DBG.println(F("[ConfigMgr] Webhook config save: SPIFFS lock timeout"));
        return false;
    }

    bool ok = false;
    do {
        File tf = SPIFFS.open(WEBHOOK_TMP_PATH, FILE_WRITE);
        if (!tf) {
            DBG.println(F("[ConfigMgr] Failed to open webhook tmp file"));
            break;
        }
        size_t wrote = serializeJson(doc, tf);
        tf.close();
        if (wrote != expected) {
            SPIFFS.remove(WEBHOOK_TMP_PATH);
            DBG.printf("[ConfigMgr] Webhook tmp write incomplete: %u/%u bytes\n",
                       (unsigned)wrote, (unsigned)expected);
            break;
        }

        doc.clear();
        if (!webhookParseFile(WEBHOOK_TMP_PATH, doc, *verify) || !validateWebhookConfig(*verify)) {
            SPIFFS.remove(WEBHOOK_TMP_PATH);
            DBG.println(F("[ConfigMgr] Webhook tmp round-trip verification failed"));
            break;
        }
        doc.clear();

        bool hadMain = webhookFileSize(WEBHOOK_CONFIG_PATH, &mainSize);
        if (hadMain) {
            freeBytes = webhookFreeBytes();
            if (freeBytes < mainSize + WH_SPIFFS_SPACE_MARGIN) {
                SPIFFS.remove(WEBHOOK_TMP_PATH);
                DBG.println(F("[ConfigMgr] Webhook save aborted: no space for backup"));
                break;
            }
            SPIFFS.remove(WEBHOOK_BACKUP_PATH);
            if (!webhookCopyFile(WEBHOOK_CONFIG_PATH, WEBHOOK_BACKUP_PATH)) {
                SPIFFS.remove(WEBHOOK_TMP_PATH);
                DBG.println(F("[ConfigMgr] Webhook backup failed, old config kept"));
                break;
            }
            if (!SPIFFS.remove(WEBHOOK_CONFIG_PATH)) {
                DBG.println(F("[ConfigMgr] Webhook remove old main failed"));
                break;
            }
        }

        if (SPIFFS.rename(WEBHOOK_TMP_PATH, WEBHOOK_CONFIG_PATH)) {
            ok = true;
            break;
        }

        DBG.println(F("[ConfigMgr] Webhook rename failed, committing via copy"));
        if (webhookCopyFile(WEBHOOK_TMP_PATH, WEBHOOK_CONFIG_PATH)) {
            SPIFFS.remove(WEBHOOK_TMP_PATH);
            ok = true;
        } else {
            SPIFFS.remove(WEBHOOK_CONFIG_PATH);
            DBG.println(F("[ConfigMgr] Webhook commit failed, backup keeps last good config"));
        }
    } while (0);

    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
    free(verify);

    DBG.println(ok ? F("[ConfigMgr] Webhook config saved to SPIFFS")
                   : F("[ConfigMgr] Failed to save webhook config to SPIFFS"));
    return ok;
}

void ConfigManager::loadWebhookDefaults(WebhookConfig_t& config) {
    memset(&config, 0, sizeof(WebhookConfig_t));
    config.config_version = WH_CONFIG_VERSION;
    config.global_enabled = false;

    // 初始化每个端点的默认值
    for (int i = 0; i < WH_MAX_ENDPOINTS; i++) {
        config.endpoints[i].cooldown_ms = WH_DEFAULT_COOLDOWN;
        config.endpoints[i].verify_tls = true;   // 默认开启证书校验
        config.endpoints[i].method = WH_METHOD_POST; // 默认 POST
        config.endpoints[i].trigger_count = 0;
    }

    // 预置端点 0 "标准告警"（默认禁用、URL 空，用户填 URL + 启用即可；不主动外发数据）
    // 注：3 个推荐预置均非电压类，cell_count/chemistry 仅透传（applyPreset 内仅电压类才会解析）
    WebhookEndpoint_t& ep = config.endpoints[0];
    strlcpy(ep.name, "standard", sizeof(ep.name));
    ep.trigger_count = 3;
    applyPreset(ep.triggers[0], WH_P_AC_OFF,    bmsConfig.cell_count, bmsConfig.chemistry);
    applyPreset(ep.triggers[1], WH_P_BMS_FAULT, bmsConfig.cell_count, bmsConfig.chemistry);
    applyPreset(ep.triggers[2], WH_P_SOC_LOW,   bmsConfig.cell_count, bmsConfig.chemistry);
    config.endpoint_count = 1;
}

bool ConfigManager::validateWebhookConfig(const WebhookConfig_t& config, char* reason) {
    #define WH_FAIL(id, ...) do { if (reason) snprintf(reason, 64, I18n::get(id), ##__VA_ARGS__); } while(0)

    if (config.config_version != WH_CONFIG_VERSION) { WH_FAIL(STR_WH_V_VERSION); return false; }
    if (config.endpoint_count > WH_MAX_ENDPOINTS) { WH_FAIL(STR_WH_V_ENDPOINT_COUNT); return false; }

    for (uint8_t i = 0; i < config.endpoint_count; i++) {
        const WebhookEndpoint_t& ep = config.endpoints[i];

        // URL 非空检查 (启用的端点)
        if (ep.enabled && ep.url[0] == '\0') { WH_FAIL(STR_WH_V_URL_EMPTY, i + 1); return false; }

        // URL scheme 检查：漏写前缀会静默发送失败，保存时就拦截
        if (ep.enabled && ep.url[0] != '\0' &&
            strncmp(ep.url, "http://", 7) != 0 &&
            strncmp(ep.url, "https://", 8) != 0) { WH_FAIL(STR_WH_V_URL_SCHEME, i + 1); return false; }

        // 请求方式检查
        if (ep.method > WH_METHOD_GET) { WH_FAIL(STR_WH_V_METHOD, i + 1); return false; }

        // 冷却时间下限 10 秒
        if (ep.cooldown_ms < 10000) { WH_FAIL(STR_WH_V_COOLDOWN, i + 1); return false; }

        // 触发器数量检查
        if (ep.trigger_count > WH_MAX_TRIGGERS) { WH_FAIL(STR_WH_V_TRIGGER_COUNT, i + 1); return false; }

        for (uint8_t j = 0; j < ep.trigger_count; j++) {
            const WebhookTrigger_t& trig = ep.triggers[j];

            // 触发器类型检查
            if (trig.condition.trigger_type > WH_TRIGGER_STATE) { WH_FAIL(STR_WH_V_TRIGGER_TYPE, i + 1); return false; }

            // 比较运算符检查
            if (trig.condition.compare_op > WH_CMP_NE) { WH_FAIL(STR_WH_V_CMP_OP, i + 1); return false; }

            // 交叉校验: 值触发只能用 GT/LT，状态触发只能用 EQ/CHANGE/NE
            if (trig.condition.trigger_type == WH_TRIGGER_VALUE) {
                if (trig.condition.compare_op != WH_CMP_GT &&
                    trig.condition.compare_op != WH_CMP_LT) { WH_FAIL(STR_WH_V_VALUE_OP, i + 1); return false; }
            } else {
                if (trig.condition.compare_op != WH_CMP_EQ &&
                    trig.condition.compare_op != WH_CMP_CHANGE &&
                    trig.condition.compare_op != WH_CMP_NE) { WH_FAIL(STR_WH_V_STATE_OP, i + 1); return false; }
            }

            // 值源/状态源范围检查
            if (trig.condition.trigger_type == WH_TRIGGER_VALUE &&
                trig.condition.source >= WH_VALUE_SOURCE_MAX) { WH_FAIL(STR_WH_V_SOURCE_VALUE, i + 1); return false; }
            if (trig.condition.trigger_type == WH_TRIGGER_STATE &&
                trig.condition.source >= WH_STATE_SOURCE_MAX) { WH_FAIL(STR_WH_V_SOURCE_STATE, i + 1); return false; }

            // 告警级别检查
            if (trig.alert_level > WH_LEVEL_CRITICAL) { WH_FAIL(STR_WH_V_LEVEL, i + 1); return false; }
        }
    }

    #undef WH_FAIL
    return true;
}
