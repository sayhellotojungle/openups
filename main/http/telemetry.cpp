#include "http_common.h"
#include "service_memory.h"
#include "battery_chemistry.h"
#include "runtime.h"
#include "system_management.h"
#include "hardware_interface.h"
#include "esp_coexist.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include <algorithm>
#include <new>

bool miotBeaconStatusActive();
bool miotBeaconStatusBound();
bool miotBeaconStatusLoggedIn();
uint32_t miotBeaconDiagRebuild();
uint32_t miotBeaconDiagFail();
int miotBeaconDiagLastRc();
int32_t miotBeaconDiagIntPre();
int32_t miotBeaconDiagIntPostRel();
int32_t miotBeaconDiagIntPostBle();
int32_t miotBeaconDiagRelRc();
bool miotBeaconDiagStackUp();
uint8_t miotBeaconDiagWindowMode();
uint32_t miotBeaconDiagWindowLeftS();
uint32_t miotBeaconDiagCycles();
uint32_t miotBeaconDiagFcnt();
uint32_t miotBeaconDiagFcntLimit();
int32_t miotBeaconDiagIntPostDown();
bool miotBeaconPairWindow(uint32_t);
bool miotBeaconUnbind();
uint16_t miotBeaconAuthTrace(char*, uint16_t);
uint16_t miotBeaconAuthLog(char*, uint16_t);

using namespace web;

extern HardwareInterface* hardware;

namespace {
uint32_t failures;
bool hookReady;
void IRAM_ATTR failedAlloc(size_t, uint32_t, const char*) {
    __atomic_fetch_add(&failures, 1U, __ATOMIC_RELAXED);
}

void diag(cJSON* j) {
    constexpr auto caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    wifi_ap_record_t ap{};
    wifi_ps_type_t ps{};
    add(j, "uptime_ms", millis());
    add(j, "heap_free", esp_get_free_heap_size());
    add(j, "heap_min", esp_get_minimum_free_heap_size());
    add(j, "heap_biggest", heap_caps_get_largest_free_block(caps));
    add(j, "heap_int_min", heap_caps_get_minimum_free_size(caps));
    add(j, "alloc_fail", hookReady ? int64_t(__atomic_load_n(&failures, __ATOMIC_RELAXED)) : -1);
    add(j, "heap_int", heap_caps_get_free_size(caps));
    add(j, "heap_itot", heap_caps_get_total_size(caps));
    add(j, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    add(j, "psram_min", heap_caps_get_minimum_free_size(service_memory::external));
    add(j, "psram_biggest", heap_caps_get_largest_free_block(service_memory::external));
    add(j, "service_deferred", service_memory::deferred.load());
    add(j, "background_skips", service_memory::shed.load());
    add(j, "coex_ver", esp_coex_version_get());
    add(j, "wifi_rssi", esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0);
    add(j, "ps_sleep", esp_wifi_get_ps(&ps) == ESP_OK && ps != WIFI_PS_NONE ? 1 : 0);
    add(j, "adv_rebuild", miotBeaconDiagRebuild());
    add(j, "adv_fail", miotBeaconDiagFail());
    add(j, "adv_rc", miotBeaconDiagLastRc());
    add(j, "bound", int(miotBeaconStatusBound()));
    add(j, "int_pre", miotBeaconDiagIntPre());
    add(j, "rel_rc", miotBeaconDiagRelRc());
    add(j, "int_post_rel", miotBeaconDiagIntPostRel());
    add(j, "int_post_ble", miotBeaconDiagIntPostBle());
    add(j, "stack_up", int(miotBeaconDiagStackUp()));
    add(j, "wmode", miotBeaconDiagWindowMode());
    add(j, "wleft", miotBeaconDiagWindowLeftS());
    add(j, "cycles", miotBeaconDiagCycles());
    add(j, "fcnt", miotBeaconDiagFcnt());
    add(j, "fcnt_limit", miotBeaconDiagFcntLimit());
    add(j, "int_post_down", miotBeaconDiagIntPostDown());
    add(j, "rst", esp_reset_reason());
    add(j, "cd", int(esp_core_dump_image_check() == ESP_OK));
    add(j, "led_scale", hardware ? hardware->getLEDBrightness() : 0);
    add(j, "rgb", hardware && hardware->rgbReady());
    add(j, "pwm_err", hardware ? hardware->pwmErrors() : 0);
    auto* leds = array(j, "leds");
    if (leds && hardware) {
        for (uint8_t i = 0; i < LED_COUNT; ++i) {
            auto* item = append(leds);
            if (!item) break;
            const auto pin = LED_PINS[i];
            const auto status = hardware->ledStatus(pin);
            add(item, "pin", pin);
            add(item, "mode", hardware->ledMode(pin));
            add(item, "bound", status.bound);
            add(item, "duty", status.duty);
            add(item, "high", status.high);
            add(item, "samples", status.samples);
        }
    }
}

template<class T, size_t N>
void numbers(cJSON* j, const char* key, const T (&values)[N]) {
    auto* a = array(j, key);
    for (auto v : values) {
        double n = v;
        if constexpr (std::is_floating_point_v<T>) n = std::round(n * 10) / 10;
        auto item = own(cJSON_CreateNumber(n));
        if (cJSON_AddItemToArray(a, item.get())) item.release();
    }
}
}

void web::initDiagnostics() {
    hookReady = heap_caps_register_failed_alloc_callback(failedAlloc) == ESP_OK;
}

cJSON* WebServer::telemetry(View path) {
    auto* j = cJSON_CreateObject();
    if (!j) return nullptr;
    if (path == "/api/diag") {
        diag(j);
        return j;
    }
    if (!systemManager) {
        add(j, "status", "config_mode");
        add(j, "message", "Hardware modules not initialized");
        add(j, "timestamp", millis());
        return j;
    }
    const auto& state = systemManager->getGlobalState();
    const auto& b = state.bms;
    const auto& p = state.power;
    const auto& s = state.system;
    bool full = path == "/ws";
    bool battery = path == "/api/bms";
    bool power = path == "/api/power";
    add(j, "timestamp", battery ? b.last_update_time : power ? p.last_update_time : millis());
    if (!battery && !power) {
        if (full) add(j, "status", "connected");
        else add(j, "uptime", s.uptime);
        add(j, "overall_status", state.overall_status);
        add(j, "power_mode", state.power_mode);
        add(j, "emergency_shutdown", state.emergency_shutdown);
        add(j, "self_consumption_mA", full ? std::round(state.self_consumption_mA * 100.0) / 100 : state.self_consumption_mA);
        add(j, "sc_last_update", state.sc_last_update);
        add(j, "sc_last_check", state.sc_last_check);
        if (full && state.tip_count) {
            auto* tips = array(j, "tips");
            int count = std::min<int>(state.tip_count, SYSTEM_TIPS_MAX);
            for (int i = 0; i < count; ++i) {
                auto& tip = state.tips[(state.tip_index + SYSTEM_TIPS_MAX - count + i) % SYSTEM_TIPS_MAX];
                if (*tip.message) add(append(tips), "msg", tip.message);
            }
        }
        auto* sys = object(j, "system");
        add(sys, "wifi_connected", s.wifi_connected);
        add(sys, "wifi_rssi", s.wifi_rssi);
        add(sys, "board_temperature", s.board_temperature);
        add(sys, "board_temperature_sht", s.board_temperature_sht);
        add(sys, "board_humidity", s.board_humidity);
        if (full) {
            add(sys, "uptime", s.uptime);
            add(sys, "wifi_ssid", s.wifi_ssid);
            add(sys, "environment_temperature", s.environment_temperature);
            add(sys, "firmware_version", s.firmware_version);
            add(sys, "miot_enabled", miotBeaconStatusActive());
            add(sys, "miot_bound", miotBeaconStatusBound());
            add(sys, "miot_logged_in", miotBeaconStatusLoggedIn());
            add(sys, "miot_stack_up", miotBeaconDiagStackUp());
            add(sys, "miot_wmode", miotBeaconDiagWindowMode());
            add(sys, "miot_wleft", miotBeaconDiagWindowLeftS());
        }
    }
    if (!power) {
        auto* bm = battery ? j : object(j, "bms");
        add(bm, "soc", b.soc);
        add(bm, "voltage", b.voltage);
        add(bm, "current", b.current);
        add(bm, "temperature", b.temperature);
        add(bm, "is_connected", b.is_connected);
        if (battery || full) {
            add(bm, "soh", b.soh);
            add(bm, "bms_mode", b.bms_mode);
            add(bm, "fault_type", b.fault_type);
            add(bm, "cycle_count", b.cycle_count);
            add(bm, "capacity_remaining", b.capacity_remaining);
            add(bm, "balancing_active", b.balancing_active);
            add(bm, "balance_mask", b.balance_mask);
            numbers(bm, "cell_voltages", b.cell_voltages);
            add(bm, "cell_voltage_min", b.cell_voltage_min);
            add(bm, "cell_voltage_max", b.cell_voltage_max);
            add(bm, "cell_voltage_avg", b.cell_voltage_avg);
            numbers(bm, "cell_ir", b.cell_internal_resistance);
            add(bm, "ir_sample_count", b.ir_sample_count);
            if (full) {
                add(bm, "cal_due", b.soc_error_est > 5.0f);
                add(bm, "soc_provisional", b.soc_provisional);
                add(bm, "soc_error_est", b.soc_error_est);
                add(bm, "balancing_events_total", b.balancing_events_total);
                numbers(bm, "cell_balancing_count", b.cell_balancing_count);
                numbers(bm, "bq76920_registers", b.bq76920_registers);
            } else {
                add(bm, "chemistry", getChemistryLimits(static_cast<BatteryChemistry_t>(b.chemistry)).name);
                add(bm, "soc_error_est", std::round(b.soc_error_est * 10.0) / 10);
            }
        }
    }
    if (!battery) {
        auto* pw = power ? j : object(j, "power");
        add(pw, "ac_present", p.ac_present);
        add(pw, "charger_enabled", p.charger_enabled);
        add(pw, "hybrid_mode", p.hybrid_mode);
        if (power) {
            auto* input = object(j, "input");
            add(input, "voltage", p.input_voltage);
            add(input, "current", p.input_current);
            add(object(j, "output"), "power", p.output_power);
            auto* bat = object(j, "battery");
            add(bat, "voltage", p.battery_voltage);
            add(bat, "current", p.battery_current);
        } else add(pw, "battery_voltage", p.battery_voltage);
        if (power || full) {
            add(pw, "fault_type", p.fault_type);
            add(pw, "prochot_status", p.prochot_status);
            add(pw, "tbstat_status", p.tbstat_status);
        }
        if (full) {
            add(pw, "input_voltage", p.input_voltage);
            add(pw, "input_current", p.input_current);
            add(pw, "output_power", p.output_power);
            add(pw, "battery_current", p.battery_current);
            add(pw, "bq24780s_connected", p.bq24780s_connected);
            add(pw, "chip_variant", p.chip_variant);
            numbers(pw, "bq24780s_registers", p.bq24780s_registers);
        }
    }
    return j;
}

esp_err_t WebServer::handleApiRequest(Request r, View path) {
    if (r->method == HTTP_POST && path == "/api/miot/pair") {
        bool ok = miotBeaconPairWindow(120000);
        return send(r, ok ? 200 : 409, ok ? R"({"success":true,"seconds":120})" : R"({"success":false,"seconds":0})");
    }
    if (r->method == HTTP_POST && path == "/api/miot/unbind") {
        bool ok = miotBeaconUnbind();
        return send(r, ok ? 200 : 409, ok ? R"({"success":true})" : R"({"success":false})");
    }
    if (path == "/api/diag/auth" || path == "/api/diag/authlog") {
        bool trace = path == "/api/diag/auth";
        uint16_t cap = trace ? 3200 : 896;
        auto buf = std::unique_ptr<char[]>(new(std::nothrow) char[cap]{});
        if (!buf) return message(r, 503, "diag busy");
        auto len = (trace ? miotBeaconAuthTrace : miotBeaconAuthLog)(buf.get(), cap);
        buf[cap - 1] = 0;
        if (trace) return send(r, 200, len ? buf.get() : "[]");
        return send(r, 200, len ? buf.get() : "(no auth log yet)", "text/plain");
    }
    if (path != "/api/status" && path != "/api/bms" && path != "/api/power" && path != "/api/diag")
        return message(r, 404, "Unknown route");
    auto doc = own(telemetry(path));
    return json(r, doc.get());
}

esp_err_t WebServer::handleCalibration(Request r, const cJSON* body) {
    auto* cal = systemManager ? systemManager->getADCCalibration() : nullptr;
    if (!cal) return body ? message(r, 503, "Config mode") : handleApiRequest(r, "/api/status");
    if (!body) {
        auto doc = own(cJSON_CreateObject());
        add(doc.get(), "success", true);
        auto* a = array(doc.get(), "calibration");
        for (int i = 0; i < ADC_CAL_PIN_COUNT; ++i) cJSON_AddItemToArray(a, cJSON_CreateNumber(cal[i]));
        return json(r, doc.get());
    }
    auto* a = get(body, "calibration");
    if (!cJSON_IsArray(a) || cJSON_GetArraySize(a) != ADC_CAL_PIN_COUNT) return message(r, 400, "Invalid calibration array size");
    for (auto* v = a->child; v; v = v->next)
        if (!number(v, ADC_CAL_MIN_VALUE, ADC_CAL_MAX_VALUE)) return message(r, 400, "Invalid calibration coefficient");
    for (int i = 0; i < ADC_CAL_PIN_COUNT; ++i) systemManager->setADCCalibration(ADC_CAL_PINS[i], cJSON_GetArrayItem(a, i)->valueint);
    return message(r, 200, "Calibration saved");
}
