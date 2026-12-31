#pragma once
#include "data_structures.h"

namespace power_logic {
inline bool criticalFault(BMS_Fault_t fault) {
    return fault == BMS_FAULT_SHORT_CIRCUIT || fault == BMS_FAULT_OVER_CURRENT || fault == BMS_FAULT_OVER_TEMP;
}

inline bool chargingBlocked(const System_Global_State& state) {
    return !state.bms.is_connected || !state.power.bq24780s_connected || state.over_temp_protection ||
           state.power.fault_type != POWER_FAULT_NONE ||
           (state.bms.fault_type != BMS_FAULT_NONE && state.bms.fault_type != BMS_FAULT_UNDER_VOLTAGE);
}
}
