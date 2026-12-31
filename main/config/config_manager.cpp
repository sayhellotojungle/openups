#include "config_manager.h"
#include "battery_chemistry.h"
#include "event_bus.h"
#include "i18n.h"
#include "esp_random.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include <cmath>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>

namespace {
ConfigManager* instance;
constexpr char tag[] = "config";
constexpr const char* slots[] = {"cfg_a", "cfg_b"};
using Lock = std::lock_guard<std::recursive_mutex>;

struct Nvs {
    nvs_handle_t h{};
    bool open = nvs_open("ups_config", NVS_READWRITE, &h) == ESP_OK;
    bool failed = !open;
    ~Nvs() { if (open) nvs_close(h); }

    bool check(esp_err_t err) {
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) failed = true;
        return err == ESP_OK;
    }
    size_t read(const char* key, void* dst, size_t size) {
        if (failed || !check(nvs_get_blob(h, key, dst, &size))) return 0;
        if (!size) failed = true;
        return size;
    }
    template<class T> bool get(const char* key, T& dst) {
        return read(key, &dst, sizeof(dst)) == sizeof(dst);
    }
    uint8_t byte(const char* key, uint8_t fallback) {
        uint8_t value;
        return !failed && check(nvs_get_u8(h, key, &value)) ? value : fallback;
    }
    bool erase(const char* key) {
        if (!open) return false;
        auto e = nvs_erase_key(h, key);
        return e == ESP_ERR_NVS_NOT_FOUND || (e == ESP_OK && nvs_commit(h) == ESP_OK);
    }
    bool write(const char* key, const void* src, size_t size) {
        return size ? open && nvs_set_blob(h, key, src, size) == ESP_OK && nvs_commit(h) == ESP_OK : erase(key);
    }
    bool mark(const char* key, uint8_t value) {
        return open && nvs_set_u8(h, key, value) == ESP_OK && nvs_commit(h) == ESP_OK;
    }
};

template<size_t N> bool terminated(const char (&s)[N]) { return std::memchr(s, 0, N); }
bool validBool(const bool& b) { return *reinterpret_cast<const unsigned char*>(&b) <= 1; }
bool ip(const char* p) {
    for (int part = 0; part < 4; ++part) {
        int n = 0, digits = 0;
        while (*p >= '0' && *p <= '9') {
            if (++digits > 3) return false;
            n = n * 10 + *p++ - '0';
        }
        if (!digits || n > 255 || *p++ != (part == 3 ? '\0' : '.')) return false;
    }
    return true;
}
bool valid(const Configuration& s) {
    for (int i = 0; i < 4; ++i) {
        char c = s.identifier[i];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z')) return false;
    }
    return !s.identifier[4] && terminated(s.wifi_ssid) && terminated(s.wifi_pass) &&
        terminated(s.static_ip) && terminated(s.static_gateway) && terminated(s.static_subnet) &&
        terminated(s.static_dns) && terminated(s.ntp_server) && terminated(s.mqtt_broker) &&
        terminated(s.mqtt_username) && terminated(s.mqtt_password) && validBool(s.use_static_ip) &&
        validBool(s.buzzer_enabled) && validBool(s.hid_enabled) && validBool(s.xiaomi_sensor_enabled) &&
        s.led_brightness <= 100 && s.buzzer_volume <= 100 && s.hid_report_mode <= 2 &&
        (!s.use_static_ip || (ip(s.static_ip) && ip(s.static_gateway) && ip(s.static_subnet) && ip(s.static_dns)));
}
bool valid(const BMS_Config_t& b) {
    if (b.config_version != BMS_CONFIG_VERSION || b.cell_count < 3 || b.cell_count > 5 ||
        (b.chemistry != CHEM_NCM && b.chemistry != CHEM_LFP)) return false;
    const auto& lim = getChemistryLimits(static_cast<BatteryChemistry_t>(b.chemistry));
    return b.nominal_capacity_mAh > 0 && b.nominal_capacity_mAh <= 50000 &&
        b.cell_ov_threshold >= lim.ov_range_min_mV && b.cell_ov_threshold <= lim.ov_range_max_mV &&
        b.cell_ov_recover >= lim.ov_rec_min_mV && b.cell_ov_recover <= lim.ov_rec_max_mV &&
        b.cell_uv_threshold >= lim.uv_range_min_mV && b.cell_uv_threshold <= lim.uv_range_max_mV &&
        b.cell_uv_recover >= lim.uv_rec_min_mV && b.cell_uv_recover <= lim.uv_rec_max_mV &&
        b.cell_uv_threshold < b.cell_uv_recover && b.cell_uv_recover < b.cell_ov_recover &&
        b.cell_ov_recover < b.cell_ov_threshold &&
        b.max_charge_current > 0 && b.max_charge_current <= 10000 &&
        b.max_discharge_current > 0 && b.max_discharge_current <= 20000 &&
        b.short_circuit_threshold > b.max_discharge_current && b.short_circuit_threshold <= 30000 &&
        b.temp_overheat_threshold >= 50 && b.temp_overheat_threshold <= 80 &&
        validBool(b.balancing_enabled) && b.balancing_voltage_diff >= 5 && b.balancing_voltage_diff <= 100;
}
bool valid(const Power_Config_t& p) {
    if (!validBool(p.enable_hybrid_boost) || p.charging_window_count > 5 ||
        p.max_charge_current < 64 || p.max_charge_current > 10000 ||
        !p.max_discharge_current || p.max_discharge_current > 20000 ||
        !p.over_current_threshold || p.over_current_threshold > 20000 ||
        p.charge_voltage_limit < 10000 || p.charge_voltage_limit > 18250) return false;
    if (!(p.charge_soc_start >= 0 && p.charge_soc_start <= 90 &&
          p.charge_soc_stop >= 50 && p.charge_soc_stop <= 100 && p.charge_soc_start < p.charge_soc_stop &&
          p.discharge_soc_stop >= 0 && p.discharge_soc_stop <= 30)) return false;
    if (!(p.charge_temp_low_limit >= -20 && p.charge_temp_low_limit <= 10 &&
          p.charge_temp_high_limit >= 30 && p.charge_temp_high_limit <= 60 &&
          p.over_temp_threshold >= 40 && p.over_temp_threshold <= 100 &&
          p.charge_temp_high_limit < p.over_temp_threshold)) return false;
    for (unsigned i = 0; i < p.charging_window_count; ++i) {
        auto& w = p.charging_windows[i];
        if (!(w.day_mask & 127) || w.start_hour > 23 || w.end_hour > 24) return false;
    }
    return true;
}
uint16_t voltage(const BMS_Config_t& b) {
    return std::min<int>(18250,b.cell_count * getChemistryLimits(static_cast<BatteryChemistry_t>(b.chemistry)).recommended_charge_cell_mV);
}
struct Header {
    uint32_t magic;
    uint16_t version, size;
    uint32_t seq, length, crc;
};
template<class T> struct Blob { Header header; T payload; };
static_assert(sizeof(Configuration) == 422 && offsetof(Configuration, mqtt_port) == 290);
static_assert(sizeof(BMS_Config_t) == 36 && offsetof(BMS_Config_t, nominal_capacity_mAh) == 4);
static_assert(sizeof(Power_Config_t) == 68 && offsetof(Power_Config_t, charging_windows) == 48);
static_assert(sizeof(Header) == 20);
template<class T> uint32_t crc(const T& value) {
    uint32_t sum = 0xffffffffu;
    auto p = reinterpret_cast<const uint8_t*>(&value);
    for (size_t i = 0; i < sizeof(value); ++i) {
        sum ^= p[i];
        for (int j = 0; j < 8; ++j) sum = (sum >> 1) ^ ((sum & 1) ? 0xedb88320u : 0);
    }
    return ~sum;
}
template<class T> int selectSlot(Nvs& n, Blob<T>& blob, bool* found = nullptr) {
    int first = n.byte("cfg_act", 0) == 1;
    int staging = n.byte("cfg_stage", 255);
    for (int slot : {first, 1 - first}) {
        if (slot == staging && n.byte("cfg_act", 255) != slot) continue;
        size_t len = n.read(slots[slot], &blob, sizeof(blob));
        if (len && found) *found = true;
        if (len != sizeof(blob)) continue;
        const auto& h = blob.header;
        auto& p = blob.payload;
        if (h.magic == 0x55505343 && h.version == 1 && h.size == sizeof(Header) &&
            h.length == sizeof(p) && h.crc == crc(p) && valid(p.sys) && valid(p.bms) && valid(p.power)) return slot;
    }
    return -1;
}

struct WebKeys {
    char user[32], pass[64];
    uint8_t sha[32], ulen, plen, slen;
    bool normalize() {
        if (!ulen && !plen && !slen) return true;
        if (!ulen || ulen > sizeof(user) || memchr(user, 0, ulen) || plen > sizeof(pass)) return false;
        if (plen) {
            uint8_t computed[32];
            if (memchr(pass, 0, plen) ||
                mbedtls_sha256(reinterpret_cast<const unsigned char*>(pass), plen, computed, 0)) return false;
            if (slen && (slen != sizeof(sha) || memcmp(computed, sha, sizeof(sha)))) return false;
            memcpy(sha, computed, sizeof(sha));
            slen = sizeof(sha);
        }
        uint8_t any = 0;
        for (auto byte : sha) any |= byte;
        return slen == sizeof(sha) && any;
    }
    bool load(Nvs& n) {
        ulen = n.read("web_user", user, sizeof(user));
        plen = n.read("web_pass", pass, sizeof(pass));
        slen = n.read("web_pass_sha", sha, sizeof(sha));
        bool migrate = plen && !slen;
        if (n.failed || !normalize()) return false;
        if (plen) {
            if (migrate && !n.write("web_pass_sha", sha, sizeof(sha))) return false;
            uint8_t check[32];
            if (!n.get("web_pass_sha", check) || memcmp(check, sha, sizeof(check)) || !n.erase("web_pass")) return false;
            mbedtls_platform_zeroize(pass, sizeof(pass));
            plen = 0;
        }
        return true;
    }
    bool save(Nvs& n) const {
        uint8_t check[32]{};
        return n.write("web_user", user, ulen) && n.write("web_pass_sha", sha, slen) &&
            (!slen || (n.get("web_pass_sha", check) && !memcmp(check, sha, sizeof(check)))) && n.erase("web_pass");
    }
};
static_assert(sizeof(WebKeys) == 131);
struct WipeLegacy {
    WebKeys& keys;
    ~WipeLegacy() { mbedtls_platform_zeroize(keys.pass, sizeof(keys.pass)); }
};
bool recoverWeb(Nvs& n) {
    WebKeys previous{};
    WipeLegacy wipe{previous};
    size_t count = n.read("web_undo", &previous, sizeof(previous));
    return !n.failed && (!count || (count == sizeof(previous) && previous.normalize() && previous.save(n) && n.erase("web_undo")));
}
}

ConfigManager::ConfigManager() {
    defaults(current);
    committed = current;
}

void ConfigManager::begin() {
    instance = this;
    EventBus::getInstance().subscribe(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, onConfigChangeRequest);
}

void ConfigManager::defaults(Payload& p) {
    p = {};
    auto& s = p.sys;
    for (int i = 0; i < 4; ++i) s.identifier[i] = "0123456789abcdefghijklmnopqrstuvwxyz"[esp_random() % 36];
    s.buzzer_enabled = true;
    s.buzzer_volume = 100;
    s.led_brightness = 30;
    s.hid_enabled = true;
    s.hid_report_mode = 2;
    strcpy(s.static_ip, "192.168.1.100");
    strcpy(s.static_gateway, "192.168.1.1");
    strcpy(s.static_subnet, "255.255.255.0");
    strcpy(s.static_dns, "8.8.8.8");
    strcpy(s.ntp_server, "ntp.aliyun.com");
    p.bms = BMS::getDefaultConfig(3, CHEM_NCM);
    p.power = PowerManagement::getDefaultConfig();
    p.power.charge_voltage_limit = voltage(p.bms);
}

bool ConfigManager::validateCrossConfig(const BMS_Config_t& b, const Power_Config_t& p, bool strict) {
    if (p.max_charge_current > b.max_charge_current) return !strict;
    if (b.cell_ov_threshold > 10 && p.charge_voltage_limit <= b.cell_count * (b.cell_ov_threshold - 10u)) return true;
    ESP_LOGW(tag, "Charge voltage exceeds cells * (OV - 10 mV)");
    return !strict;
}

bool ConfigManager::persist(const Payload& p, bool pending) {
    static_assert(sizeof(Blob<Payload>) == 548);
    Nvs n;
    auto blob = std::unique_ptr<Blob<Payload>>(new(std::nothrow) Blob<Payload>{});
    auto check = std::unique_ptr<Blob<Payload>>(new(std::nothrow) Blob<Payload>{});
    if (!blob || !check) return false;
    int active = selectSlot(n, *check);
    if (n.failed) return false;
    if (active >= 0 && n.byte("cfg_act", 255) != active && (n.failed || !n.mark("cfg_act", active))) return false;
    int next = active == 0 ? 1 : 0;
    memcpy(&blob->payload, &p, sizeof(p));
    blob->header = {0x55505343, 1, sizeof(Header), active < 0 ? 1u : check->header.seq + 1u, sizeof(p), crc(p)};
    if (pending && !n.mark("cfg_setup", 1)) return false;
    if (active < 0 && n.byte("cfg_act", 255) == next && !n.erase("cfg_act")) return false;
    if (n.failed || !n.mark("cfg_stage", next)) return false;
    if (nvs_set_blob(n.h, slots[next], blob.get(), sizeof(*blob)) != ESP_OK) {
        n.erase("cfg_stage");
        return false;
    }
    if (nvs_commit(n.h) != ESP_OK || !n.get(slots[next], *check) ||
        memcmp(blob.get(), check.get(), sizeof(*blob)) || !n.mark("cfg_act", next) ||
        n.byte("cfg_act", 255) != next || (!pending && !n.erase("cfg_setup"))) {
        if (active >= 0) n.mark("cfg_act", active);
        else n.erase("cfg_act");
        if (n.erase(slots[next])) n.erase("cfg_stage");
        return false;
    }
    n.erase("cfg_stage");
    return true;
}

bool ConfigManager::loadConfiguration(bool forceReset) {
    Lock lock(mutex);
    I18n::loadLanguage();
    Nvs n;
    if (publishing) return setup.load();
    storageBlocked = true;
    credentials = {};
    if (forceReset || n.byte("cfg_reset", 0)) {
        resetPending = true;
        if (n.failed || !n.mark("cfg_reset", 1)) return setup = true;
        setup = true;
        Payload fresh{};
        defaults(fresh);
        if (!clearWebhookFiles() || !persist(fresh, true) || !n.erase("web_undo") || !WebKeys{}.save(n)) return true;
        committed = current = fresh;
        persisted = true;
        auto active = n.byte("cfg_act", 255);
        if (active > 1 || !n.erase(slots[1 - active])) return true;
        for (auto key : {"sys_config", "bms_config", "bms_cfg2", "power_config"}) if (!n.erase(key)) return true;
        if (!n.erase("cfg_reset")) return true;
        resetPending = false;
        storageBlocked = false;
        return true;
    }
    WebKeys web{};
    WipeLegacy wipe{web};
    if (!recoverWeb(n) || !web.load(n)) return setup = true;
    Blob<Payload> blob{};
    bool found = false;
    int active = selectSlot(n, blob, &found);
    bool pending = n.byte("cfg_setup", 0) != 0;
    if (n.failed || (active < 0 && found)) return setup = true;
    Payload& p = blob.payload;
    if (active < 0) {
        Payload fallback{};
        defaults(fallback);
        if (!n.get("sys_config", p.sys) || !valid(p.sys)) {
            p.sys = fallback.sys;
            pending = true;
        }
        if (!n.get("bms_cfg2", p.bms) || p.bms.config_version != BMS_CONFIG_VERSION) {
            uint8_t legacy[36]{};
            if (n.get("bms_config", legacy)) {
                memcpy(&p.bms, legacy, sizeof(legacy));
                p.bms.config_version = BMS_CONFIG_VERSION;
                p.bms.cell_count = legacy[0];
                p.bms.chemistry = CHEM_NCM;
            } else p.bms = {};
        }
        if (!valid(p.bms)) {
            p.bms = fallback.bms;
            pending = true;
        }
        if (!n.get("power_config", p.power) || !valid(p.power)) {
            p.power = fallback.power;
            p.power.charge_voltage_limit = voltage(p.bms);
            pending = true;
        }
        if (n.failed) return setup = true;
    }
    memcpy(credentials.username, web.user, web.ulen);
    memcpy(credentials.digest, web.sha, sizeof(web.sha));
    credentials.hashed = web.slen == sizeof(web.sha);
    storageBlocked = false;
    resetPending = false;
    bool wasPending = pending;
    pending |= !validateCrossConfig(p.bms, p.power, true);
    persisted = active >= 0 || persist(p, pending);
    if (active >= 0 && pending && !wasPending) n.mark("cfg_setup", 1);
    current = committed = p;
    return setup = pending;
}

void ConfigManager::snapshotConfigurations(Configuration& s, BMS_Config_t& b, Power_Config_t& p) {
    Lock lock(mutex);
    s = current.sys;
    b = current.bms;
    p = current.power;
}

bool ConfigManager::commit(const Payload& next, ConfigCommitResult& r, bool finishSetup) {
    r = {};
    if (storageBlocked) {
        r.persistence_failed = true;
        return false;
    }
    if (publishing || !valid(next.sys) || !valid(next.bms) || !valid(next.power) ||
        !validateCrossConfig(next.bms, next.power, true)) return false;
    const auto& a = committed.sys;
    const auto& b = next.sys;
    r.system_changed = memcmp(&a, &b, sizeof(a)) != 0;
    r.bms_changed = memcmp(&committed.bms, &next.bms, sizeof(next.bms)) != 0;
    r.power_changed = memcmp(&committed.power, &next.power, sizeof(next.power)) != 0;
    bool pending = setup && !finishSetup;
    if (!persisted || r.system_changed || r.bms_changed || r.power_changed || pending != setup.load()) {
        if (!persist(next, pending)) {
            r.persistence_failed = true;
            return false;
        }
    }
    r.network_reconnect_required = strcmp(a.wifi_ssid, b.wifi_ssid) || strcmp(a.wifi_pass, b.wifi_pass);
    r.wifi_changed = r.network_reconnect_required || a.use_static_ip != b.use_static_ip ||
        strcmp(a.static_ip, b.static_ip) || strcmp(a.static_gateway, b.static_gateway) ||
        strcmp(a.static_subnet, b.static_subnet) || strcmp(a.static_dns, b.static_dns);
    r.system_io_changed = a.led_brightness != b.led_brightness || a.buzzer_volume != b.buzzer_volume ||
        a.buzzer_enabled != b.buzzer_enabled || a.xiaomi_sensor_enabled != b.xiaomi_sensor_enabled;
    r.hid_changed = a.hid_enabled != b.hid_enabled || a.hid_report_mode != b.hid_report_mode || strcmp(a.identifier,b.identifier);
    r.mqtt_changed = strcmp(a.mqtt_broker, b.mqtt_broker) || a.mqtt_port != b.mqtt_port ||
        strcmp(a.mqtt_username, b.mqtt_username) || strcmp(a.mqtt_password, b.mqtt_password);
    r.chemistry_changed = committed.bms.chemistry != next.bms.chemistry;
    r.restart_required = r.mqtt_changed || r.chemistry_changed || committed.bms.cell_count != next.bms.cell_count || a.xiaomi_sensor_enabled != b.xiaomi_sensor_enabled;
    r.applied_immediately = !r.restart_required;
    r.success = true;
    committed = current = next;
    persisted = true;
    setup = pending;
    publishing = true;
    auto& bus = EventBus::getInstance();
    if (r.system_io_changed) bus.publish(EVT_CONFIG_SYSTEM_CHANGED, &current.sys);
    if (r.wifi_changed) bus.publish(EVT_CONFIG_WIFI_CHANGED, &current.sys);
    if (r.hid_changed) bus.publish(EVT_CONFIG_UPS_CHANGED, &current.sys);
    if (r.bms_changed) bus.publish(EVT_CONFIG_BMS_CHANGED, &current.bms);
    if (r.power_changed) bus.publish(EVT_CONFIG_POWER_CHANGED, &current.power);
    publishing = false;
    return true;
}

bool ConfigManager::commitConfiguration(const Configuration& s, const BMS_Config_t& b, const Power_Config_t& p,
                                        ConfigCommitResult& r) {
    Lock lock(mutex);
    return commit({s, b, p}, r, true);
}

bool ConfigManager::saveConfiguration() {
    Lock lock(mutex);
    ConfigCommitResult r;
    if (commit(current, r, false)) return true;
    current = committed;
    return false;
}

void ConfigManager::resetConfiguration() { loadConfiguration(true); }

void ConfigManager::resetWiFiConfig() {
    Lock lock(mutex);
    auto next = current;
    memset(next.sys.wifi_ssid, 0, sizeof(next.sys.wifi_ssid));
    memset(next.sys.wifi_pass, 0, sizeof(next.sys.wifi_pass));
    ConfigCommitResult r;
    if (!commit(next, r, false)) ESP_LOGE(tag, "WiFi reset failed");
}

bool ConfigManager::updateSystemConfig(const Configuration& s, bool) {
    Lock lock(mutex);
    ConfigCommitResult r;
    return commit({s, current.bms, current.power}, r, true);
}
bool ConfigManager::updateBMSConfig(const BMS_Config_t& b, bool) {
    Lock lock(mutex);
    ConfigCommitResult r;
    return commit({current.sys, b, current.power}, r, true);
}
bool ConfigManager::updatePowerConfig(const Power_Config_t& p, bool) {
    Lock lock(mutex);
    ConfigCommitResult r;
    return commit({current.sys, current.bms, p}, r, true);
}

void ConfigManager::onConfigChangeRequest(EventType, void* param) {
    if (!instance || !param) return;
    Lock lock(instance->mutex);
    auto next = instance->current;
    auto& patch = *static_cast<const SystemConfigPatch*>(param);
    if (patch.mask & 1) next.sys.led_brightness = patch.values[0];
    if (patch.mask & 2) next.sys.buzzer_volume = patch.values[1];
    if (patch.mask & 4) next.sys.hid_report_mode = patch.values[2];
    ConfigCommitResult r;
    if (!instance->commit(next, r, false)) ESP_LOGW(tag, "Rejected configuration request");
}

void ConfigManager::sha256Digest(const char* input, uint8_t out[32]) {
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(input), strlen(input), out, 0)) memset(out, 0, 32);
}

bool ConfigManager::hasWebCredentials() const {
    Lock lock(mutex);
    return storageBlocked || (credentials.username[0] && credentials.hashed);
}
bool ConfigManager::hasWebPasswordHash() const {
    Lock lock(mutex);
    return !storageBlocked && credentials.hashed;
}

bool ConfigManager::storeCredentials(const Credentials& next) {
    Lock lock(mutex);
    Nvs n;
    if (storageBlocked) return false;
    if (!recoverWeb(n)) {
        storageBlocked = true;
        return false;
    }
    WebKeys previous{};
    WipeLegacy wipe{previous};
    if (!previous.load(n) || previous.ulen != strlen(credentials.username) ||
        memcmp(previous.user, credentials.username, previous.ulen) ||
        previous.slen != (credentials.hashed ? sizeof(credentials.digest) : 0) ||
        memcmp(previous.sha, credentials.digest, previous.slen)) {
        storageBlocked = true;
        return false;
    }
    if (!n.write("web_undo", &previous, sizeof(previous))) return false;
    WebKeys updated{};
    updated.ulen = strlen(next.username);
    memcpy(updated.user, next.username, updated.ulen);
    updated.slen = next.hashed ? sizeof(next.digest) : 0;
    memcpy(updated.sha, next.digest, sizeof(updated.sha));
    if (!updated.save(n) || !n.erase("web_undo")) {
        Nvs rollback;
        if (!recoverWeb(rollback)) storageBlocked = true;
        return false;
    }
    credentials = next;
    return true;
}

bool ConfigManager::setWebCredentials(const char* username, const char* password) {
    if (!username || !password) return false;
    size_t u = strnlen(username, 33), p = strnlen(password, 65);
    if (!u || u > 32 || p < 8 || p > 64) return false;
    Credentials next{};
    memcpy(next.username, username, u);
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(password), p, next.digest, 0)) return false;
    next.hashed = true;
    return storeCredentials(next);
}

void ConfigManager::clearWebCredentials() {
    if (!storeCredentials({})) ESP_LOGE(tag, "Credential reset failed");
}
