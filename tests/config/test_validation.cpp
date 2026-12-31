#include "fake.h"
#include "config_manager.h"
#include "i18n.h"
#include <limits>

void I18n::loadLanguage() {}
bool ConfigManager::clearWebhookFiles() { return true; }

int main() {
    ConfigManager manager;
    assert(manager.loadConfiguration());
    Configuration sys{};
    BMS_Config_t b{};
    Power_Config_t p{};
    ConfigCommitResult result{};
    manager.snapshotConfigurations(sys, b, p);
    assert(manager.commitConfiguration(sys, b, p, result));
    const auto original = db;
    auto reject = [&](auto field, auto value) {
        auto candidate = b;
        candidate.*field = value;
        assert(!manager.commitConfiguration(sys, candidate, p, result));
        assert(!result.persistence_failed && db == original);
    };
    reject(&BMS_Config_t::chemistry, 255);
    reject(&BMS_Config_t::chemistry, CHEM_LFP);
    reject(&BMS_Config_t::cell_ov_threshold, 4501);
    reject(&BMS_Config_t::cell_ov_recover, 3999);
    reject(&BMS_Config_t::cell_ov_recover, b.cell_ov_threshold);
    reject(&BMS_Config_t::cell_uv_threshold, 2499);
    reject(&BMS_Config_t::cell_uv_recover, 3301);
    reject(&BMS_Config_t::cell_uv_recover, b.cell_uv_threshold);
    reject(&BMS_Config_t::max_charge_current, 0);
    reject(&BMS_Config_t::max_discharge_current, 0);
    reject(&BMS_Config_t::short_circuit_threshold, 0);
    reject(&BMS_Config_t::short_circuit_threshold, b.max_discharge_current);
    reject(&BMS_Config_t::short_circuit_threshold, 30001);
    reject(&BMS_Config_t::temp_overheat_threshold, 81);
    reject(&BMS_Config_t::balancing_voltage_diff, std::numeric_limits<float>::quiet_NaN());

    auto rejectPower = [&](auto field, auto value) {
        auto candidate = p;
        candidate.*field = value;
        assert(!manager.commitConfiguration(sys, b, candidate, result));
        assert(!result.persistence_failed && db == original);
    };
    rejectPower(&Power_Config_t::max_charge_current, 0);
    rejectPower(&Power_Config_t::max_charge_current, 63);
    rejectPower(&Power_Config_t::max_charge_current, b.max_charge_current + 1);
    rejectPower(&Power_Config_t::max_discharge_current, 0);
    rejectPower(&Power_Config_t::over_current_threshold, 0);
    rejectPower(&Power_Config_t::charge_voltage_limit, 9999);
    rejectPower(&Power_Config_t::charge_voltage_limit, 12601);
    rejectPower(&Power_Config_t::charge_soc_start, p.charge_soc_stop);
    rejectPower(&Power_Config_t::charge_soc_start, -1);
    rejectPower(&Power_Config_t::charge_soc_stop, 101);
    rejectPower(&Power_Config_t::discharge_soc_stop, 31);
    rejectPower(&Power_Config_t::charge_soc_stop, std::numeric_limits<float>::quiet_NaN());
    rejectPower(&Power_Config_t::charge_temp_low_limit, -21);
    rejectPower(&Power_Config_t::charge_temp_high_limit, 61);
    rejectPower(&Power_Config_t::over_temp_threshold, p.charge_temp_high_limit);
    rejectPower(&Power_Config_t::over_temp_threshold, std::numeric_limits<float>::infinity());

    db.clear();
    p.charge_voltage_limit = 12600;
    nvs_set_blob(1, "sys_config", &sys, sizeof(sys));
    nvs_set_blob(1, "power_config", &p, sizeof(p));
    nvs_set_blob(1, "bms_config", &b, sizeof(b));
    db["bms_config"][0] = 3;
    db["bms_config"][3] = 255;
    assert(!manager.loadConfiguration());
    assert(manager.getBMSConfig()->chemistry == CHEM_NCM);
    assert(manager.getPowerConfig()->charge_voltage_limit == 12600);
    b.cell_count = 4;
    p.charge_voltage_limit = 16600;
    assert(manager.commitConfiguration(sys, b, p, result));
    const auto cellChange = result;
    b = BMS::getDefaultConfig(5, CHEM_LFP);
    p.charge_voltage_limit = 18000;
    assert(manager.commitConfiguration(sys, b, p, result));
    assert(result.restart_required && result.chemistry_changed);
    b.cell_ov_recover = 3601;
    assert(!manager.updateBMSConfig(b));
    b = BMS::getDefaultConfig(5, CHEM_NCM);
    p.charge_voltage_limit = 18251;
    assert(!manager.commitConfiguration(sys, b, p, result));
    p.charge_voltage_limit = 18250;
    assert(manager.commitConfiguration(sys, b, p, result));
    assert(cellChange.restart_required && !cellChange.applied_immediately);
}
