#pragma once
#include "data_structures.h"
#include <cmath>

namespace protection {
enum Severity : uint8_t { Init, Normal, Warning, Critical };
inline Severity severity(const System_Global_State &s, bool mismatch) {
    if (!s.bms.is_connected || !s.power.bq24780s_connected || s.bms.fault_type!=BMS_FAULT_NONE || s.short_circuit_protection) return Critical;
    if (s.power.fault_type!=POWER_FAULT_NONE || s.over_current_protection || s.over_temp_protection || mismatch) return Warning;
    return Normal;
}
class Recovery {
    Severity pending=Init;
    uint32_t since=0;
    uint8_t samples=0;
public:
    Severity update(Severity state,Severity target,uint32_t now) {
        if (target>=state) {
            pending=Init;
            return target;
        }
        if (pending!=target) {
            pending=target;
            samples=1;
            since=now;
            return state;
        }
        if (samples<5) ++samples;
        if (now-since<2000 || samples<5) return state;
        pending=Init;
        return target;
    }
};
enum class Discharge { Hold, Disable, Enable };
inline Discharge discharge(const System_Global_State &s, float stop, bool disabled, bool &alarm, bool ready=true, Severity fsm=Normal) {
    if (!ready) return Discharge::Hold;
    if (!s.bms.is_connected || !std::isfinite(s.bms.soc) || s.bms.soc<0 || s.bms.soc>100 || !std::isfinite(stop) || stop<0 || stop>100) return Discharge::Hold;
    const float resume=std::fmin(stop*1.5f,100.0f);
    if (!s.power.ac_present) {
        if (s.bms.soc<=resume) alarm=true;
        if (!disabled && s.bms.soc<=stop) return Discharge::Disable;
    } else if (s.power.bq24780s_connected) {
        alarm=false;
        if (disabled && s.bms.soc>=resume && fsm==Normal && severity(s,false)==Normal) return Discharge::Enable;
    }
    return Discharge::Hold;
}
}
