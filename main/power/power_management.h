#ifndef POWER_MANAGEMENT_H
#define POWER_MANAGEMENT_H

#include <stdint.h>
#include <stdbool.h>
#include "hardware_interface.h"
#include "bms.h"
#include "bq24780s.h"
#include "i2c_interface.h"
#include "data_structures.h"

typedef enum {
    CHARGE_STATE_IDLE = 0,
    CHARGE_STATE_ACTIVE,
    CHARGE_STATE_COOLDOWN,
    CHARGE_STATE_SUSPENDED_LOW_INPUT,
    CHARGE_STATE_SUSPENDED_FAULT
} Charge_Management_State_t;

typedef enum {
    CHARGE_STOP_SOC = 0,
    CHARGE_STOP_TIME_WINDOW,
    CHARGE_STOP_RTC_LIMIT,
    CHARGE_STOP_BATTERY_TEMP,
    CHARGE_STOP_AC_LOST,
    CHARGE_STOP_BMS_LOST,
    CHARGE_STOP_TIMEOUT,
    CHARGE_STOP_ZERO_CURRENT,
    CHARGE_STOP_NO_CURRENT,
    CHARGE_STOP_CURRENT_EXCEEDED,
    CHARGE_STOP_I2C_WATCHDOG,
    CHARGE_STOP_OVER_TEMP,
    CHARGE_STOP_EXTERNAL
} ChargeStopReason_t;

typedef struct {
    uint8_t day_mask;
    uint8_t start_hour;
    uint8_t end_hour;
} ChargingTimeWindow_t;

typedef enum {
    CHARGE_ALLOW = 0,
    CHARGE_DENY_TEMP,
    CHARGE_DENY_TIME,
    CHARGE_FULL
} ChargeRuleResult_t;

typedef struct {

    BQ24780SConst::IadpGain iadp_gain_setting;
    BQ24780SConst::IdchgGain idchg_gain_setting;
    bool enable_hybrid_boost;

    uint16_t max_charge_current;
    uint16_t charge_voltage_limit;
    float charge_soc_start;
    float charge_soc_stop;

    uint16_t max_discharge_current;
    float discharge_soc_stop;

    uint16_t over_current_threshold;
    float over_temp_threshold;

    uint32_t charge_timeout_ms;
    uint32_t ac_stable_delay_ms;

    float charge_temp_high_limit;
    float charge_temp_low_limit;

    ChargingTimeWindow_t charging_windows[5];
    uint8_t charging_window_count;

    uint16_t vsys_min_mV;

} Power_Config_t;

class PowerManagement {
public:

    PowerManagement(const Power_Config_t& config, HardwareInterface& hardware);

    bool begin();

    void update(System_Global_State& globalState);

    bool setChargingCurrent(uint16_t current_mA);

    bool stopCharging();

    bool setDischargeCurrentLimit(uint16_t current_mA);

    void setChargeVoltageHardMax(uint16_t max_mv);
    bool acSampleReady() const { return ac_sample_ready_; }
    void inhibitForRestart();
    void setChargePathReady(bool ready) { charge_path_ready_=ready; }

    static Power_Config_t getDefaultConfig();

    bool applyNewConfig(const Power_Config_t& config);

    void applyPendingConfig(System_Global_State& globalState);

private:

    Power_Config_t config_;

    BQ24780S bq24780s_;
    HardwareInterface* hal_;

    bool initialized_;
    bool available_;
    System_Global_State* gs_ref_;
    uint32_t last_fast_update_;
    uint32_t last_medium_update_;
    uint32_t last_slow_update_;
    uint32_t last_periodic_update_;

    bool ac_present_;
    bool ac_sample_ready_ = false;
    bool restart_inhibited_ = false;
    bool charge_path_ready_ = false;
    bool startup_wait_ = true;
    uint32_t last_init_attempt_ = 0;
    bool configureCharger(const Power_Config_t& config);
    void retryInitialization();
    void chargerFailed();
    bool chargingSafe(const System_Global_State& state);
    bool prochot_latched_;
    bool tbstat_latched_;

    unsigned long charge_start_time_;
    uint16_t last_charge_current_mA_;

    uint32_t zero_current_detect_count_;

    bool prochot_pending_clear_;
    bool prochot_fault_active_ = false;
    uint32_t last_prochot_clear_time_;

    unsigned long ac_connect_time_;

    unsigned long startup_time_;
    static const unsigned long STARTUP_DELAY_MS = 10000;

    Charge_Management_State_t charge_mgmt_state_;
    unsigned long last_stop_time_;
    unsigned long suspend_start_time_;
    unsigned long suspend_fault_time_;
    uint16_t adaptive_charge_current_;

    bool stop_pending_;
    ChargeStopReason_t stop_reason_;
    bool stop_was_charging_;
    bool stop_set_i2c_fault_;
    bool temp_stop_latched_;
    unsigned long stop_first_attempt_time_;
    unsigned long stop_next_attempt_time_;
    uint32_t stop_attempt_count_;

    static const unsigned long COOLDOWN_TIME_MS = 60000;
    static const unsigned long SUSPEND_RETRY_INTERVAL_MS = 30000;
    static const unsigned long STOP_RETRY_INTERVAL_MS = 5000;
    static const unsigned long STOP_PENDING_LOG_INTERVAL_MS = 60000;
    static constexpr float TEMP_RECOVERY_HYSTERESIS_C = 2.0f;
    static constexpr float BATTERY_TEMP_VALID_MIN_C = -50.0f;
    static constexpr float BATTERY_TEMP_VALID_MAX_C = 100.0f;
    static const uint16_t MIN_CHARGE_CURRENT_MA = 20;

    static constexpr float SOC_TAPER_START_PCT = 80.0f;
    static constexpr float SOC_TAPER_END_PCT = 100.0f;
    static const uint16_t CURRENT_TAPER_FLOOR_MA = 100;
    static const uint16_t CURRENT_TAPER_STEP_MA = 50;

    static constexpr float RTC_INVALID_SOC_START = 30.0f;
    static constexpr float RTC_INVALID_SOC_STOP = 50.0f;

    bool config_update_pending_;
    Power_Config_t pending_config_;

    uint16_t charge_voltage_hard_max_mV_ = 0;

    uint16_t effectiveChargeVoltage_mV() const;

    void updateCriticalParameters(System_Global_State& globalState);
    void updateOperationalData(System_Global_State& globalState);
    void updateStatisticalData(System_Global_State& globalState);
    void updateHistoricalData(System_Global_State& globalState);

    static void onAcokChangedStatic(EventType type, void* param);
    static void onProchotAlertStatic(EventType type, void* param);
    static void onTbstatChangedStatic(EventType type, void* param);

    void handleAcokStateChanged(bool acok_state);
    void handleProchotAlert(bool prochot_state);
    void handleTbstatChanged(bool tbstat_state);

    void updateFault(System_Global_State& globalState);

    bool isWithinTimeWindow(uint8_t current_day, uint8_t current_hour);

    void evaluateChargingRulesAndApply(System_Global_State& globalState);

    void maintainCharging(System_Global_State& globalState);

    bool isChargingSessionActive() const;
    static uint8_t stopReasonSeverity(ChargeStopReason_t reason);
    void requestStopCharging(ChargeStopReason_t reason);
    bool attemptChargerStop();
    void finalizeConfirmedStop(unsigned long now);
    void handlePendingStop(unsigned long now);
    bool isBatteryTemperatureSafeForCharging(float temperature) const;
    bool temperatureAllowsChargeStart(float temperature);

    uint16_t taperChargeCurrent_mA(float soc) const;

    void checkOverTemperatureProtection(System_Global_State& globalState);

    bool isTimeValid();

};

#endif
