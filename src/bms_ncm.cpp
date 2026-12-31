#include "bms_ncm.h"
#include <Arduino.h>
#include "debug.h"

// OCV-SOC lookup table (NCM, 密集采样)
// 基于实际NCM电池放电曲线，中段(20-80%)每3-5%一个点，底部加密
static const uint16_t OCV_SOC_TABLE[][2] = {
    //  mV     SOC%
    {4200,   100},
    {4185,    98},
    {4170,    97},
    {4150,    96},
    {4125,    93},
    {4100,    91},
    {4075,    89},
    {4050,    87},
    {4025,    84},
    {4000,    82},
    {3959,    79},
    {3955,    78},
    {3930,    76},
    {3906,    73},
    {3883,    71},
    {3861,    68},
    {3852,    67},
    {3843,    66},
    {3835,    65},
    {3813,    63},
    {3780,    59},
    {3761,    56},
    {3753,    55},
    {3735,    53},
    {3729,    52},
    {3701,    48},
    {3682,    45},
    {3672,    44},
    {3664,    43},
    {3656,    42},
    {3649,    41},
    {3633,    37},
    {3620,    33},
    {3618,    32},
    {3612,    30},
    {3610,    29},
    {3603,    26},
    {3593,    22},
    {3590,    21},
    {3565,    18},
    {3540,    15},
    {3510,    12},
    {3480,    10},
    {3415,     7},
    {3350,     5},
    {3250,     3},
    {3150,     2},
    {3060,     1},
    {3000,     0}
};
static const int OCV_TABLE_SIZE = sizeof(OCV_SOC_TABLE) / sizeof(OCV_SOC_TABLE[0]);

float BMS_NCM::ocvToSoc(uint16_t cell_mv) const {
    if (cell_mv <= OCV_SOC_TABLE[OCV_TABLE_SIZE - 1][0]) return 0.0f;
    if (cell_mv >= OCV_SOC_TABLE[0][0]) return 100.0f;

    for (int i = 0; i < OCV_TABLE_SIZE - 1; i++) {
        uint16_t v1 = OCV_SOC_TABLE[i][0];
        uint16_t soc1 = OCV_SOC_TABLE[i][1];
        uint16_t v2 = OCV_SOC_TABLE[i+1][0];
        uint16_t soc2 = OCV_SOC_TABLE[i+1][1];
        if (cell_mv >= v2 && cell_mv <= v1) {
            float soc = soc2 + (cell_mv - v2) * (soc1 - soc2) / (float)(v1 - v2);
            return constrain(soc, 0.0f, 100.0f);
        }
    }
    return -1.0f;
}

// 满充：最高单体 >4150mV 且 0 < I < C/20（CV taper）
bool BMS_NCM::isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const {
    return s.cell_voltage_max > 4150 && s.current > 0 && s.current < cutoff_mA;
}

// 放空：最低单体 <3000mV 且放电小电流
bool BMS_NCM::isEmptyAnchor(const BMS_State& s, float cutoff_mA) const {
    return s.cell_voltage_min < 3000 && s.current < 0 && abs(s.current) < cutoff_mA;
}

void BMS_NCM::fuseSoc(BMS_State& bmsState, float soc_coulomb, float q_max) {
    float soc_voltage = calculateSOC_Voltage(bmsState);
    float cutoff_current = config_.nominal_capacity_mAh / 20.0f;

    // 满充锚定：高压 + 小电流充电
    if (isFullChargeAnchor(bmsState, cutoff_current)) {
        current_remaining_capacity = q_max;
        last_stable_soc_ = 100.0f;
        DBG.println(F("BMS: SOC anchored to 100% (CV taper)"));
    }
    // 放空锚定：低压 + 小电流放电
    else if (isEmptyAnchor(bmsState, cutoff_current)) {
        current_remaining_capacity = 0;
        last_stable_soc_ = 0.0f;
        DBG.println(F("BMS: SOC anchored to 0% (cutoff)"));
    }
    // 低电流时用电压收敛
    else if (abs(bmsState.current) < cutoff_current && soc_voltage > 0) {
        float diff = soc_voltage - soc_coulomb;
        if (abs(diff) > 2.0f) {
            float convergence_rate = 0.02f;  // 2% per update
            float delta_cap = (diff / 100.0f) * q_max * convergence_rate;
            current_remaining_capacity += delta_cap;
            current_remaining_capacity = constrain(current_remaining_capacity, 0.0f, q_max);
        }
        // NCM全程OCV可信，电压收敛持续压制真实误差——预算随之衰减，
        // 下限3%（OCV法自身精度），避免误报校准建议
        if (soc_error_est_pct_ > 3.0f) {
            soc_error_est_pct_ = 3.0f + (soc_error_est_pct_ - 3.0f) * 0.98f;
        }
        last_stable_soc_ = (current_remaining_capacity / q_max) * 100.0f;
    }
    // 充放电中，信任库仑计
    else {
        last_stable_soc_ = constrain(soc_coulomb, 0.0f, 100.0f);
    }
}

void BMS_NCM::updateTemporarySOH(BMS_State& bmsState) {
    uint16_t voltage_diff = bmsState.cell_voltage_max - bmsState.cell_voltage_min;

    // 压差迟滞：进入阈值50mV，退出阈值40mV，避免在临界点反复切换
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

    // 电压无效时，使用原始SOH
    if (soc_min < 0 || soc_max < 0) {
        bmsState.temporary_soh = stats_.soh;
        return;
    }

    float charge_space = 1.0f - (soc_max / 100.0f);
    float discharge_space = soc_min / 100.0f;
    float effective_capacity_ratio = charge_space + discharge_space;

    bmsState.temporary_soh = stats_.soh * effective_capacity_ratio;
}
