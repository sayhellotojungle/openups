#include "http_common.h"
#include "system_management.h"
#include <cstdio>

using namespace web;

esp_err_t WebServer::handleMetricsRequest(Request r) {
    const auto& state = systemManager->getGlobalState();
    httpd_resp_set_type(r, "text/plain; version=0.0.4; charset=utf-8");
    char buf[1536];
    size_t used = 0;
    auto emit = [&](const char* name, const char* help, double value, int decimals, const char* labels = "") {
        if (used > sizeof(buf) - 384) {
            if (httpd_resp_send_chunk(r, buf, used) != ESP_OK) return false;
            used = 0;
        }
        if (help) {
            int n = snprintf(buf + used, sizeof(buf) - used, "# HELP %s %s\n# TYPE %s gauge\n", name, help, name);
            if (n < 0 || size_t(n) >= sizeof(buf) - used) return false;
            used += n;
        }
        char num[64];
        if (!std::isfinite(value)) strcpy(num, "NaN");
        else snprintf(num, sizeof(num), "%.*f", decimals, value);
        int n = snprintf(buf + used, sizeof(buf) - used, "%s%s %s\n", name, labels, num);
        if (n < 0 || size_t(n) >= sizeof(buf) - used) return false;
        used += n;
        return true;
    };
    char label[64];
    if (!emit("ups_system_uptime", "System uptime in seconds", state.system.uptime, 0)) return ESP_FAIL;
    if (!emit("ups_system_overall_status", "Overall system status (0=normal, 1=warning, 2=fault)", state.overall_status, 0)) return ESP_FAIL;
    if (!emit("ups_system_power_mode", "Power mode (0=AC, 1=BATTERY, 2=HYBRID, 3=CHARGING)", state.power_mode, 0)) return ESP_FAIL;
    if (!emit("ups_system_emergency_shutdown", "Emergency shutdown status (0=normal, 1=shutdown)", state.emergency_shutdown, 0)) return ESP_FAIL;
    if (!emit("ups_system_board_temperature", "Board temperature in Celsius", state.system.board_temperature, 2)) return ESP_FAIL;
    if (!emit("ups_system_environment_temperature", "Environment temperature in Celsius", state.system.environment_temperature, 2)) return ESP_FAIL;
    if (!emit("ups_system_board_temperature_sht", "SHTC3 board temperature in Celsius", state.system.board_temperature_sht, 2)) return ESP_FAIL;
    if (!emit("ups_system_board_humidity", "SHTC3 board humidity in percent", state.system.board_humidity, 2)) return ESP_FAIL;
    if (!emit("ups_system_wifi_connected", "WiFi connection status (0=disconnected, 1=connected)", state.system.wifi_connected, 0)) return ESP_FAIL;
    if (!emit("ups_system_wifi_rssi", "WiFi signal strength in dBm", state.system.wifi_rssi, 0)) return ESP_FAIL;
    if (!emit("ups_system_wifi_status", "WiFi status code", state.system.wifi_status, 0)) return ESP_FAIL;
    if (!emit("ups_system_led_brightness", "LED brightness (0-255)", state.system.led_brightness, 0)) return ESP_FAIL;
    if (!emit("ups_system_buzzer_enabled", "Buzzer enabled status (0=disabled, 1=enabled)", state.system.buzzer_enabled, 0)) return ESP_FAIL;
    if (!emit("ups_system_buzzer_volume", "Buzzer volume (0-255)", state.system.buzzer_volume, 0)) return ESP_FAIL;
    snprintf(label, sizeof(label), "{version=\"%.15s\"}", state.system.hardware_version);
    if (!emit("ups_system_hardware_version", "Hardware version", 1, 0, label)) return ESP_FAIL;
    if (!emit("ups_bms_soc", "Battery state of charge percentage", state.bms.soc, 2)) return ESP_FAIL;
    if (!emit("ups_bms_soh", "Battery state of health percentage", state.bms.soh, 2)) return ESP_FAIL;
    if (!emit("ups_bms_voltage", "Battery voltage in millivolts", state.bms.voltage, 0)) return ESP_FAIL;
    if (!emit("ups_bms_current", "Battery current in milliamperes (positive=charging, negative=discharging)", state.bms.current, 0)) return ESP_FAIL;
    if (!emit("ups_bms_temperature", "Battery temperature in Celsius", state.bms.temperature, 2)) return ESP_FAIL;
    if (!emit("ups_bms_cycle_count", "Battery cycle count", state.bms.cycle_count, 0)) return ESP_FAIL;
    if (!emit("ups_bms_chemistry", "Battery chemistry (0=NCM, 1=LiFePO4)", state.bms.chemistry, 0)) return ESP_FAIL;
    if (!emit("ups_bms_soc_error_est", "Estimated SOC error budget in percent", state.bms.soc_error_est, 1)) return ESP_FAIL;
    if (!emit("ups_bms_capacity_full", "Full battery capacity in mAh", state.bms.capacity_full, 0)) return ESP_FAIL;
    if (!emit("ups_bms_capacity_remaining", "Remaining battery capacity in mAh", state.bms.capacity_remaining, 0)) return ESP_FAIL;
    if (!emit("ups_bms_connected", "BMS connection status (0=disconnected, 1=connected)", state.bms.is_connected, 0)) return ESP_FAIL;
    if (!emit("ups_bms_balancing_active", "Cell balancing active status (0=inactive, 1=active)", state.bms.balancing_active, 0)) return ESP_FAIL;
    if (!emit("ups_bms_fault_type", "BMS fault type (0=none, see BMS_Fault_t enum)", state.bms.fault_type, 0)) return ESP_FAIL;
    for (int i = 0; i < 5; ++i) {
        snprintf(label, sizeof(label), "{cell=\"%d\"}", i + 1);
        if (!emit("ups_bms_cell_voltage", i ? nullptr : "Individual cell voltage in millivolts", state.bms.cell_voltages[i], 0, label)) return ESP_FAIL;
    }
    if (!emit("ups_bms_cell_voltage_min", "Minimum cell voltage in millivolts", state.bms.cell_voltage_min, 0)) return ESP_FAIL;
    if (!emit("ups_bms_cell_voltage_max", "Maximum cell voltage in millivolts", state.bms.cell_voltage_max, 0)) return ESP_FAIL;
    if (!emit("ups_bms_cell_voltage_avg", "Average cell voltage in millivolts", state.bms.cell_voltage_avg, 0)) return ESP_FAIL;
    for (int i = 0; i < 5; ++i) {
        snprintf(label, sizeof(label), "{cell=\"%d\"}", i + 1);
        if (!emit("ups_bms_cell_ir", i ? nullptr : "Estimated cell internal resistance in mΩ", state.bms.cell_internal_resistance[i], 1, label)) return ESP_FAIL;
    }
    if (!emit("ups_bms_ir_sample_count", "Number of internal resistance measurements", state.bms.ir_sample_count, 0)) return ESP_FAIL;
    if (!emit("ups_power_input_voltage", "Input voltage in millivolts", state.power.input_voltage, 0)) return ESP_FAIL;
    if (!emit("ups_power_input_current", "Input current in milliamperes", state.power.input_current, 0)) return ESP_FAIL;
    if (!emit("ups_power_output_power", "Output power in milliwatts", state.power.output_power, 0)) return ESP_FAIL;
    if (!emit("ups_power_battery_voltage", "Battery voltage in millivolts", state.power.battery_voltage, 0)) return ESP_FAIL;
    if (!emit("ups_power_battery_current", "Battery current in milliamperes", state.power.battery_current, 0)) return ESP_FAIL;
    if (!emit("ups_power_ac_present", "AC power present status (0=absent, 1=present)", state.power.ac_present, 0)) return ESP_FAIL;
    if (!emit("ups_power_charger_enabled", "Charger enabled status (0=disabled, 1=enabled)", state.power.charger_enabled, 0)) return ESP_FAIL;
    if (!emit("ups_power_hybrid_mode", "Hybrid mode status (0=disabled, 1=enabled)", state.power.hybrid_mode, 0)) return ESP_FAIL;
    if (!emit("ups_power_fault_type", "Power fault type (0=none, see Power_Fault_Type_t enum)", state.power.fault_type, 0)) return ESP_FAIL;
    if (!emit("ups_power_bq24780s_connected", "BQ24780S/BQ24800 chip connection status (0=disconnected, 1=connected)", state.power.bq24780s_connected, 0)) return ESP_FAIL;
    if (!emit("ups_power_chip_variant", "Charger chip variant (0=BQ24780S, 1=BQ24800)", state.power.chip_variant, 0)) return ESP_FAIL;
    if (!emit("ups_power_prochot_status", "PROCHOT pin status (0=normal, 1=triggered)", state.power.prochot_status, 0)) return ESP_FAIL;
    if (!emit("ups_power_tbstat_status", "TB_STAT pin status (0=normal, 1=triggered)", state.power.tbstat_status, 0)) return ESP_FAIL;
    if (!emit("ups_protection_over_current", "Over-current protection status (0=normal, 1=triggered)", state.over_current_protection, 0)) return ESP_FAIL;
    if (!emit("ups_protection_over_temp", "Over-temperature protection status (0=normal, 1=triggered)", state.over_temp_protection, 0)) return ESP_FAIL;
    if (!emit("ups_protection_short_circuit", "Short-circuit protection status (0=normal, 1=triggered)", state.short_circuit_protection, 0)) return ESP_FAIL;
    if (!emit("ups_self_consumption_mA", "System self-consumption current in mA (0=not calculated)", state.self_consumption_mA, 2)) return ESP_FAIL;
    if (!emit("ups_sc_segment_count", "Number of valid quiescent segments used", state.sc_segment_count, 0)) return ESP_FAIL;
    if (!emit("ups_sc_total_segments", "Total quiescent segments found (including invalid)", state.sc_total_segments, 0)) return ESP_FAIL;
    if (!emit("ups_sc_last_check", "Last self-consumption analysis check time (Unix timestamp)", state.sc_last_check, 0)) return ESP_FAIL;
    if (used && httpd_resp_send_chunk(r, buf, used) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(r, nullptr, 0);
}
