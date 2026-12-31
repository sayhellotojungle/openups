#include "http_common.h"
#include "config_manager.h"
#include "battery_chemistry.h"
#include "event_bus.h"
#include "event_types.h"
#include "system_management.h"
#include "i18n.h"
#include "esp_flash.h"
#include "esp_ota_ops.h"
#include <algorithm>
#include <cstdio>

extern bool g_is_new_board;
using namespace web;

namespace {
struct Form {
    const cJSON* in;
    cJSON* out;
    cJSON* errors;
    bool bad = false;
    const cJSON* source = nullptr;
    cJSON* dest = nullptr;
    const char* group = nullptr;

    void error(const char* key, const char* why) {
        bad = true;
        if (cJSON_GetArraySize(errors) >= 24) return;
        char field[80];
        snprintf(field, sizeof(field), "%s.%s", group, key);
        auto* e = append(errors);
        add(e, "field", field);
        add(e, "message", why);
    }
    void section(const char* key) {
        group = key;
        if (!in) dest = object(out, key);
        else {
            source = get(in, key);
            if (source && !cJSON_IsObject(source)) error("*", "expected object");
        }
    }
    template<class T> void field(const char* key, T& value, double lo, double hi) {
        if (!in) return add(dest, key, value);
        if (auto* v = get(source, key)) {
            if (number(v, lo, hi, std::is_integral_v<T>)) value = static_cast<T>(v->valuedouble);
            else {
                char range[64];
                snprintf(range, sizeof(range), "expected %s in [%g, %g]", std::is_integral_v<T> ? "integer" : "number", lo, hi);
                error(key, range);
            }
        }
    }
    void flag(const char* key, bool& value) {
        if (!in) return add(dest, key, value);
        if (auto* v = get(source, key)) {
            if (cJSON_IsBool(v)) value = cJSON_IsTrue(v);
            else error(key, "expected boolean");
        }
    }
    template<size_t N> void str(const char* key, char (&value)[N], bool secret = false, bool skipEmpty = false) {
        if (!in) return add(dest, key, secret && value[0] ? "***" : value);
        if (!get(source, key)) return;
        auto* s = text(source, key);
        if (!s || strlen(s) >= N) error(key, "invalid string or too long");
        else if (!(skipEmpty && !*s) && !(secret && value[0] && !strcmp(s, "***"))) strlcpy(value, s, N);
    }
    void windows(Power_Config_t& p) {
        if (!in) {
            add(dest, "charging_window_count", p.charging_window_count);
            auto* a = array(dest, "charging_windows");
            for (int i = 0; i < p.charging_window_count && i < 5; ++i) {
                auto* j = append(a);
                auto& w = p.charging_windows[i];
                add(j, "id", i);
                add(j, "day_mask", w.day_mask);
                add(j, "start_hour", w.start_hour);
                add(j, "end_hour", w.end_hour);
            }
            return;
        }
        auto* a = get(source, "charging_windows");
        auto* n = get(source, "charging_window_count");
        if (!a && !n) return;
        if (!cJSON_IsArray(a) || !number(n, 0, 5) || n->valueint != cJSON_GetArraySize(a))
            return error("charging_window_count", "expected 0-5 matching charging_windows length");
        memset(p.charging_windows, 0, sizeof(p.charging_windows));
        p.charging_window_count = n->valueint;
        for (int i = 0; i < n->valueint; ++i) {
            auto* j = cJSON_GetArrayItem(a, i);
            auto& w = p.charging_windows[i];
            auto read = [&](const char* key, int lo, int hi) -> uint8_t {
                auto* v = get(j, key);
                if (number(v, lo, hi)) return v->valueint;
                char name[48];
                snprintf(name, sizeof(name), "charging_windows[%d].%s", i, key);
                error(name, "missing or out of range");
                return 0;
            };
            w.day_mask = read("day_mask", 1, 127);
            w.start_hour = read("start_hour", 0, 23);
            w.end_hour = read("end_hour", 0, 24);
        }
    }
    void bind(Configuration& s, BMS_Config_t& b, Power_Config_t& p) {
        section("system");
        str("wifi_ssid", s.wifi_ssid);
        str("wifi_pass", s.wifi_pass, true);
        field("led_brightness", s.led_brightness, 0, 100);
        flag("buzzer_enabled", s.buzzer_enabled);
        field("volume_level", s.buzzer_volume, 0, 100);
        flag("hid_enabled", s.hid_enabled);
        field("hid_report_mode", s.hid_report_mode, 0, 2);
        flag("xiaomi_sensor_enabled", s.xiaomi_sensor_enabled);
        flag("use_static_ip", s.use_static_ip);
        str("static_ip", s.static_ip, false, true);
        str("static_gateway", s.static_gateway, false, true);
        str("static_subnet", s.static_subnet, false, true);
        str("static_dns", s.static_dns, false, true);
        str("ntp_server", s.ntp_server, false, true);
        bool mqtt = s.mqtt_broker[0] && s.mqtt_port;
        flag("mqtt_enabled", mqtt);
        if (!in || mqtt) {
            str("mqtt_broker", s.mqtt_broker);
            field("mqtt_port", s.mqtt_port, 1, 65535);
            str("mqtt_username", s.mqtt_username);
            str("mqtt_password", s.mqtt_password, true, true);
            if (in && (!s.mqtt_broker[0] || !s.mqtt_port)) error("mqtt_broker", "broker and port required");
        } else if (get(source, "mqtt_enabled")) {
            s.mqtt_broker[0] = s.mqtt_username[0] = s.mqtt_password[0] = 0;
            s.mqtt_port = 0;
        }
        section("bms");
        auto oldChem = b.chemistry;
        auto oldCells = b.cell_count;
        field("cell_count", b.cell_count, 3, 5);
        if (!in) add(dest, "chemistry", b.chemistry == CHEM_LFP ? "lifepo4" : "ncm");
        else if (get(source, "chemistry")) {
            const char* chem = text(source, "chemistry");
            if (is("lifepo4", chem)) b.chemistry = CHEM_LFP;
            else if (is("ncm", chem)) b.chemistry = CHEM_NCM;
            else error("chemistry", "expected ncm or lifepo4");
        }
        auto& lim = getChemistryLimits(static_cast<BatteryChemistry_t>(b.chemistry));
        if (oldChem != b.chemistry) {
            b.cell_ov_threshold = lim.recommended_ov_mV;
            b.cell_uv_threshold = lim.recommended_uv_mV;
            b.cell_ov_recover = lim.recommended_ov_rec_mV;
            b.cell_uv_recover = lim.recommended_uv_rec_mV;
        }
        if (oldChem != b.chemistry || oldCells != b.cell_count) p.charge_voltage_limit = std::min<int>(18250,b.cell_count * lim.recommended_charge_cell_mV);
        field("nominal_capacity_mAh", b.nominal_capacity_mAh, 1, 50000);
        field("cell_ov_threshold", b.cell_ov_threshold, lim.ov_range_min_mV, lim.ov_range_max_mV);
        field("cell_uv_threshold", b.cell_uv_threshold, lim.uv_range_min_mV, lim.uv_range_max_mV);
        field("cell_ov_recover", b.cell_ov_recover, lim.ov_rec_min_mV, lim.ov_rec_max_mV);
        field("cell_uv_recover", b.cell_uv_recover, lim.uv_rec_min_mV, lim.uv_rec_max_mV);
        field("max_charge_current", b.max_charge_current, 1, 10000);
        field("max_discharge_current", b.max_discharge_current, 1, 20000);
        field("short_circuit_threshold", b.short_circuit_threshold, b.max_discharge_current+1, 30000);
        field("temp_overheat_threshold", b.temp_overheat_threshold, 50, 80);
        flag("balancing_enabled", b.balancing_enabled);
        field("balancing_voltage_diff", b.balancing_voltage_diff, 5, 100);
        section("power");
        field("max_charge_current", p.max_charge_current, 64, 10000);
        field("charge_voltage_limit", p.charge_voltage_limit, 10000, 18250);
        field("charge_soc_start", p.charge_soc_start, 0, 90);
        field("charge_soc_stop", p.charge_soc_stop, 50, 100);
        field("max_discharge_current", p.max_discharge_current, 1, 20000);
        field("discharge_soc_stop", p.discharge_soc_stop, 0, 30);
        flag("enable_hybrid_boost", p.enable_hybrid_boost);
        field("over_current_threshold", p.over_current_threshold, 1, 20000);
        field("over_temp_threshold", p.over_temp_threshold, 40, 100);
        field("charge_temp_high_limit", p.charge_temp_high_limit, 30, 60);
        field("charge_temp_low_limit", p.charge_temp_low_limit, -20, 10);
        field("vsys_min_mV", p.vsys_min_mV, 5888, 16128);
        windows(p);
    }
};
}

esp_err_t WebServer::handleRoot(Request r, View) {
    auto doc = own(cJSON_CreateObject());
    auto* root = doc.get();
    bool configured = configManager->hasWebCredentials();
    bool logged = configured && authenticate(r) == 200;
    const char* mode = configured && !logged ? "login" : !systemManager ? "wizard" : !configured ? "setup" : "normal";
    add(root, "mode", mode);
    add(root, "lang", I18n::getLangCode());
    add(root, "has_credentials", configured);
    if (logged && systemManager) {
        Configuration s{};
        BMS_Config_t b{};
        Power_Config_t p{};
        configManager->snapshotConfigurations(s, b, p);
        Form{nullptr, root, nullptr}.bind(s, b, p);
        add(root, "new_board", g_is_new_board);
        const auto& state = systemManager->getGlobalState();
        add(root, "firmware_version", state.system.firmware_version);
        auto* part = esp_ota_get_next_update_partition(nullptr);
        add(root, "free_sketch_kb", part ? part->size / 1024 : 0);
        uint32_t size = 0;
        esp_flash_get_size(nullptr, &size);
        add(root, "flash_mb", size / (1024 * 1024));
    }
    return json(r, root);
}

esp_err_t WebServer::handleSaveConfig(Request r, const cJSON* body) {
    const bool setup = !systemManager && !configManager->hasWebCredentials();
    const char* user = text(get(body, "auth"), "username");
    const char* pass = text(get(body, "auth"), "password");
    if (setup && !credentials(user, pass)) return message(r, 400, "Access account required: username 1-32 bytes, password 8-64 bytes");
    if (!systemManager && (!get(body, "system") || !get(body, "bms") || !get(body, "power")))
        return message(r, 400, "Incomplete setup");
    auto* lang = text(body, "lang");
    if (get(body, "lang") && !is("en", lang) && !is("zh", lang)) return message(r, 400, "Invalid language");
    Configuration s{};
    BMS_Config_t b{};
    Power_Config_t p{};
    configManager->snapshotConfigurations(s, b, p);
    auto doc = own(cJSON_CreateObject());
    auto* root = doc.get();
    Form form{body, nullptr, array(root, "errors")};
    const auto originalChem=b.chemistry;
    const auto originalCells=b.cell_count;
    form.bind(s, b, p);
    if (p.max_charge_current > b.max_charge_current) form.error("max_charge_current", "must not exceed BMS charge current limit");
    else if (!configManager->validateCrossConfig(b, p, true)) form.error("charge_voltage_limit", "must be <= cell_count*(cell_ov_threshold-10mV)");
    if (form.bad) {
        add(root, "success", false);
        add(root, "message", "Configuration validation failed");
        return json(r, root, 400);
    }
    ConfigCommitResult result{};
    const bool batteryChanged=originalChem!=b.chemistry || originalCells!=b.cell_count;
    if (systemManager && batteryChanged && !acOnline()) return message(r,403,"Stable AC power required for battery configuration change");
    if (setup && !configManager->setWebCredentials(user, pass)) return message(r, 500, "Failed to save access account");
    if (!configManager->commitConfiguration(s, b, p, result)) {
        if (setup) configManager->clearWebCredentials();
        if (result.persistence_failed) return message(r, 500, "Failed to save configuration to flash");
        return message(r, 400, "Configuration rejected by ConfigManager validation");
    }
    if (lang) I18n::setLanguage(is("en", lang) ? LANG_EN : LANG_ZH);
    bool automatic = !systemManager || batteryChanged;
    if (systemManager && result.chemistry_changed) EventBus::getInstance().publish(EVT_BMS_RESET_BATTERY_DATA, nullptr);
    if (automatic) {
        requireAc=systemManager!=nullptr;
        if (esp_timer_start_once(reboot, 1500000) != ESP_OK) {
            requireAc=false;
            return message(r,500,"Saved, restart scheduling failed");
        }
    }
    add(root, "success", true);
    add(root, "auto_restart", automatic);
    add(root, "restart_required", automatic || result.restart_required);
    add(root, "network_reconnect_required", result.network_reconnect_required);
    add(root, "applied_immediately", !automatic && result.applied_immediately);
    add(root, "message", I18n::get(systemManager && result.chemistry_changed ? STR_CFG_CHEM_CHANGED :
        automatic || result.restart_required ? STR_CFG_SAVED : STR_CFG_SAVED_APPLIED));
    return json(r, root);
}
