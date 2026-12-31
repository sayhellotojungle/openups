#include "bms_ncm.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include "debug.h"

#include "power_logic.h"

float BMS_NCM::ocvToSoc(uint16_t cell_mv) const {
    return power_logic::ncmSoc(cell_mv);
}

bool BMS_NCM::isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const {
    return s.cell_voltage_max > 4150 && s.current > 0 && s.current < cutoff_mA;
}

bool BMS_NCM::isEmptyAnchor(const BMS_State& s, float cutoff_mA) const {
    return s.cell_voltage_min < 3000 && s.current < 0 && std::abs(s.current) < cutoff_mA;
}

void BMS_NCM::fuseSoc(BMS_State& bmsState, float soc_coulomb, float q_max) {
    float soc_voltage = calculateSOC_Voltage(bmsState);
    float cutoff_current = config_.nominal_capacity_mAh / 20.0f;

    if (isFullChargeAnchor(bmsState, cutoff_current)) {
        current_remaining_capacity = q_max;
        last_stable_soc_ = 100.0f;
        DBG.println("BMS: SOC anchored to 100% (CV taper)");
    }

    else if (isEmptyAnchor(bmsState, cutoff_current)) {
        current_remaining_capacity = 0;
        last_stable_soc_ = 0.0f;
        DBG.println("BMS: SOC anchored to 0% (cutoff)");
    }

    else if (std::abs(bmsState.current) < cutoff_current && soc_voltage > 0) {
        float diff = soc_voltage - soc_coulomb;
        if (std::abs(diff) > 2.0f) {
            float convergence_rate = 0.02f;
            float delta_cap = (diff / 100.0f) * q_max * convergence_rate;
            current_remaining_capacity += delta_cap;
            current_remaining_capacity = std::clamp<double>(current_remaining_capacity, 0.0, q_max);
        }

        if (soc_error_est_pct_ > 3.0f) {
            soc_error_est_pct_ = 3.0f + (soc_error_est_pct_ - 3.0f) * 0.98f;
        }
        last_stable_soc_ = (current_remaining_capacity / q_max) * 100.0f;
    }

    else {
        last_stable_soc_ = std::clamp(soc_coulomb, 0.0f, 100.0f);
    }
}

void BMS_NCM::updateTemporarySOH(BMS_State& bmsState) {
    uint16_t voltage_diff = bmsState.cell_voltage_max - bmsState.cell_voltage_min;

    if (temporary_soh_active_) {
        if (voltage_diff < 40) {
            temporary_soh_active_ = false;
            bmsState.temporary_soh = stats_.soh;
            return;
        }
    } else {
        if (voltage_diff < 50) {
            bmsState.temporary_soh = stats_.soh;
            return;
        }
        temporary_soh_active_ = true;
    }

    float soc_min = calculateSOC_FromVoltage(bmsState.cell_voltage_min);
    float soc_max = calculateSOC_FromVoltage(bmsState.cell_voltage_max);

    if (soc_min < 0 || soc_max < 0) {
        bmsState.temporary_soh = stats_.soh;
        return;
    }

    float charge_space = 1.0f - (soc_max / 100.0f);
    float discharge_space = soc_min / 100.0f;
    float effective_capacity_ratio = charge_space + discharge_space;

    bmsState.temporary_soh = stats_.soh * effective_capacity_ratio;
}
