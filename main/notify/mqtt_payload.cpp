#include "mqtt_service.h"
#include "battery_chemistry.h"
#include "i18n.h"
#include "notify_json.h"
#include "esp_netif.h"
#include <cstring>
#include <cmath>
#include <cstdio>

bool MQTTService::sendEntities() {
    if (!isConnected()) return false;
    bool ok = true;
    ok &= publishSensorDiscovery("bms_soc", I18n::get(STR_MQTT_BMS_SOC), "battery", "measurement", "%",
                          "{{ value_json.bms.soc }}");
    ok &= publishSensorDiscovery("bms_soh", I18n::get(STR_MQTT_BMS_SOH), "battery", "measurement", "%",
                          "{{ value_json.bms.soh }}");
    ok &= publishSensorDiscovery("bms_voltage", I18n::get(STR_MQTT_BMS_VOLTAGE), "voltage", "measurement", "mV",
                          "{{ value_json.bms.voltage }}");
    ok &= publishSensorDiscovery("bms_current", I18n::get(STR_MQTT_BMS_CURRENT), "current", "measurement", "mA",
                          "{{ value_json.bms.current }}");
    ok &= publishSensorDiscovery("bms_temperature", I18n::get(STR_MQTT_BMS_TEMPERATURE), "temperature", "measurement", "°C",
                          "{{ value_json.bms.temperature }}");
    ok &= publishSensorDiscovery("bms_capacity_remaining", I18n::get(STR_MQTT_BMS_CAPACITY), "battery_capacity", "measurement", "mAh",
                          "{{ value_json.bms.capacity_remaining }}");
    ok &= publishSensorDiscovery("bms_cycle_count", I18n::get(STR_MQTT_BMS_CYCLE_COUNT), nullptr, "measurement", nullptr,
                          "{{ value_json.bms.cycle_count }}");
    ok &= publishSensorDiscovery("bms_self_consumption", I18n::get(STR_MQTT_BMS_SELF_CONSUMPTION), "current", "measurement", "mA",
                          "{{ value_json.bms.self_consumption }}");

    char cellName[32];
    for (int i = 1; i <= 5; i++) {
        snprintf(cellName, sizeof(cellName), I18n::get(STR_MQTT_CELL_VOLTAGE), i);
        char cellKey[20];
        snprintf(cellKey, sizeof(cellKey), "bms_cell_%d", i);
        char cellTemplate[64];
        snprintf(cellTemplate, sizeof(cellTemplate), "{{ value_json.bms.cell_%d }}", i);
        ok &= publishSensorDiscovery(cellKey, cellName, "voltage", "measurement", "mV", cellTemplate);
    }
    ok &= publishSensorDiscovery("bms_cell_min", I18n::get(STR_MQTT_CELL_MIN), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_min }}");
    ok &= publishSensorDiscovery("bms_cell_max", I18n::get(STR_MQTT_CELL_MAX), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_max }}");
    ok &= publishSensorDiscovery("bms_cell_avg", I18n::get(STR_MQTT_CELL_AVG), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_avg }}");

    char irName[32];
    for (int i = 1; i <= 5; i++) {
        snprintf(irName, sizeof(irName), I18n::get(STR_MQTT_CELL_IR), i);
        char irKey[20];
        snprintf(irKey, sizeof(irKey), "bms_cell_%d_ir", i);
        char irTemplate[64];
        snprintf(irTemplate, sizeof(irTemplate), "{{ value_json.bms.cell_ir[%d] }}", i - 1);
        ok &= publishSensorDiscovery(irKey, irName, nullptr, "measurement", "mΩ", irTemplate);
    }
    ok &= publishSensorDiscovery("bms_ir_sample_count", I18n::get(STR_MQTT_IR_SAMPLE_COUNT), nullptr, "measurement", nullptr,
                          "{{ value_json.bms.ir_sample_count }}");

    ok &= publishSensorDiscovery("power_input_voltage", I18n::get(STR_MQTT_INPUT_VOLTAGE), "voltage", "measurement", "mV",
                          "{{ value_json.power.input_voltage }}");
    ok &= publishSensorDiscovery("power_input_current", I18n::get(STR_MQTT_INPUT_CURRENT), "current", "measurement", "mA",
                          "{{ value_json.power.input_current }}");
    ok &= publishSensorDiscovery("power_output_power", I18n::get(STR_MQTT_OUTPUT_POWER), "power", "measurement", "W",
                          "{{ value_json.power.output_power }}");
    ok &= publishSensorDiscovery("power_battery_voltage", I18n::get(STR_MQTT_BATT_VOLTAGE_ADC), "voltage", "measurement", "mV",
                          "{{ value_json.power.battery_voltage }}");
    ok &= publishSensorDiscovery("power_battery_current", I18n::get(STR_MQTT_BATT_CURRENT_ADC), "current", "measurement", "mA",
                          "{{ value_json.power.battery_current }}");

    ok &= publishBinarySensorDiscovery("ac_present", I18n::get(STR_MQTT_AC_POWER), "power",
                          "{{ 'true' if value_json.power.ac_present == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("charger_enabled", I18n::get(STR_MQTT_CHARGER_ENABLED), "plug",
                          "{{ 'true' if value_json.power.charger_enabled == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("balancing_active", I18n::get(STR_MQTT_BALANCING_ACTIVE), "running",
                          "{{ 'true' if value_json.bms.balancing_active == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("wifi_connected", I18n::get(STR_MQTT_WIFI_CONNECTED), "connectivity",
                          "{{ 'true' if value_json.system.wifi_connected == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("bms_fault", I18n::get(STR_MQTT_BMS_FAULT), "problem",
                          "{{ 'fault' if value_json.bms.fault_type != 'None' else 'None' }}", true);
    ok &= publishBinarySensorDiscovery("power_fault", I18n::get(STR_MQTT_POWER_FAULT), "problem",
                          "{{ 'fault' if value_json.power.fault_type != 'None' else 'None' }}", true);
    ok &= publishBinarySensorDiscovery("emergency_shutdown", I18n::get(STR_MQTT_EMERGENCY_SHUTDOWN), "problem",
                          "{{ 'true' if value_json.system.emergency_shutdown == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("protection_over_current", I18n::get(STR_MQTT_PROT_OVER_CURRENT), "problem",
                          "{{ 'true' if value_json.protection.over_current == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("protection_over_temp", I18n::get(STR_MQTT_PROT_OVER_TEMP), "problem",
                          "{{ 'true' if value_json.protection.over_temp == true else 'false' }}");
    ok &= publishBinarySensorDiscovery("protection_short_circuit", I18n::get(STR_MQTT_PROT_SHORT_CIRCUIT), "problem",
                          "{{ 'true' if value_json.protection.short_circuit == true else 'false' }}");

    ok &= publishSensorDiscovery("system_uptime", I18n::get(STR_MQTT_SYSTEM_UPTIME), "duration", "measurement", "s",
                          "{{ value_json.system.uptime }}");
    ok &= publishSensorDiscovery("system_board_temperature", I18n::get(STR_MQTT_BOARD_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.board_temperature }}");
    ok &= publishSensorDiscovery("system_environment_temperature", I18n::get(STR_MQTT_ENV_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.environment_temperature }}");
    ok &= publishSensorDiscovery("system_board_temperature_sht", I18n::get(STR_MQTT_SHT_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.board_temperature_sht }}");
    ok &= publishSensorDiscovery("system_board_humidity", I18n::get(STR_MQTT_SHT_HUMID), "humidity", "measurement", "%",
                          "{{ value_json.system.board_humidity }}");
    ok &= publishSensorDiscovery("system_wifi_rssi", I18n::get(STR_MQTT_WIFI_RSSI), "signal_strength", "measurement", "dBm",
                          "{{ value_json.system.wifi_rssi }}");
    ok &= publishSensorDiscovery("system_firmware_version", I18n::get(STR_MQTT_FIRMWARE_VERSION), nullptr, nullptr, nullptr,
                          "{{ value_json.system.firmware_version }}");
    ok &= publishSensorDiscovery("system_power_mode", I18n::get(STR_MQTT_POWER_MODE), nullptr, nullptr, nullptr,
                          "{{ value_json.system.power_mode }}");
    ok &= publishSensorDiscovery("system_overall_status", I18n::get(STR_MQTT_OVERALL_STATUS), nullptr, nullptr, nullptr,
                          "{{ value_json.system.overall_status }}");
    ok &= publishSensorDiscovery("system_wifi_ssid", I18n::get(STR_MQTT_WIFI_SSID), nullptr, nullptr, nullptr,
                          "{{ value_json.system.wifi_ssid }}");

    ok &= publishNumberDiscovery("led_brightness", I18n::get(STR_MQTT_LED_BRIGHTNESS),
                          "command/led_brightness/set", 0, 100, 1, "%",
                          "{{ value_json.config.led_brightness }}");
    ok &= publishNumberDiscovery("buzzer_volume", I18n::get(STR_MQTT_BUZZER_VOLUME),
                          "command/buzzer_volume/set", 0, 100, 1, "%",
                          "{{ value_json.config.buzzer_volume }}");
    ok &= publishSelectDiscovery("hid_report_mode", I18n::get(STR_MQTT_HID_REPORT_MODE),
                          "command/hid_report_mode/set", "mAh,mWh,%",
                          "{{ value_json.config.hid_report_mode }}");
    return ok;
}

bool MQTTService::publishSensorDiscovery(const char *id, const char *name, const char *dc, const char *sc,
                                         const char *unit, const char *tpl) {
    return discover(Kind::sensor, id, name, tpl, dc, sc, unit);
}

bool MQTTService::publishBinarySensorDiscovery(const char *id, const char *name, const char *dc, const char *tpl, bool fault) {
    return discover(Kind::binary, id, name, tpl, dc, nullptr, nullptr, nullptr, nullptr, 0, 0, 0, fault);
}

bool MQTTService::publishSwitchDiscovery(const char *id, const char *name, const char *command, const char *tpl) {
    return discover(Kind::toggle, id, name, tpl, nullptr, nullptr, nullptr, command);
}

bool MQTTService::publishNumberDiscovery(const char *id, const char *name, const char *command, int min, int max,
                                         int step, const char *unit, const char *tpl) {
    return discover(Kind::number, id, name, tpl, nullptr, nullptr, unit, command, nullptr, min, max, step);
}

bool MQTTService::publishSelectDiscovery(const char *id, const char *name, const char *command, const char *options, const char *tpl) {
    return discover(Kind::select, id, name, tpl, nullptr, nullptr, nullptr, command, options);
}

void MQTTService::sendCustom() {
    Entity request;
    if (xQueueReceive(custom_, &request, 0) != pdTRUE) return;
    auto field = [&](unsigned i) -> const char * {
        return request.offsets[i] ? request.text + request.offsets[i] : nullptr;
    };
    discover(request.kind, field(0), field(1), field(2), field(3), field(4), field(5), field(6), field(7),
             request.min, request.max, request.step, request.fault);
}

bool MQTTService::discover(Kind kind, const char *id, const char *name, const char *tpl, const char *dc, const char *sc,
                           const char *unit, const char *command, const char *options, int min, int max, int step, bool fault) {
    if (!id || !isConnected()) return false;
    if (xTaskGetCurrentTaskHandle() != worker_) {
        Entity request{kind, min, max, step, fault, {}, {}};
        size_t used = 1;
        const char *fields[] = {id, name, tpl, dc, sc, unit, command, options};
        for (unsigned i = 0; i < 8; ++i) {
            if (!fields[i]) continue;
            const size_t n = strnlen(fields[i], sizeof(request.text) - used) + 1;
            if (n > sizeof(request.text) - used) return false;
            request.offsets[i] = used;
            memcpy(request.text + used, fields[i], n);
            used += n;
        }
        return xQueueSend(custom_, &request, 0) == pdTRUE;
    }
    if (batch_) {
        const auto index = entity_++;
        if (index < cursor_) return true;
        if (index != cursor_ || esp_mqtt_client_get_outbox_size(client_) >= 4096) return false;
    }
    static constexpr const char *domains[] = {"sensor", "binary_sensor", "switch", "number", "select"};
    notify::Json json;
    auto *root = json.root();
    if (name) json.add(root, "name", name);
    if (dc) json.add(root, "device_class", dc);
    if (sc) json.add(root, "state_class", sc);
    if (unit) json.add(root, "unit_of_measurement", unit);
    if (command) {
        json.add(root, "command_topic", (device_ + "/" + command).c_str());
        json.add(root, "retain", true);
    }
    if (kind == Kind::binary) {
        json.add(root, "payload_on", fault ? "fault" : "true");
        json.add(root, "payload_off", fault ? "None" : "false");
    } else if (kind == Kind::toggle) {
        json.add(root, "payload_on", true);
        json.add(root, "payload_off", false);
    } else if (kind == Kind::number) {
        json.add(root, "min", min);
        json.add(root, "max", max);
        json.add(root, "step", step);
    } else if (kind == Kind::select) {
        auto *opts = json.array(root, "options");
        while (options && *options) {
            const auto n = std::strcspn(options, ",");
            json.string(opts, std::string(options, n).c_str());
            options += n;
            if (*options) ++options;
        }
    }
    json.add(root, "value_template", tpl ? tpl : "{{ value_json.value }}");
    json.add(root, "state_topic", (device_ + "/state").c_str());
    json.add(root, "unique_id", (device_ + "-" + id).c_str());
    auto *dev = json.object(root, "device");
    json.string(json.array(dev, "identifiers"), device_.c_str());
    json.add(dev, "name", "UPS");
    json.add(dev, "manufacturer", "OpenUPS");
    json.add(dev, "model", "ESP32-S3");
    json.add(dev, "sw_version", FIRMWARE_ID_TAG);
    esp_netif_ip_info_t info{};
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK) {
        char url[32];
        snprintf(url, sizeof(url), "http://" IPSTR "/", IP2STR(&info.ip));
        json.add(dev, "configuration_url", url);
    }
    json.add(json.object(root, "availability"), "topic", (device_ + "/availability").c_str());
    const auto topic = std::string("homeassistant/") + domains[static_cast<size_t>(kind)] + "/" + device_ + "/" + id + "/config";
    const auto body = json.render();
    if (body.empty()) return false;
    if (!batch_) return esp_mqtt_client_publish(client_, topic.c_str(), body.c_str(), body.size(), 0, 1) >= 0;
    if (esp_mqtt_client_enqueue(client_, topic.c_str(), body.c_str(), body.size(), 0, 1, true) < 0) return false;
    ++cursor_;
    return true;
}

bool MQTTService::sendSnapshot() {
    if (!isConnected()) return false;
    const auto *m_state = &latest_;
    notify::Json json;
    auto *root = json.root();
    auto *bms = json.object(root, "bms");
    json.add(bms, "soc", m_state->bms.soc);
    json.add(bms, "soh", m_state->bms.soh);
    json.add(bms, "chemistry", getChemistryLimits((BatteryChemistry_t)m_state->bms.chemistry).name);
    json.add(bms, "voltage", m_state->bms.voltage);
    json.add(bms, "current", m_state->bms.current);
    json.add(bms, "temperature", m_state->bms.temperature);
    json.add(bms, "capacity_remaining", m_state->bms.capacity_remaining);
    json.add(bms, "cycle_count", m_state->bms.cycle_count);
    json.add(bms, "cell_1", m_state->bms.cell_voltages[0]);
    json.add(bms, "cell_2", m_state->bms.cell_voltages[1]);
    json.add(bms, "cell_3", m_state->bms.cell_voltages[2]);
    json.add(bms, "cell_4", m_state->bms.cell_voltages[3]);
    json.add(bms, "cell_5", m_state->bms.cell_voltages[4]);
    json.add(bms, "cell_min", m_state->bms.cell_voltage_min);
    json.add(bms, "cell_max", m_state->bms.cell_voltage_max);
    json.add(bms, "cell_avg", m_state->bms.cell_voltage_avg);
    json.add(bms, "balancing_active", m_state->bms.balancing_active);
    json.add(bms, "is_connected", m_state->bms.is_connected);
    json.add(bms, "self_consumption", m_state->self_consumption_mA);
    json.add(bms, "fault_type", getBmsFaultString(m_state->bms.fault_type));

    auto *ir_arr = json.array(bms, "cell_ir");
    for (int i = 0; i < 5; i++) {
        json.number(ir_arr, std::round(m_state->bms.cell_internal_resistance[i] * 10.0) / 10.0);
    }
    json.add(bms, "ir_sample_count", m_state->bms.ir_sample_count);

    auto *power = json.object(root, "power");
    json.add(power, "input_voltage", m_state->power.input_voltage);
    json.add(power, "input_current", m_state->power.input_current);
    json.add(power, "output_power", m_state->power.output_power);
    json.add(power, "battery_voltage", m_state->power.battery_voltage);
    json.add(power, "battery_current", m_state->power.battery_current);
    json.add(power, "ac_present", m_state->power.ac_present);
    json.add(power, "charger_enabled", m_state->power.charger_enabled);
    json.add(power, "fault_type", getPowerFaultString(m_state->power.fault_type));

    auto *system = json.object(root, "system");
    json.add(system, "uptime", m_state->system.uptime);
    json.add(system, "board_temperature", m_state->system.board_temperature);
    json.add(system, "environment_temperature", m_state->system.environment_temperature);
    json.add(system, "board_temperature_sht", m_state->system.board_temperature_sht);
    json.add(system, "board_humidity", m_state->system.board_humidity);
    json.add(system, "wifi_connected", m_state->system.wifi_connected);
    json.add(system, "wifi_rssi", m_state->system.wifi_rssi);
    json.add(system, "wifi_ssid", m_state->system.wifi_ssid);
    json.add(system, "firmware_version", m_state->system.firmware_version);
    json.add(system, "power_mode", getPowerModeString(m_state->power_mode));
    json.add(system, "overall_status", getOverallStatusString(m_state->overall_status));
    json.add(system, "emergency_shutdown", m_state->emergency_shutdown);

    auto *prot = json.object(root, "protection");
    json.add(prot, "over_current", m_state->over_current_protection);
    json.add(prot, "over_temp", m_state->over_temp_protection);
    json.add(prot, "short_circuit", m_state->short_circuit_protection);

    const auto &controls = latest_.controls;
    auto *cfg = json.object(root, "config");
    json.add(cfg, "led_brightness", controls.led_brightness);
    json.add(cfg, "buzzer_enabled", controls.buzzer_enabled);
    json.add(cfg, "buzzer_volume", controls.buzzer_volume);
    json.add(cfg, "hid_report_mode", getHidReportModeString(controls.hid_report_mode));
    return publish("state", json.render(), 1, false);
}

const char* MQTTService::getHidReportModeString(uint8_t mode) const {
    switch (mode) {
        case 0: return "mAh";
        case 1: return "mWh";
        case 2: return "%";
        default: return "unknown";
    }
}

const char* MQTTService::getBmsFaultString(uint8_t fault) const {
    switch (fault) {
        case BMS_FAULT_NONE: return "None";
        case BMS_FAULT_OVER_VOLTAGE: return "Over Voltage";
        case BMS_FAULT_UNDER_VOLTAGE: return "Under Voltage";
        case BMS_FAULT_OVER_CURRENT: return "Over Current";
        case BMS_FAULT_SHORT_CIRCUIT: return "Short Circuit";
        case BMS_FAULT_OVER_TEMP: return "Over Temperature";
        case BMS_FAULT_CHIP_ERROR: return "Chip Error";
        case BMS_FAULT_PASSIVE_SHUTDOWN: return "Passive Shutdown";
        default: return "Unknown";
    }
}

const char* MQTTService::getPowerFaultString(uint8_t fault) const {
    switch (fault) {
        case POWER_FAULT_NONE: return "None";
        case POWER_FAULT_CHIP_ERROR: return "Chip Error";
        case POWER_FAULT_OVER_CURRENT: return "Over Current";
        case POWER_FAULT_OVER_TEMPERATURE: return "Over Temperature";
        case POWER_FAULT_INPUT_OVERVOLTAGE: return "Input Overvoltage";
        case POWER_FAULT_INPUT_UNDERVOLTAGE: return "Input Undervoltage";
        case POWER_FAULT_BATTERY_OVERVOLTAGE: return "Battery Overvoltage";
        case POWER_FAULT_BATTERY_UNDERVOLTAGE: return "Battery Undervoltage";
        case POWER_FAULT_SHORT_CIRCUIT: return "Short Circuit";
        case POWER_FAULT_CHARGE_TIMEOUT: return "Charge Timeout";
        case POWER_FAULT_I2C_COMMUNICATION: return "I2C Communication Error";
        default: return "Unknown";
    }
}

const char* MQTTService::getPowerModeString(uint8_t mode) const {
    switch (mode) {
        case POWER_MODE_AC: return "AC";
        case POWER_MODE_BATTERY: return "Battery";
        case POWER_MODE_HYBRID: return "Hybrid";
        case POWER_MODE_CHARGING: return "Charging";
        default: return "Unknown";
    }
}

const char* MQTTService::getOverallStatusString(uint8_t status) const {
    switch (status) {
        case OVERALL_STATUS_NORMAL: return "Normal";
        case OVERALL_STATUS_WARNING: return "Warning";
        case OVERALL_STATUS_FAULT: return "Fault";
        default: return "Unknown";
    }
}
