#include "webhook_manager.h"
#include "i18n.h"

float WebhookManager::getTriggerValue(uint8_t source, const System_Global_State& state) {
    switch (source) {
        case WH_VALUE_TEMPERATURE:   return state.bms.temperature;
        case WH_VALUE_CURRENT:       return (float)state.bms.current;
        case WH_VALUE_VOLTAGE:       return (float)state.bms.voltage;
        case WH_VALUE_SOC:           return state.bms.soc;
        case WH_VALUE_SOH:           return state.bms.soh;
        case WH_VALUE_INPUT_VOLTAGE: return (float)state.power.input_voltage;
        case WH_VALUE_BOARD_TEMP:    return state.system.board_temperature;
        default:                     return 0.0f;
    }
}

uint8_t WebhookManager::getTriggerState(uint8_t source, const System_Global_State& state) {
    switch (source) {
        case WH_STATE_AC_POWER:   return state.power.ac_present ? 1 : 0;
        case WH_STATE_CHARGER:    return state.power.charger_enabled ? 1 : 0;
        case WH_STATE_BMS_FAULT:  return (uint8_t)state.bms.fault_type;
        case WH_STATE_POWER_FAULT: return (uint8_t)state.power.fault_type;
        case WH_STATE_FSM_STATE:  return currentFsmState_;
        case WH_STATE_POWER_MODE: return state.power_mode;
        case WH_STATE_EMERGENCY:  return state.emergency_shutdown ? 1 : 0;
        case WH_STATE_BALANCING:  return state.bms.balancing_active ? 1 : 0;
        default:                  return 0;
    }
}
static const char* whBmsFaultString(uint8_t value) {
    switch (value) {
        case BMS_FAULT_OVER_VOLTAGE:    return I18n::get(STR_WH_F_BMS_OV);
        case BMS_FAULT_UNDER_VOLTAGE:   return I18n::get(STR_WH_F_BMS_UV);
        case BMS_FAULT_OVER_CURRENT:    return I18n::get(STR_WH_F_BMS_OC);
        case BMS_FAULT_SHORT_CIRCUIT:   return I18n::get(STR_WH_F_BMS_SC);
        case BMS_FAULT_OVER_TEMP:       return I18n::get(STR_WH_F_BMS_OT);
        case BMS_FAULT_CHIP_ERROR:      return I18n::get(STR_WH_F_BMS_CHIP);
        case BMS_FAULT_PASSIVE_SHUTDOWN:return I18n::get(STR_WH_F_BMS_PASSIVE);
        case BMS_FAULT_NONE:            return I18n::get(STR_WH_ST_BMS_NORMAL);
        default:                        return I18n::get(STR_WH_ST_BMS_FAULT);
    }
}

static const char* whPowerFaultString(uint8_t value) {
    switch (value) {
        case POWER_FAULT_CHIP_ERROR:           return I18n::get(STR_WH_F_PWR_CHIP);
        case POWER_FAULT_OVER_CURRENT:         return I18n::get(STR_WH_F_PWR_OC);
        case POWER_FAULT_OVER_TEMPERATURE:     return I18n::get(STR_WH_F_PWR_OT);
        case POWER_FAULT_INPUT_OVERVOLTAGE:    return I18n::get(STR_WH_F_PWR_IN_OV);
        case POWER_FAULT_INPUT_UNDERVOLTAGE:   return I18n::get(STR_WH_F_PWR_IN_UV);
        case POWER_FAULT_BATTERY_OVERVOLTAGE:  return I18n::get(STR_WH_F_PWR_BAT_OV);
        case POWER_FAULT_BATTERY_UNDERVOLTAGE: return I18n::get(STR_WH_F_PWR_BAT_UV);
        case POWER_FAULT_SHORT_CIRCUIT:        return I18n::get(STR_WH_F_PWR_SC);
        case POWER_FAULT_CHARGE_TIMEOUT:       return I18n::get(STR_WH_F_PWR_TIMEOUT);
        case POWER_FAULT_I2C_COMMUNICATION:    return I18n::get(STR_WH_F_PWR_I2C);
        case POWER_FAULT_NONE:                 return I18n::get(STR_WH_ST_PWR_NORMAL);
        default:                               return I18n::get(STR_WH_ST_PWR_FAULT);
    }
}

const char* WebhookManager::getStateString(uint8_t source, uint8_t value) {
    switch (source) {
        case WH_STATE_AC_POWER:   return value ? I18n::get(STR_WH_ST_AC_ON) : I18n::get(STR_WH_ST_AC_OFF);
        case WH_STATE_CHARGER:    return value ? I18n::get(STR_WH_ST_CHG_ON) : I18n::get(STR_WH_ST_CHG_OFF);
        case WH_STATE_BMS_FAULT:  return whBmsFaultString(value);
        case WH_STATE_POWER_FAULT: return whPowerFaultString(value);
        case WH_STATE_FSM_STATE:
            switch (value) {
                case 0: return I18n::get(STR_WH_ST_FSM_INIT);
                case 1: return I18n::get(STR_WH_ST_FSM_NORMAL);
                case 2: return I18n::get(STR_WH_ST_FSM_WARNING);
                case 3: return I18n::get(STR_WH_ST_FSM_CRITICAL);
                default: return I18n::get(STR_WH_ST_UNKNOWN);
            }
        case WH_STATE_POWER_MODE:
            switch (value) {
                case 0: return I18n::get(STR_WH_ST_PM_AC);
                case 1: return I18n::get(STR_WH_ST_PM_BATTERY);
                case 2: return I18n::get(STR_WH_ST_PM_HYBRID);
                case 3: return I18n::get(STR_WH_ST_PM_CHARGING);
                default: return I18n::get(STR_WH_ST_UNKNOWN);
            }
        case WH_STATE_EMERGENCY:  return value ? I18n::get(STR_WH_ST_EMERGENCY) : I18n::get(STR_WH_ST_FSM_NORMAL);
        case WH_STATE_BALANCING:  return value ? I18n::get(STR_WH_ST_BALANCING) : I18n::get(STR_WH_ST_BAL_STOP);
        default:                  return I18n::get(STR_WH_ST_UNKNOWN);
    }
}
