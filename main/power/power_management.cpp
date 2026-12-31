#include "power_logic.h"
#include "battery_chemistry.h"
#include "protection.h"
#include "power_management.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include <math.h>
#include "event_bus.h"
#include "time_utils.h"
#include <time.h>
#include "debug.h"

extern PowerManagement* powerManagement;

PowerManagement::PowerManagement(const Power_Config_t& config, HardwareInterface& hardware)
    : bq24780s_(&hardware.getI2CInterface())
    , hal_(&hardware)
    , initialized_(false)
    , available_(false)
    , gs_ref_(nullptr)
    , last_fast_update_(0)
    , last_medium_update_(0)
    , last_slow_update_(0)
    , last_periodic_update_(0)
    , ac_present_(false)
    , prochot_latched_(false)
    , tbstat_latched_(false)
    , charge_start_time_(0)
    , last_charge_current_mA_(0)
    , zero_current_detect_count_(0)
    , prochot_pending_clear_(false)
    , last_prochot_clear_time_(0)
    , ac_connect_time_(0)
    , startup_time_(10000)
    , charge_mgmt_state_(CHARGE_STATE_IDLE)
    , last_stop_time_(0)
    , suspend_start_time_(0)
    , suspend_fault_time_(0)
    , adaptive_charge_current_(0)
    , stop_pending_(false)
    , stop_reason_(CHARGE_STOP_EXTERNAL)
    , stop_was_charging_(false)
    , stop_set_i2c_fault_(false)
    , temp_stop_latched_(false)
    , stop_first_attempt_time_(0)
    , stop_next_attempt_time_(0)
    , stop_attempt_count_(0)
    , config_update_pending_(false) {

    config_ = config;
}

Power_Config_t PowerManagement::getDefaultConfig() {
    Power_Config_t config = {};

    config.iadp_gain_setting = BQ24780SConst::IadpGain::Gain20x;
    config.idchg_gain_setting = BQ24780SConst::IdchgGain::Gain16x;

    config.max_charge_current = 500;
    config.charge_voltage_limit = 12600;
    config.charge_soc_start = 40.0f;
    config.charge_soc_stop = 80.0f;

    config.max_discharge_current = 10000;
    config.discharge_soc_stop = 5.0f;

    config.enable_hybrid_boost = true;

    config.over_current_threshold = 8064;
    config.over_temp_threshold = 75.0f;

    config.charge_timeout_ms = 8 * 3600 * 1000;
    config.ac_stable_delay_ms = 60000;

    config.charge_temp_high_limit = 55.0f;
    config.charge_temp_low_limit = 5.0f;

    config.charging_window_count = 2;

    config.charging_windows[0].day_mask = 0b00111110;
    config.charging_windows[0].start_hour = 10;
    config.charging_windows[0].end_hour = 18;

    config.charging_windows[1].day_mask = 0b01000000;
    config.charging_windows[1].start_hour = 12;
    config.charging_windows[1].end_hour = 16;

    for (int i = 2; i < 5; i++) {
        config.charging_windows[i].day_mask = 0;
        config.charging_windows[i].start_hour = 0;
        config.charging_windows[i].end_hour = 0;
    }

    config.vsys_min_mV = 8960;

  return config;
}

bool PowerManagement::begin() {
    DBG.println("PowerManagement: Initializing...");

    EventBus::getInstance().subscribe(EVT_HW_ACOK_CHANGED, &PowerManagement::onAcokChangedStatic);
    EventBus::getInstance().subscribe(EVT_HW_PROCHOT_ALERT, &PowerManagement::onProchotAlertStatic);
    EventBus::getInstance().subscribe(EVT_HW_TBSTAT_CHANGED, &PowerManagement::onTbstatChangedStatic);
    initialized_ = true;
    startup_time_ = millis();
    handleAcokStateChanged(hal_->readGPIO(BQ24780S_ACOK_PIN));
    retryInitialization();

    DBG.println("PowerManagement: Initialization complete");
    return true;
}

bool PowerManagement::configureCharger(const Power_Config_t& config) {
    BQ24780S::HardwareConfig hw;
    hw.iadp_gain = config.iadp_gain_setting;
    hw.idchg_gain = config.idchg_gain_setting;
    hw.enable_hybrid_boost = config.enable_hybrid_boost;
    hw.input_current_limit = config.over_current_threshold;
    hw.discharge_current_max = config.max_discharge_current;
    return bq24780s_.applyHardwareConfig(hw) &&
           (bq24780s_.getChipVariant() != BQ24780SConst::ChipVariant::BQ24800 ||
            bq24780s_.setVsysMin(config.vsys_min_mV));
}

void PowerManagement::retryInitialization() {
    last_init_attempt_ = millis();
    available_ = bq24780s_.begin() && configureCharger(config_update_pending_ ? pending_config_ : config_);
    if (!available_) {
        chargerFailed();
    } else if (config_update_pending_) {
        config_ = pending_config_;
        config_update_pending_ = false;
    }
}

void PowerManagement::chargerFailed() {
    available_ = false;
    last_init_attempt_ = millis();
    if (gs_ref_) gs_ref_->power.bq24780s_connected = false;
    requestStopCharging(CHARGE_STOP_I2C_WATCHDOG);
}

void PowerManagement::inhibitForRestart() {
    restart_inhibited_ = true;
    stopCharging();
}

void PowerManagement::setChargeVoltageHardMax(uint16_t max_mv) {
    const auto previous = effectiveChargeVoltage_mV();
    charge_voltage_hard_max_mV_ = max_mv;
    const auto target = effectiveChargeVoltage_mV();
    if (target < previous && available_ && !stop_pending_ && isChargingSessionActive() &&
        !bq24780s_.setChargeVoltage(target)) chargerFailed();
}

void PowerManagement::handleAcokStateChanged(bool acok_state) {

    bool was_present = ac_present_;
    ac_present_ = acok_state;
    ac_sample_ready_ = true;
    if (gs_ref_) gs_ref_->power.ac_present = ac_present_;

    if (acok_state)
    {
       hal_->setLED(POWER_LED_PIN, LED_MODE_ON);

       if (!was_present) {
           ac_connect_time_ = millis();
       }
    }
    else{
       hal_->setLED(POWER_LED_PIN, LED_MODE_OFF);

       ac_connect_time_ = 0;
       if (!stop_pending_ && isChargingSessionActive()) requestStopCharging(CHARGE_STOP_AC_LOST);
    }

}

void PowerManagement::handleProchotAlert(bool prochot_state) {

    if (!prochot_state) {

        prochot_pending_clear_ = true;
    }
    prochot_latched_ = prochot_state;
}

void PowerManagement::handleTbstatChanged(bool tbstat_state) {

    tbstat_latched_ = tbstat_state;
}

void PowerManagement::update(System_Global_State& globalState) {
    if (!initialized_) {
        return;
    }

    gs_ref_ = &globalState;

    unsigned long current_time = millis();
    const bool ac = hal_->readGPIO(BQ24780S_ACOK_PIN);
    if (ac != ac_present_) handleAcokStateChanged(ac);
    updateCriticalParameters(globalState);
    if (stop_pending_) handlePendingStop(current_time);
    if (available_ && !stop_pending_ && prochot_pending_clear_ &&
        globalState.power.fault_type != POWER_FAULT_I2C_COMMUNICATION) updateFault(globalState);
    if (!stop_pending_ && isChargingSessionActive()) chargingSafe(globalState);
    if (!available_ && !stop_pending_ && uint32_t(current_time - last_init_attempt_) >= STOP_RETRY_INTERVAL_MS)
        retryInitialization();
    globalState.power.bq24780s_connected = available_;
    if (available_ && !stop_pending_ && config_update_pending_) applyPendingConfig(globalState);

    if (current_time - last_fast_update_ >= 100) {
        globalState.power.last_update_time = millis();
        last_fast_update_ = current_time;
    }

    if (current_time - last_slow_update_ >= 5000) {
        updateStatisticalData(globalState);
        last_slow_update_ = current_time;
    }

    if (available_ && !stop_pending_ && current_time - last_medium_update_ >= 1000) {
        updateOperationalData(globalState);
        last_medium_update_ = current_time;
    }

    if (current_time - last_periodic_update_ >= 60000) {
        updateHistoricalData(globalState);
        last_periodic_update_ = current_time;
    }
}

void PowerManagement::updateCriticalParameters(System_Global_State& globalState) {

    globalState.power.charger_enabled = isChargingSessionActive();
    globalState.power.ac_present = ac_present_;
    globalState.power.prochot_status = prochot_latched_;
    globalState.power.tbstat_status = tbstat_latched_;

}

void PowerManagement::updateOperationalData(System_Global_State& globalState) {

    if (!bq24780s_.isConnected()) {
        chargerFailed();
        return;
    }
    updateFault(globalState);
    evaluateChargingRulesAndApply(globalState);

   if (hal_ != nullptr) {

       uint16_t iadp_voltage = hal_->readVoltage(BQ24780S_IADP_PIN);
       uint16_t idchg_voltage = hal_->readVoltage(BQ24780S_IDCHG_PIN);
       uint16_t pmon_voltage = hal_->readVoltage(BQ24780S_PMON_PIN);

        globalState.power.input_current = bq24780s_.calculateIadpCurrent(iadp_voltage);
        globalState.power.battery_current = bq24780s_.calculateIdchgCurrent(idchg_voltage);
        globalState.power.output_power = bq24780s_.calculatePmonPower(pmon_voltage);

    }

}

void PowerManagement::updateStatisticalData(System_Global_State& globalState) {

    if (hal_ != nullptr) {
        globalState.power.input_voltage = hal_->readVoltage(INPUT_VOLTAGE_PIN, 10.1f);

        globalState.power.battery_voltage = hal_->readVoltage(BATTERY_VOLTAGE_PIN, 10.1f);

        hal_->readAllTemperatures(globalState.system.board_temperature,
                                   globalState.system.environment_temperature);
    }

    checkOverTemperatureProtection(globalState);
    if (!available_ || stop_pending_) return;

    if (globalState.power.charger_enabled) {
        maintainCharging(globalState);
    }

    if (available_ && !stop_pending_ && !bq24780s_.readAllRegisters(globalState.power.bq24780s_registers)) chargerFailed();
    globalState.power.chip_variant = static_cast<uint8_t>(bq24780s_.getChipVariant());

}

void PowerManagement::updateHistoricalData(System_Global_State& globalState) {

}

static constexpr uint16_t LFP_UV_CURRENT_MA = BQ24780SConst::Current::CHARGE_CURRENT_STEP;
static constexpr uint16_t UV_RECOVERY_NO_ADAPTATION = 0;

static bool lfpUnderVoltage(const BMS_State& bms) {
    return bms.chemistry == CHEM_LFP && bms.fault_type == BMS_FAULT_UNDER_VOLTAGE;
}

static bool lfpUvRecovery(const BMS_State& bms) {
    return lfpUnderVoltage(bms) && bms.soc_provisional && isfinite(bms.soc_error_est);
}

bool PowerManagement::setChargingCurrent(uint16_t current_mA) {
    if (stop_pending_ || config_update_pending_ || !gs_ref_ || !chargingSafe(*gs_ref_)) return false;
    if (!initialized_ || !available_) {
        DBG.println("PowerManagement: Not initialized or available");
        return false;
    }

    if (!ac_present_) {
        DBG.println("PowerManagement: AC not present, charging aborted");
        return false;
    }

    if (current_mA == 0) {
        DBG.println("PowerManagement: Charge current 0 rejected (use stopCharging)");
        return false;
    }
    if (current_mA > config_.max_charge_current) {
        current_mA = config_.max_charge_current;
    }
    if (lfpUnderVoltage(gs_ref_->bms)) current_mA = std::min(current_mA, LFP_UV_CURRENT_MA);

    uint16_t charge_mv = effectiveChargeVoltage_mV();

    DBG.printf("PowerManagement: Starting charging with %d mA\n", current_mA);

    if (current_mA < BQ24780SConst::Current::CHARGE_CURRENT_STEP ||
        charge_mv < BQ24780SConst::Voltage::CHARGE_VOLTAGE_STEP) {
        if (isChargingSessionActive()) requestStopCharging(CHARGE_STOP_NO_CURRENT);
        return false;
    }
    if (!bq24780s_.setChargeVoltage(charge_mv) || !bq24780s_.setChargeCurrent(current_mA) ||
        !hal_->readGPIO(BQ24780S_ACOK_PIN) || !bq24780s_.setCharging(true)) {
        chargerFailed();
        return false;
    }

    charge_mgmt_state_ = CHARGE_STATE_ACTIVE;
    gs_ref_->power.charger_enabled = true;
    charge_start_time_ = millis();
    last_charge_current_mA_ = current_mA;
    adaptive_charge_current_ = lfpUvRecovery(gs_ref_->bms) ? UV_RECOVERY_NO_ADAPTATION : current_mA;

    if (hal_ != nullptr) {
        hal_->setLED(CHARGING_LED_PIN, LED_MODE_ON);
    }

    DBG.printf("PowerManagement: Charging started - Voltage: %d mV, Current: %d mA\n",
                  charge_mv, current_mA);

    uint32_t charge_info = (uint32_t)current_mA | ((uint32_t)charge_mv << 16);
    EventBus::getInstance().publish(EVT_PM_CHARGE_STARTED, &charge_info);

    return true;
}

uint16_t PowerManagement::effectiveChargeVoltage_mV() const {
    uint16_t v = config_.charge_voltage_limit;
    if (charge_voltage_hard_max_mV_ > 0 && v > charge_voltage_hard_max_mV_) {
        DBG.printf("[PowerMgr] Charge voltage %d mV clamped to hard max %d mV\n",
                     v, charge_voltage_hard_max_mV_);
        v = charge_voltage_hard_max_mV_;
    }
    return v;
}

bool PowerManagement::isChargingSessionActive() const {
    return charge_start_time_ > 0 || charge_mgmt_state_ == CHARGE_STATE_ACTIVE;
}

bool PowerManagement::attemptChargerStop() {
    if (!initialized_) {
        return false;
    }

    bool inhibit_ok = bq24780s_.setCharging(false);
    bool zero_ok = bq24780s_.setChargeCurrent(0);

    return inhibit_ok && zero_ok;
}

void PowerManagement::finalizeConfirmedStop(unsigned long now) {
    stop_pending_ = false;
    if (gs_ref_) gs_ref_->power.charger_enabled = false;

    charge_start_time_ = 0;
    last_charge_current_mA_ = 0;
    adaptive_charge_current_ = 0;
    zero_current_detect_count_ = 0;

    if (hal_ != nullptr) {
        hal_->setLED(CHARGING_LED_PIN, LED_MODE_OFF);
    }

    if (stop_set_i2c_fault_) {
        if (gs_ref_ != nullptr && gs_ref_->power.fault_type == POWER_FAULT_I2C_COMMUNICATION) {
            gs_ref_->power.fault_type = POWER_FAULT_NONE;
        }
        stop_set_i2c_fault_ = false;
    }

    DBG.printf("[ChargeStop] Confirmed reason=%d attempts=%lu\n",
                 static_cast<int>(stop_reason_), static_cast<unsigned long>(stop_attempt_count_));

    if (!stop_was_charging_ && charge_mgmt_state_ != CHARGE_STATE_ACTIVE) {
        return;
    }

    EventBus::getInstance().publish(EVT_PM_CHARGE_COMPLETE, nullptr);

    switch (stop_reason_) {
        case CHARGE_STOP_ZERO_CURRENT:
            charge_mgmt_state_ = CHARGE_STATE_SUSPENDED_LOW_INPUT;
            suspend_start_time_ = now;
            break;

        case CHARGE_STOP_CURRENT_EXCEEDED:
        case CHARGE_STOP_I2C_WATCHDOG:
        case CHARGE_STOP_OVER_TEMP:
            charge_mgmt_state_ = CHARGE_STATE_SUSPENDED_FAULT;
            suspend_fault_time_ = now;
            break;

        default:
            charge_mgmt_state_ = CHARGE_STATE_COOLDOWN;
            last_stop_time_ = now;
            break;
    }
}

uint8_t PowerManagement::stopReasonSeverity(ChargeStopReason_t reason) {
    switch (reason) {
        case CHARGE_STOP_ZERO_CURRENT:
            return 1;

        case CHARGE_STOP_CURRENT_EXCEEDED:
        case CHARGE_STOP_I2C_WATCHDOG:
        case CHARGE_STOP_OVER_TEMP:
            return 2;

        default:
            return 0;
    }
}

void PowerManagement::requestStopCharging(ChargeStopReason_t reason) {
    unsigned long now = millis();

    bool was_active = isChargingSessionActive();
    if (!stop_pending_) {
        DBG.println("PowerManagement: Stopping charging");
        stop_pending_ = true;
        stop_reason_ = reason;
        stop_was_charging_ = was_active;
        stop_first_attempt_time_ = now;
        stop_next_attempt_time_ = now;
        stop_attempt_count_ = 0;
    } else {
        if (was_active) {
            stop_was_charging_ = true;
        }
        if (stopReasonSeverity(reason) > stopReasonSeverity(stop_reason_)) {
            stop_reason_ = reason;
        }
    }

    stop_attempt_count_++;
    if (attemptChargerStop()) {
        finalizeConfirmedStop(now);
        return;
    }

    stop_next_attempt_time_ = now + STOP_RETRY_INTERVAL_MS;

    uint16_t probe_status = 0;
    if (available_ && !bq24780s_.readProchotStatus(&probe_status)) {
        // 写失败+读失败双确认：芯片已拔走。刷新连接状态并就地完结停机（无充电器
        // 即无充电风险），否则 stop_pending_ 会把重 init 屏蔽、永远报"已连接"
        available_ = false;
        last_init_attempt_ = now;
        if (gs_ref_) gs_ref_->power.bq24780s_connected = false;
        finalizeConfirmedStop(now);
        // 与"写成功"路径同构收尾：必须 return，否则函数尾会把刚清除的 I2C 故障位
        // 重新置上——彼时 stop_pending_ 已假、无新停机事件，充电将永久拒启
        return;
    }

    unsigned long elapsed = now - stop_first_attempt_time_;
    if (stop_attempt_count_ == 1 ||
        (elapsed >= STOP_PENDING_LOG_INTERVAL_MS &&
         (elapsed % STOP_PENDING_LOG_INTERVAL_MS) < STOP_RETRY_INTERVAL_MS)) {
        DBG.printf("[ChargeStop] Stop not confirmed reason=%d attempts=%lu\n",
                     static_cast<int>(reason), static_cast<unsigned long>(stop_attempt_count_));
    }

    if (gs_ref_ != nullptr && gs_ref_->power.fault_type == POWER_FAULT_NONE) {
        gs_ref_->power.fault_type = POWER_FAULT_I2C_COMMUNICATION;
        stop_set_i2c_fault_ = true;
    }
}

void PowerManagement::handlePendingStop(unsigned long now) {
    if (stop_attempt_count_ > 0 &&
        static_cast<int32_t>(now - stop_next_attempt_time_) < 0) {
        return;
    }
    requestStopCharging(stop_reason_);
}

bool PowerManagement::stopCharging() {
    if (!initialized_) {
        return false;
    }

    requestStopCharging(CHARGE_STOP_EXTERNAL);
    return !stop_pending_;
}

bool PowerManagement::setDischargeCurrentLimit(uint16_t current_mA) {
    if (!initialized_) {
        return false;
    }

    if (current_mA > config_.max_discharge_current) {
        current_mA = config_.max_discharge_current;
    }

    bool result = bq24780s_.setDischargeCurrentLimit(current_mA);
    if (result) {
        DBG.printf("PowerManagement: Discharge current limit set to %d mA\n", current_mA);
    }
    return result;
}

bool PowerManagement::applyNewConfig(const Power_Config_t& config) {
    DBG.println("[PowerMgr] Config update received");

    if (config.max_charge_current < BQ24780SConst::Current::CHARGE_CURRENT_STEP ||
        config.charge_voltage_limit < BQ24780SConst::Voltage::CHARGE_VOLTAGE_STEP ||
        config.max_discharge_current == 0) {
        DBG.println("[PowerMgr] Invalid current or voltage limit");
        return false;
    }

    pending_config_ = config;
    config_update_pending_ = true;

    DBG.println("[PowerMgr] Configuration update marked, will apply in next update cycle");
    return true;
}

void PowerManagement::applyPendingConfig(System_Global_State& globalState) {
    if (!config_update_pending_ || stop_pending_ || !available_) return;
    gs_ref_ = &globalState;
    DBG.println("[PowerMgr] Applying pending configuration...");

    bool hw_config_changed =
        (config_.iadp_gain_setting != pending_config_.iadp_gain_setting) ||
        (config_.idchg_gain_setting != pending_config_.idchg_gain_setting) ||
        (config_.enable_hybrid_boost != pending_config_.enable_hybrid_boost) ||
        (config_.over_current_threshold != pending_config_.over_current_threshold) ||
        (config_.max_discharge_current != pending_config_.max_discharge_current) ||
        (config_.vsys_min_mV != pending_config_.vsys_min_mV);

    const auto previous = config_;
    config_ = pending_config_;
    if (isChargingSessionActive()) chargingSafe(globalState);
    if (stop_pending_) {
        config_ = previous;
        return;
    }
    const bool active = isChargingSessionActive();
    const bool lower_current = active && last_charge_current_mA_ > config_.max_charge_current;
    if ((active && previous.charge_voltage_limit != config_.charge_voltage_limit &&
         !bq24780s_.setChargeVoltage(effectiveChargeVoltage_mV())) ||
        (lower_current && !bq24780s_.setChargeCurrent(config_.max_charge_current)) ||
        (hw_config_changed && !configureCharger(config_))) {
        config_ = previous;
        chargerFailed();
        return;
    }
    if (lower_current) last_charge_current_mA_ = adaptive_charge_current_ = config_.max_charge_current;
    config_update_pending_ = false;
}

bool PowerManagement::isBatteryTemperatureSafeForCharging(float temperature) const {
    if (!isfinite(temperature)) {
        return false;
    }
    if (temperature < BATTERY_TEMP_VALID_MIN_C || temperature > BATTERY_TEMP_VALID_MAX_C) {
        return false;
    }
    if (temperature < config_.charge_temp_low_limit || temperature > config_.charge_temp_high_limit) {
        return false;
    }
    return true;
}

bool PowerManagement::temperatureAllowsChargeStart(float temperature) {
    if (!isBatteryTemperatureSafeForCharging(temperature)) {
        return false;
    }
    if (temp_stop_latched_) {
        float band = TEMP_RECOVERY_HYSTERESIS_C;
        float half_range = (config_.charge_temp_high_limit - config_.charge_temp_low_limit) * 0.5f;
        if (band > half_range) {
            band = half_range;
        }
        if (temperature < config_.charge_temp_low_limit + band ||
            temperature > config_.charge_temp_high_limit - band) {
            return false;
        }
        temp_stop_latched_ = false;
    }
    return true;
}

static bool validLfpVoltage(const BMS_State& bms) {
    const auto& limits = getChemistryLimits(CHEM_LFP);
    return bms.cell_voltage_min >= limits.valid_cell_min_mV &&
           bms.cell_voltage_min <= bms.cell_voltage_max && bms.cell_voltage_max <= limits.valid_cell_max_mV &&
           (!lfpUnderVoltage(bms) || bms.cell_voltage_max < limits.recommended_ov_mV);
}

bool PowerManagement::chargingSafe(const System_Global_State& state) {
    const auto& bms = state.bms;
    ChargeStopReason_t reason;
    if (restart_inhibited_) reason = CHARGE_STOP_EXTERNAL;
    else if (!ac_present_ || !ac_sample_ready_) reason = CHARGE_STOP_AC_LOST;
    else if (!charge_path_ready_ || !bms.is_connected || !isfinite(bms.soc) || bms.soc < 0 || bms.soc > 100)
        reason = CHARGE_STOP_BMS_LOST;
    else if (bms.chemistry == CHEM_LFP && !validLfpVoltage(bms))
        reason = CHARGE_STOP_BMS_LOST;
    else if (state.over_temp_protection || bms.fault_type == BMS_FAULT_OVER_TEMP ||
             state.power.fault_type == POWER_FAULT_OVER_TEMPERATURE ||
             power_logic::thermalState(state.system.board_temperature, state.system.environment_temperature,
                                       config_.over_temp_threshold, config_.over_temp_threshold - 10).overTemperature)
        reason = CHARGE_STOP_OVER_TEMP;
    else if (state.emergency_shutdown || state.over_current_protection || state.short_circuit_protection ||
             power_logic::chargingBlocked(state) || state.power.fault_type != POWER_FAULT_NONE ||
             (bms.fault_type != BMS_FAULT_NONE && bms.fault_type != BMS_FAULT_UNDER_VOLTAGE))
        reason = CHARGE_STOP_CURRENT_EXCEEDED;
    else if (!isBatteryTemperatureSafeForCharging(bms.temperature)) {
        if (isChargingSessionActive()) temp_stop_latched_ = true;
        reason = CHARGE_STOP_BATTERY_TEMP;
    } else if (bms.soc >= config_.charge_soc_stop ||
               (isChargingSessionActive() && adaptive_charge_current_ == UV_RECOVERY_NO_ADAPTATION &&
                !lfpUvRecovery(bms)))
        reason = CHARGE_STOP_SOC;
    else {
        if (lfpUnderVoltage(bms) && last_charge_current_mA_ > LFP_UV_CURRENT_MA) {
            if (!bq24780s_.setChargeCurrent(LFP_UV_CURRENT_MA)) {
                chargerFailed();
                return false;
            }
            last_charge_current_mA_ = LFP_UV_CURRENT_MA;
            adaptive_charge_current_ = LFP_UV_CURRENT_MA;
        }
        if (isChargingSessionActive() && lfpUvRecovery(bms)) adaptive_charge_current_ = UV_RECOVERY_NO_ADAPTATION;
        return true;
    }
    if (!stop_pending_ && isChargingSessionActive()) requestStopCharging(reason);
    return false;
}

void PowerManagement::evaluateChargingRulesAndApply(System_Global_State& globalState) {
    if (!available_ || stop_pending_ || config_update_pending_ || !chargingSafe(globalState)) return;
    unsigned long current_time = millis();
    if (startup_wait_) {
        if (current_time - startup_time_ < STARTUP_DELAY_MS) return;
        startup_wait_ = false;
    }
    if (current_time - ac_connect_time_ < config_.ac_stable_delay_ms) return;
    float current_soc = globalState.bms.soc;
    float battery_temp = globalState.bms.temperature;
    const bool recovery = lfpUvRecovery(globalState.bms);

    if (charge_mgmt_state_ == CHARGE_STATE_COOLDOWN) {
        unsigned long elapsed = current_time - last_stop_time_;
        if (elapsed < COOLDOWN_TIME_MS) {
            return;
        }
        DBG.println("[ChargeRule] Cooldown completed, transitioning to IDLE");
        charge_mgmt_state_ = CHARGE_STATE_IDLE;
    }

    if (charge_mgmt_state_ == CHARGE_STATE_SUSPENDED_FAULT) {

        if (current_time - suspend_fault_time_ >= 60000UL) {
            DBG.println("[ChargeRule] Fault suspend timeout, re-evaluating charging");
            charge_mgmt_state_ = CHARGE_STATE_IDLE;
            suspend_fault_time_ = 0;
        }
        return;
    }

    if (charge_mgmt_state_ == CHARGE_STATE_SUSPENDED_LOW_INPUT) {
        if (current_time - suspend_start_time_ >= SUSPEND_RETRY_INTERVAL_MS) {
            charge_mgmt_state_ = CHARGE_STATE_IDLE;
        } else {
            return;
        }
    }

    if (config_.charging_window_count > 0) {
        bool rtc_valid = isTimeValid();

        if (!rtc_valid) {
            const uint16_t emergency_current = recovery ? LFP_UV_CURRENT_MA :
                std::max<uint16_t>(BQ24780SConst::Current::CHARGE_CURRENT_STEP, config_.max_charge_current / 2);
            if (isChargingSessionActive() && !recovery && current_soc >= RTC_INVALID_SOC_STOP) {
                requestStopCharging(CHARGE_STOP_RTC_LIMIT);
                return;
            }
            if (isChargingSessionActive() && last_charge_current_mA_ > emergency_current) {
                if (!bq24780s_.setChargeCurrent(emergency_current)) {
                    chargerFailed();
                    return;
                }
                last_charge_current_mA_ = adaptive_charge_current_ = emergency_current;
            }
            if (current_soc < RTC_INVALID_SOC_START || recovery) {
                if (charge_mgmt_state_ == CHARGE_STATE_IDLE &&
                    temperatureAllowsChargeStart(battery_temp)) {
                    DBG.println("[ChargeRule] RTC invalid, requesting emergency charging");
                    if (!setChargingCurrent(emergency_current)) {
                        DBG.println("[ChargeRule] Emergency charge start failed");
                    }
                }
            }
            return;
        }

        uint32_t timestamp = getTimestamp();
        time_t local_time = (time_t)timestamp;
        struct tm time_info;
        localtime_r(&local_time, &time_info);
        uint8_t current_day = time_info.tm_wday;
        uint8_t current_hour = time_info.tm_hour;
        bool time_window_ok = isWithinTimeWindow(current_day, current_hour);

        if (!time_window_ok) {
            if (isChargingSessionActive()) {
                requestStopCharging(CHARGE_STOP_TIME_WINDOW);
            }
            return;
        }
    }

    if ((current_soc <= config_.charge_soc_start || recovery) && charge_mgmt_state_ == CHARGE_STATE_IDLE) {

        if (!temperatureAllowsChargeStart(battery_temp)) {
            return;
        }

        DBG.printf("[ChargeRule] All conditions met (SOC=%.1f%%, Temp=%.1f°C), starting charging\n",
                       current_soc, battery_temp);

        uint16_t charge_current = adaptive_charge_current_;
        if (charge_current == 0) {
            charge_current = config_.max_charge_current;
        }

        bool success = setChargingCurrent(charge_current);

        if (success) {
            DBG.printf("[ChargeRule] Charging started with %d mA\n", last_charge_current_mA_);
        } else {
            DBG.println("[ChargeRule] Failed to start charging");
        }

        return;
    }

}

bool PowerManagement::isWithinTimeWindow(uint8_t current_day, uint8_t current_hour) {
    return power_logic::withinWindow(current_day, current_hour, config_.charging_windows, config_.charging_window_count);
}

void PowerManagement::onAcokChangedStatic(EventType type, void* param) {

    if (powerManagement && param) {
        bool state = *static_cast<bool*>(param);

        powerManagement->handleAcokStateChanged(state);
    }
}

void PowerManagement::onProchotAlertStatic(EventType type, void* param) {
    if (powerManagement && param) {
        bool state = *static_cast<bool*>(param);
        powerManagement->handleProchotAlert(state);
    }
}

void PowerManagement::onTbstatChangedStatic(EventType type, void* param) {
    if (powerManagement && param) {
        bool state = *static_cast<bool*>(param);
        powerManagement->handleTbstatChanged(state);
    }
}

void PowerManagement::updateFault(System_Global_State& globalState) {

    if (prochot_pending_clear_) {

        uint16_t status_reg = 0;
        bool read_success = bq24780s_.readProchotStatus(&status_reg);
        globalState.power.bq24780s_status = status_reg & 0xFF;

        if (!read_success) {

            globalState.power.fault_type = POWER_FAULT_I2C_COMMUNICATION;
            return;
        }

        if (globalState.power.fault_type == POWER_FAULT_I2C_COMMUNICATION) {
            globalState.power.fault_type = POWER_FAULT_NONE;
        }

        uint8_t prochot_bits = status_reg & 0xFF;

        bool has_real_fault = false;

        if (prochot_bits & 0x01) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x02) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x04) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x08) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x10) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x20) {
            has_real_fault = true;
        }
        if (prochot_bits & 0x40) {
            has_real_fault = true;
        }

        if (has_real_fault) {

            if (prochot_bits & 0x20) {
                globalState.power.fault_type = POWER_FAULT_SHORT_CIRCUIT;
            } else if (prochot_bits & 0x08) {
                globalState.power.fault_type = POWER_FAULT_OVER_CURRENT;
            } else if (prochot_bits & 0x10) {
                globalState.power.fault_type = POWER_FAULT_OVER_CURRENT;
            } else if (prochot_bits & 0x04) {
                globalState.power.fault_type = POWER_FAULT_INPUT_UNDERVOLTAGE;
            } else {

                globalState.power.fault_type = POWER_FAULT_CHIP_ERROR;
            }
            DBG.println("[PROCHOT] Status register read (auto-cleared by chip). Fault recorded, will auto-clear after 60s.");

            last_prochot_clear_time_ = millis();
            prochot_fault_active_ = true;
            prochot_pending_clear_ = false;
            if ((prochot_bits & 0x38) && !stop_pending_ && isChargingSessionActive()) {
                requestStopCharging(CHARGE_STOP_CURRENT_EXCEEDED);
            }
        } else {

            DBG.println("[PROCHOT] No real fault bits set, likely transient noise.");

            prochot_pending_clear_ = false;
        }
    }

    if (prochot_fault_active_ && (millis() - last_prochot_clear_time_ >= 60000UL)) {
        DBG.println("[PROCHOT] 60s timeout reached, clearing fault from globalState.");
        prochot_fault_active_ = false;

        if (globalState.power.fault_type == POWER_FAULT_CHIP_ERROR ||
            globalState.power.fault_type == POWER_FAULT_OVER_CURRENT ||
            globalState.power.fault_type == POWER_FAULT_SHORT_CIRCUIT ||
            globalState.power.fault_type == POWER_FAULT_INPUT_UNDERVOLTAGE) {
            globalState.power.fault_type = POWER_FAULT_NONE;
        }
    }
}

void PowerManagement::maintainCharging(System_Global_State& globalState) {
    if (!available_ || stop_pending_ || charge_mgmt_state_ != CHARGE_STATE_ACTIVE || !chargingSafe(globalState)) {
        zero_current_detect_count_ = 0;
        return;
    }

    unsigned long current_time = millis();

    if (current_time - charge_start_time_ >= config_.charge_timeout_ms) {
        DBG.println("[ChargeMaint] Timeout reached, stopping charging");
        requestStopCharging(CHARGE_STOP_TIMEOUT);
        return;
    }

    if (last_charge_current_mA_ > 0) {
        int16_t actual_current_mA = globalState.bms.current;

        if (actual_current_mA < MIN_CHARGE_CURRENT_MA) {
            zero_current_detect_count_++;

            if (zero_current_detect_count_ >= 3) {
                DBG.printf("[ChargeMaint] Zero current detected %d times (actual=%dmA, set=%dmA), suspending charging\n",
                               zero_current_detect_count_, actual_current_mA, last_charge_current_mA_);
                requestStopCharging(CHARGE_STOP_ZERO_CURRENT);
                zero_current_detect_count_ = 0;
                return;
            }
        } else {
            zero_current_detect_count_ = 0;
        }
    }

    float taper_soc = globalState.bms.soc;
    if (taper_soc >= 0.0f && taper_soc <= 100.0f && last_charge_current_mA_ > 0) {
        const uint16_t target_mA = taperChargeCurrent_mA(taper_soc);
        if (target_mA < last_charge_current_mA_ &&
            (uint16_t)(last_charge_current_mA_ - target_mA) > CURRENT_TAPER_STEP_MA) {
            DBG.printf("[ChargeMaint] SOC %.1f%%: taper charge current %d -> %d mA\n",
                           taper_soc, last_charge_current_mA_, target_mA);
            last_charge_current_mA_ = target_mA;
            adaptive_charge_current_ = target_mA;
        }
    }

    if (last_charge_current_mA_ > 0 && available_) {

        if (last_charge_current_mA_ > config_.max_charge_current) {
            DBG.printf("[ChargeMaint] ERROR: Charge current %d mA exceeds max %d mA, stopping charging\n",
                            last_charge_current_mA_, config_.max_charge_current);
            requestStopCharging(CHARGE_STOP_CURRENT_EXCEEDED);
            return;
        }

        if (!bq24780s_.setChargeCurrent(last_charge_current_mA_)) chargerFailed();
    } else {

        DBG.println("[ChargeMaint] Charge current is 0 or chip unavailable, stopping charging");
        requestStopCharging(CHARGE_STOP_NO_CURRENT);
    }
}

uint16_t PowerManagement::taperChargeCurrent_mA(float soc) const {
    const uint16_t base = config_.max_charge_current;

    if (soc <= SOC_TAPER_START_PCT) {
        return base;
    }

    float t = (soc - SOC_TAPER_START_PCT) / (SOC_TAPER_END_PCT - SOC_TAPER_START_PCT);
    if (t > 1.0f) t = 1.0f;

    float target = (float)base + ((float)CURRENT_TAPER_FLOOR_MA - (float)base) * t;
    if (target < (float)CURRENT_TAPER_FLOOR_MA) target = (float)CURRENT_TAPER_FLOOR_MA;
    if (target > (float)base) target = (float)base;
    return (uint16_t)(target + 0.5f);
}

void PowerManagement::checkOverTemperatureProtection(System_Global_State& globalState) {
    float board_temp = globalState.system.board_temperature;
    float env_temp = globalState.system.environment_temperature;
    float temp_threshold = config_.over_temp_threshold;
    float temp_hysteresis = 10.0f;

    float recover_threshold = temp_threshold - temp_hysteresis;
    const auto [sensor_fault, over_temp, temp_recovered] =
        power_logic::thermalState(board_temp, env_temp, temp_threshold, recover_threshold);

    if (over_temp) {

        if (globalState.power.fault_type != POWER_FAULT_OVER_TEMPERATURE) {

            DBG.printf("[OverTemp] Protection triggered! Board: %.1f°C, Env: %.1f°C, Threshold: %.1f°C sensor_fault=%d\n",
                           board_temp, env_temp, temp_threshold, sensor_fault ? 1 : 0);
        }

        globalState.power.fault_type = POWER_FAULT_OVER_TEMPERATURE;
        globalState.over_temp_protection = true;

        if (!stop_pending_ && isChargingSessionActive()) {
            DBG.println("[OverTemp] Stopping charging due to over-temperature");
            requestStopCharging(CHARGE_STOP_OVER_TEMP);
        }

    } else if (temp_recovered) {

        if (globalState.over_temp_protection) {
            DBG.printf("[OverTemp] Temperature recovered. Board: %.1f°C, Env: %.1f°C, Recover threshold: %.1f°C\n",
                           board_temp, env_temp, recover_threshold);
            globalState.over_temp_protection = false;
        }

        if (globalState.power.fault_type == POWER_FAULT_OVER_TEMPERATURE) {
            globalState.power.fault_type = POWER_FAULT_NONE;
        }

        if (charge_mgmt_state_ == CHARGE_STATE_SUSPENDED_FAULT &&
            globalState.power.fault_type == POWER_FAULT_NONE) {
            charge_mgmt_state_ = CHARGE_STATE_COOLDOWN;
            last_stop_time_ = millis();
            DBG.println("[OverTemp] Entering cooldown before retry after temperature recovered");
        }
    }

}

bool PowerManagement::isTimeValid() {
    uint32_t timestamp = getTimestamp();

    if (timestamp < 1773666766)
    {
        return false;
    }

    return true;
}
