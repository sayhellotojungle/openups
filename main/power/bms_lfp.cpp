#include "bms_lfp.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include <math.h>
#include "debug.h"

#include "power_logic.h"

float BMS_LFP::ocvToSoc(uint16_t cell_mv) const {
    return power_logic::lfpSoc(cell_mv);
}

bool BMS_LFP::isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const {
    return power_logic::lfpFull(s.cell_voltage_max, s.cell_voltage_min, s.current,
                                cutoff_mA, millis(), taper_start_ms_);
}

static const float LFP_DEFAULT_IR_MOHM = 25.0f;

bool BMS_LFP::isEmptyAnchor(const BMS_State& s, float cutoff_mA) const {
    if (s.current >= 0 || s.cell_voltage_min >= 2800) return false;
    if (std::abs(s.current) < cutoff_mA) return true;
    const float* ir = getInternalResistance();
    for (uint8_t i = 0; i < config_.cell_count && i < 5; ++i) {
        const float r = (ir[i] > 0.5f && ir[i] < 500.0f) ? ir[i] : LFP_DEFAULT_IR_MOHM;
        if (s.cell_voltages[i] + fabsf(s.current) * r / 1000.0f < 2750.0f) return true;
    }
    return false;
}

float BMS_LFP::emptyAnchorSoc(const BMS_State& s) const {
    float cutoff = config_.nominal_capacity_mAh / 20.0f;

    return (std::abs(s.current) < cutoff) ? 0.0f : 5.0f;
}

void BMS_LFP::fuseSoc(BMS_State& bmsState, float soc_coulomb, float q_max) {
    float cutoff_current = config_.nominal_capacity_mAh / 20.0f;

    if (isFullChargeAnchor(bmsState, cutoff_current)) {
        current_remaining_capacity = q_max;
        last_stable_soc_ = 100.0f;
        DBG.println("BMS_LFP: SOC anchored to 100% (taper 60s)");
        return;
    }
    if (isEmptyAnchor(bmsState, cutoff_current)) {
        float anchor_soc = fminf(emptyAnchorSoc(bmsState), soc_coulomb);
        current_remaining_capacity = q_max * anchor_soc / 100.0f;
        last_stable_soc_ = anchor_soc;
        DBG.printf("BMS_LFP: SOC anchored to %.0f%% (empty)\n", anchor_soc);
        return;
    }

    bool quiescent_long = is_quiescent_ && !bmsState.balancing_active && quiescent_start_time_ > 0 &&
                          (millis() - quiescent_start_time_ >= 30UL * 60UL * 1000UL);
    bool diff_ok = (bmsState.cell_voltage_max - bmsState.cell_voltage_min) < 30;
    float soc_voltage = (quiescent_long && diff_ok) ? calculateSOC_Voltage(bmsState) : -1.0f;

    if (soc_voltage >= 0.0f) {
        float diff = soc_voltage - soc_coulomb;

        bool top_region = (bmsState.cell_voltage_avg >= 3350);
        if (( top_region && diff < 0.0f) ||
            (!top_region && diff > 0.0f)) {
            diff = 0.0f;
        }

        if (!top_region && diff < -2.0f && !bottom_snap_done_) {
            current_remaining_capacity = q_max * soc_voltage / 100.0f;
            bottom_snap_done_ = true;
            soc_error_est_pct_ = 3.0f;
            DBG.printf("BMS_LFP: bottom OCV snap %.1f%% -> %.1f%%\n",
                soc_coulomb, soc_voltage);
        } else if (fabsf(diff) > 2.0f) {
            float convergence_rate = 0.002f;
            float delta_cap = (diff / 100.0f) * q_max * convergence_rate;
            current_remaining_capacity += delta_cap;
            current_remaining_capacity = std::clamp<double>(current_remaining_capacity, 0.0, q_max);
        }
        last_stable_soc_ = (current_remaining_capacity / q_max) * 100.0f;
    } else {

        if (!is_quiescent_) bottom_snap_done_ = false;
        last_stable_soc_ = std::clamp(soc_coulomb, 0.0f, 100.0f);
    }
}

void BMS_LFP::settleAnchorSoh(bool ending_at_full) {
    bool valid_pair = (ending_at_full  && last_anchor_ == ANCHOR_EMPTY) ||
                      (!ending_at_full && last_anchor_ == ANCHOR_FULL);
    if (!valid_pair) return;

    float q_actual = ending_at_full ? cc_accumulated_raw_mAh_ : -cc_accumulated_raw_mAh_;
    float q_nominal = (float)config_.nominal_capacity_mAh;

    if (!(q_actual >= 0.3f * q_nominal && q_actual <= 1.2f * q_nominal)) {
        DBG.printf("BMS_LFP: anchor SOH discarded (Q_act=%.0f)\n", q_actual);
        return;
    }

    float soh_calc = (q_actual / q_nominal) * 100.0f;
    float soh_new = std::clamp(0.7f * stats_.soh + 0.3f * soh_calc, 40.0f, 100.0f);
    DBG.printf("BMS_LFP: Q_act=%.1f SOH_calc=%.1f%% -> SOH=%.1f%%\n",
        q_actual, soh_calc, soh_new);
    stats_.soh = soh_new;

}

void BMS_LFP::onFullChargeAnchor(BMS_State& s) {

    uint16_t diff = s.cell_voltage_max - s.cell_voltage_min;
    if (diff > 80) {
        DBG.printf("BMS_LFP: TIP top imbalance %umV (>80mV), check cells/IR\n", diff);
        last_anchor_ = ANCHOR_NONE;
        return;
    }
    if (s.balancing_active || s.temperature < 15 || s.temperature > 35) {
        last_anchor_ = ANCHOR_NONE;
        return;
    }
    settleAnchorSoh(true);
    last_anchor_ = ANCHOR_FULL;
}

void BMS_LFP::onEmptyDischargeAnchor(BMS_State& s) {
    if (s.temperature < 15 || s.temperature > 35 || emptyAnchorSoc(s) > 0) {
        last_anchor_ = ANCHOR_NONE;
        return;
    }
    settleAnchorSoh(false);
    last_anchor_ = ANCHOR_EMPTY;
}
