#include "fake.h"
#include "config_manager.h"
#include "event_bus.h"
#include "i18n.h"
#include <fstream>
#include <filesystem>
#include <cerrno>
#include <thread>
#include <zlib.h>

SemaphoreHandle_t g_spiffs_mutex = nullptr;
constexpr char primary[] = "spiffs/webhook_cfg.json";
constexpr char backup[] = "spiffs/webhook_cfg.json.bak";
constexpr char staging[] = "spiffs/webhook_cfg.json.tmp";
static std::string renameFailure;
extern "C" int __real_rename(const char*, const char*);
extern "C" int __wrap_rename(const char* from, const char* to) {
    if (renameFailure == from) {
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
}
void I18n::loadLanguage() {}
const char* I18n::get(StrId) { return "test"; }
const ChemistryLimits& getChemistryLimits(BatteryChemistry_t chem) {
    static ChemistryLimits limits[2]{
        {2500,4500,4000,4500,4000,4300,2500,3500,2800,3300,4210,4180,3000,3050,4150,3700,1000,"NCM"},
        {2000,4000,3500,3800,3400,3600,2000,2900,2300,3000,3650,3550,2500,2800,3600,3200,2000,"LiFePO4"}
    };
    return limits[chem];
}
BMS_Config_t BMS::getDefaultConfig(uint8_t cells, BatteryChemistry_t chem) {
    return {2, cells, chem, 2000, 4210, 3000, 4180, 3050, 2000, 12000, 20000, 65, true, 20};
}
Power_Config_t PowerManagement::getDefaultConfig() {
    Power_Config_t power{};
    power.max_charge_current = 500;
    power.max_discharge_current = 10000;
    power.over_current_threshold = 8064;
    power.charge_soc_start = 40;
    power.charge_soc_stop = 80;
    power.discharge_soc_stop = 5;
    power.over_temp_threshold = 75;
    power.charge_temp_low_limit = 5;
    power.charge_temp_high_limit = 55;
    return power;
}
static int events;
int main() {
    ConfigManager m;
    m.begin();
    EventBus::getInstance().subscribe(EVT_CONFIG_SYSTEM_CHANGED, [](EventType, void*) { ++events; });
    assert(m.loadConfiguration() && m.isConfigMode());
    Configuration s;
    BMS_Config_t b;
    Power_Config_t p;
    m.snapshotConfigurations(s, b, p);
    assert(p.charge_voltage_limit == 12450 && strlen(s.identifier) == 4);
    ConfigCommitResult r;
    fail = "cfg_setup";
    assert(!m.commitConfiguration(s, b, p, r) && r.persistence_failed && m.isConfigMode());
    fail.clear();
    assert(m.commitConfiguration(s, b, p, r) && !m.isConfigMode());
    auto& first = db.at("cfg_b");
    assert(first.size() == 548);
    uint32_t header[5];
    memcpy(header, first.data(), sizeof(header));
    assert(header[0] == 0x55505343 && header[1] == 0x00140001 && header[2] == 2 && header[3] == 528);
    assert(header[4] == crc32(0, first.data() + 20, 528));
    s.led_brightness = 55;
    strcpy(s.wifi_ssid, "test");
    for (auto key : {"cfg_stage", "cfg_a", "cfg_act"}) {
        fail = key;
        assert(!m.commitConfiguration(s, b, p, r) && r.persistence_failed && !events);
        fail.clear();
        assert(!m.loadConfiguration() && m.getSystemConfig()->led_brightness == 30);
    }
    auto good = db;
    db["cfg_b"].back() ^= 1;
    auto broken = db;
    assert(m.loadConfiguration() && m.getSystemConfig()->led_brightness == 30);
    assert(!m.saveConfiguration() && db == broken);
    db = good;
    assert(!m.loadConfiguration());
    assert(m.commitConfiguration(s, b, p, r) && events == 1 && r.network_reconnect_required);
    db["cfg_a"].back() ^= 1;
    assert(!m.loadConfiguration() && m.getSystemConfig()->led_brightness == 30);
    assert(m.updateSystemConfig(s) && db["cfg_act"][0] == 0);
    p.charge_voltage_limit = 12601;
    assert(!m.commitConfiguration(s, b, p, r) && !r.persistence_failed);
    p.charge_voltage_limit = 12600;
    p.charging_window_count = 1;
    p.charging_windows[0] = {1, 22, 4};
    assert(m.updatePowerConfig(p));
    p.charging_windows[0].day_mask = 0;
    assert(!m.updatePowerConfig(p));
    s.use_static_ip = true;
    strcpy(s.static_ip, "1..3.4");
    assert(!m.updateSystemConfig(s));
    m.snapshotConfigurations(s, b, p);
    auto sys = s;
    sys.buzzer_volume = 12;
    auto power = p;
    power.max_charge_current = 750;
    std::thread a([&] { assert(m.updateSystemConfig(sys)); });
    std::thread d([&] { assert(m.updatePowerConfig(power)); });
    a.join();
    d.join();
    assert(!m.loadConfiguration() && m.getSystemConfig()->buzzer_volume == 12 && m.getPowerConfig()->max_charge_current == 750);
    m.snapshotConfigurations(s, b, p);
    s.xiaomi_sensor_enabled = !s.xiaomi_sensor_enabled;
    assert(m.commitConfiguration(s, b, p, r) && r.system_io_changed && r.restart_required && !r.applied_immediately);
    assert(!r.mqtt_changed && !r.chemistry_changed);
    SystemConfigPatch patch{1,{47,0,0}};
    EventBus::getInstance().publish(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, &patch);
    assert(m.getSystemConfig()->led_brightness == 47 && m.getSystemConfig()->buzzer_volume == 12);
    assert(m.getSystemConfig()->xiaomi_sensor_enabled == s.xiaomi_sensor_enabled);
    db.clear();
    nvs_set_blob(1, "sys_config", &s, sizeof(s));
    nvs_set_blob(1, "power_config", &p, sizeof(p));
    nvs_set_blob(1, "bms_config", &b, sizeof(b));
    db["bms_config"][0] = 4;
    db["bms_config"][3] = 255;
    assert(!m.loadConfiguration() && m.getBMSConfig()->cell_count == 4 && m.getBMSConfig()->chemistry == CHEM_NCM);
    assert(db.count("bms_config") && db.count("cfg_a"));
    db.erase("cfg_a");
    db.erase("power_config");
    b.chemistry = CHEM_LFP;
    b.cell_ov_threshold = 3650;
    b.cell_ov_recover = 3550;
    b.cell_uv_threshold = 2500;
    b.cell_uv_recover = 2800;
    nvs_set_blob(1, "bms_cfg2", &b, sizeof(b));
    assert(m.loadConfiguration() && m.getPowerConfig()->charge_voltage_limit == 10800);
    assert(m.loadConfiguration() && m.getBMSConfig()->chemistry == CHEM_LFP);
    assert(m.setWebCredentials("user", "password"));
    assert(!db.count("web_pass") && !plaintextWrites && !*m.getWebPassword());
    assert(m.loadConfiguration() && m.hasWebCredentials() && m.hasWebPasswordHash());
    uint8_t expected[32];
    ConfigManager::sha256Digest("password", expected);
    assert(!memcmp(m.getWebPasswordHash(), expected, 32));
    auto clean = db;
    for (auto key : {"web_user", "web_pass_sha"}) {
        db.erase(key);
        auto partial = db;
        ConfigManager reboot;
        assert(reboot.loadConfiguration() && reboot.hasWebCredentials() && !reboot.hasWebPasswordHash());
        assert(!reboot.setWebCredentials("other", "password2") && db == partial);
        db = clean;
    }
    for (auto key : {"web_undo", "web_pass", "web_pass_sha", "web_user", "cfg_act", "cfg_a"}) {
        failRead = key;
        ConfigManager reboot;
        assert(reboot.loadConfiguration() && reboot.hasWebCredentials() && !reboot.hasWebPasswordHash());
        failRead.clear();
        assert(!reboot.setWebCredentials("other", "password2") && !reboot.saveConfiguration() && db == clean);
    }
    for (auto size : {31, 32, 33}) {
        db["web_pass_sha"].assign(size, 0);
        auto invalid = db;
        assert(m.loadConfiguration() && !m.hasWebPasswordHash() && m.hasWebCredentials());
        assert(!m.setWebCredentials("other", "password2") && db == invalid);
    }
    db = clean;
    db["web_pass"] = {'p','a','s','s','w','o','r','d'};
    db.erase("web_pass_sha");
    fail = "web_pass_sha";
    assert(m.loadConfiguration() && db.count("web_pass") && !m.hasWebPasswordHash());
    fail.clear();
    corruptHashReadback = true;
    assert(m.loadConfiguration() && db.count("web_pass") && !m.hasWebPasswordHash());
    corruptHashReadback = false;
    db["web_pass_sha"][0] ^= 1;
    assert(m.loadConfiguration() && db.count("web_pass") && !m.hasWebPasswordHash());
    db["web_pass_sha"][0] ^= 1;
    assert(m.loadConfiguration() && m.hasWebPasswordHash() && db["web_pass_sha"].size() == 32);
    assert(!db.count("web_pass") && !memcmp(m.getWebPasswordHash(), expected, 32));
    fail = "web_pass_sha";
    assert(!m.setWebCredentials("new", "password2") && !strcmp(m.getWebUsername(), "user"));
    assert(db.count("web_undo") && !plaintextWrites);
    for (size_t i = 32; i < 96; ++i) assert(db["web_undo"][i] == 0);
    fail.clear();
    assert(m.loadConfiguration() && !strcmp(m.getWebUsername(), "user") && !db.count("web_undo"));
    assert(!memcmp(m.getWebPasswordHash(), expected, 32) && !db.count("web_pass"));
    m.clearWebCredentials();
    assert(!m.hasWebCredentials() && !db.count("web_user") && !db.count("web_pass_sha"));
    assert(m.setWebCredentials("user", "password") && !plaintextWrites);
    m.resetConfiguration();
    assert(m.loadConfiguration() && !m.hasWebCredentials() && !db.count("bms_config"));
    WebhookConfig_t cfg{}, loaded{};
    m.loadWebhookDefaults(cfg);
    renameFailure = staging;
    assert(!m.saveWebhookConfig(cfg) && !m.loadWebhookConfig(loaded));
    renameFailure.clear();
    assert(!cfg.global_enabled && cfg.endpoints[0].trigger_count == 3 && m.saveWebhookConfig(cfg));
    auto& ep = cfg.endpoints[0];
    ep.enabled = true;
    assert(!m.validateWebhookConfig(cfg));
    strcpy(ep.url, "https://example.com");
    ep.triggers[0].fired = true;
    assert(m.saveWebhookConfig(cfg) && m.loadWebhookConfig(loaded));
    assert(loaded.endpoints[0].enabled && !loaded.endpoints[0].triggers[0].fired);
    assert(mountChecks && infoChecks);
    std::ofstream(primary) << "{";
    renameFailure = backup;
    assert(m.loadWebhookConfig(loaded) && !loaded.endpoints[0].enabled);
    assert(std::filesystem::exists(backup) && !std::filesystem::exists(primary));
    renameFailure.clear();
    assert(m.loadWebhookConfig(loaded) && !loaded.endpoints[0].enabled);
    assert(std::filesystem::exists(primary));
    renameFailure = primary;
    assert(!m.saveWebhookConfig(cfg) && std::filesystem::exists(primary) && std::filesystem::exists(staging));
    assert(m.loadWebhookConfig(loaded) && !loaded.endpoints[0].enabled);
    renameFailure = staging;
    assert(!m.saveWebhookConfig(cfg) && std::filesystem::exists(backup) && std::filesystem::exists(staging));
    assert(!std::filesystem::exists(primary));
    renameFailure.clear();
    assert(m.loadWebhookConfig(loaded) && !loaded.endpoints[0].enabled);
    assert(m.saveWebhookConfig(cfg));
    std::filesystem::copy_file(primary, staging);
    mounted = false;
    assert(!m.loadWebhookConfig(loaded) && !m.saveWebhookConfig(cfg));
    m.resetConfiguration();
    assert(db.count("cfg_reset"));
    mounted = true;
    assert(!m.loadWebhookConfig(loaded));
    assert(m.loadConfiguration() && !db.count("cfg_reset") && !m.hasWebCredentials());
    for (auto path : {primary, backup, staging}) assert(!std::filesystem::exists(path));
    assert(!m.loadWebhookConfig(loaded));
    puts("config tests passed");
}
