#ifndef BMS_H
#define BMS_H

#include <stdint.h>
#include "runtime.h"
#include "fet_action.h"
#include <driver/gpio.h>
#include <esp_rom_sys.h>
#include <stdbool.h>
#include "power_nvs.h"
#include "bq76920.h"
#include "i2c_interface.h"
#include "data_structures.h"
#include "battery_chemistry.h"
#include "event_types.h"
#include "pins_config.h"

#define RAW_BUFFER_SIZE 60

#define BMS_PREFS_NAMESPACE     "bms_data"
#define PREFS_KEY_SOH           "soh"
#define PREFS_KEY_CYCLES        "cycles"
#define PREFS_KEY_LAST_FAULT    "last_fault"
#define PREFS_KEY_BAL_EVENTS    "bal_events"
#define PREFS_KEY_LAST_FAULT_TIME "last_fault_time"
#define PREFS_KEY_REMAINING_CAP "bms_rem_cap"
#define PREFS_KEY_ACC_CHARGE    "bms_acc_ch"
#define PREFS_KEY_ACC_DISCHARGE "bms_acc_dch"
#define PREFS_KEY_CC_RAW_MAH    "bms_cc_raw"
#define PREFS_KEY_PARTIAL_CYCLES "bms_pcycle"
#define PREFS_KEY_DATA_CHEM     "bms_chem"
#define PREFS_KEY_CC_OFFSET     "bms_cc_ofs"
#define PREFS_KEY_SOC_ERR_EST   "bms_soc_err"

#define PREFS_KEY_SELF_CONSUMP  "sc_mA"
#define PREFS_KEY_SC_SEG_COUNT  "sc_seg_cnt"
#define PREFS_KEY_SC_TOTAL_SEG  "sc_total_seg"
#define PREFS_KEY_SC_LAST_UPD   "sc_last_up"
#define PREFS_KEY_SC_LAST_CHK   "sc_last_chk"

#define PREFS_KEY_IR_RESULT     "ir_result"
#define PREFS_KEY_IR_COUNT      "ir_count"

typedef enum {
    BMS_MODE_NORMAL = 0,
    BMS_MODE_FAULT,
} BMS_Mode_t;

typedef struct {
    float soh;
    uint32_t total_cycles;
    uint64_t balancing_events;
    BMS_Fault_t last_fault;
    uint32_t last_fault_time;
} BMS_Statistics_t;

typedef struct {
    bool is_learning;
    float soc_start;
    double ah_start;
} SOH_Learning_Context_t;

#define BMS_CONFIG_VERSION 2

typedef struct {
    uint16_t config_version;
    uint8_t cell_count;
    uint8_t chemistry;
    uint32_t nominal_capacity_mAh;
    uint16_t cell_ov_threshold;
    uint16_t cell_uv_threshold;
    uint16_t cell_ov_recover;
    uint16_t cell_uv_recover;
    uint16_t max_charge_current;
    uint16_t max_discharge_current;
    uint16_t short_circuit_threshold;
    float temp_overheat_threshold;
    bool balancing_enabled;
    float balancing_voltage_diff;
} BMS_Config_t;

class BMS {
public:

    static BMS* create(BatteryChemistry_t chemistry,
                       I2CInterface& i2c_interface, const BMS_Config_t& config);
    virtual ~BMS() {}

    virtual BatteryChemistry_t chemistry() const = 0;

    const ChemistryLimits& limits() const { return getChemistryLimits(chemistry()); }

    bool begin();
    void update(System_Global_State& globalState);
    bool socReady() const;
    void reconcileFets(bool normal, bool lowSocBlocked, bool allowUvCharge=false);
    bool chargePathReady() const { return fet_confirmed_ && charge_enabled_ && !shutdown_locked_ && sample_valid_ && soc_initialized_; }

    static BMS* instancePtr;

private:
    void processAlertStatus(uint8_t fault_reg);
    std::atomic<bool> protection_active_{false};
    std::atomic<bool> shutdown_locked_{false};
    bool short_locked_ = false;
    bool sample_valid_ = false;
    bool status_valid_ = false;
    uint8_t invalid_sample_streak_ = 0;   // 连续无效样本计数：CHIP_ERROR 去抖用
    bool fet_confirmed_ = false;
    uint8_t hardware_fault_bits_ = 0;
    bool low_soc_blocked_ = false;
    unsigned long last_fet_check_ = 0;
    bool configureChip(bool startup = false);
    bool writeFets(bool charge, bool discharge);

protected:
    explicit BMS(I2CInterface& i2c_interface, const BMS_Config_t& config);

    virtual float ocvToSoc(uint16_t cell_mv) const = 0;

    virtual bool isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const = 0;

    virtual bool isEmptyAnchor(const BMS_State& s, float cutoff_mA) const = 0;

    virtual float emptyAnchorSoc(const BMS_State& s) const { return 0.0f; }

    virtual void fuseSoc(BMS_State& s, float soc_coulomb, float q_max) = 0;

    virtual bool fallbackWaitsForAnchor() const { return false; }

    virtual void updateTemporarySOH(BMS_State& bmsState) = 0;

    virtual bool restSohLearningEnabled() const { return true; }
    virtual void resetAnchorTracking(bool reset_timing) {}
    void invalidateLearning();
    void recordSohPoint(BMS_State& s, float soc);

    virtual void onFullChargeAnchor(BMS_State& s) {}
    virtual void onEmptyDischargeAnchor(BMS_State& s) {}

    virtual bool balancingPermitted(const BMS_State& s) const { return true; }

public:

    bool disableDischarge();
    bool enableDischarge();

    bool disableCharge();
    bool enableCharge();

    bool disableBothFETs();

    bool enterShipMode();
    bool isInitialized() const { return initialized_; }
    bool startBalancing(BMS_State& bmsState);
    bool stopBalancing(BMS_State& bmsState);
    bool clearFault();
    bool emergencyShutdown();
    BMS_Fault_t translateChipFault(uint8_t fault_register);
    bool saveToStorage();
    bool loadFromStorage();
    bool resetBatteryData();
    static BMS_Config_t getDefaultConfig(uint8_t cell_count, BatteryChemistry_t chemistry);

    float getSelfConsumption_mA() const { return self_consumption_mA_; }
    uint8_t getSCSegmentCount() const { return sc_segment_count_; }
    uint8_t getSCTotalSegments() const { return sc_total_segments_; }
    uint32_t getSCLastUpdate() const { return sc_last_update_; }
    uint32_t getSCLastCheck() const { return sc_last_check_; }

    const float* getInternalResistance() const { return ir_result_mΩ_; }
    uint8_t getIRSampleCount() const { return ir_sample_count_; }

    void updateInternalResistance(const float* ir_data, uint8_t sample_count) {
        for (uint8_t i = 0; i < 5; i++) ir_result_mΩ_[i] = ir_data[i];
        ir_sample_count_ = sample_count;
        saveIRData();
    }

    void updateSelfConsumption(float mA, uint8_t seg_count, uint8_t total_segments, uint32_t update_time, uint32_t check_time) {
        self_consumption_mA_ = mA;
        sc_segment_count_ = seg_count;
        sc_total_segments_ = total_segments;
        sc_last_update_ = update_time;
        sc_last_check_ = check_time;
        saveSelfConsumption();
    }

    void updateSCLastCheck(uint32_t check_time, uint8_t total_segments = 0) {
        sc_last_check_ = check_time;
        if (total_segments > 0) sc_total_segments_ = total_segments;
    }
    bool applyNewConfig(const BMS_Config_t& config);
    void applyPendingConfig();

    BQ76920 bq76920_;
    BMS_Config_t config_;
    BMS_Statistics_t stats_;
    PowerNvs preferences_;

    bool initialized_;
    bool available_;
    bool discharge_enabled_;
    bool charge_enabled_;
    uint8_t i2c_failure_count_;
    bool i2c_power_enabled_;

    bool ov_fault_latched_;
    bool uv_fault_latched_;

    unsigned long last_init_retry_;

    unsigned long last_fast_update_;
    unsigned long last_medium_update_;
    unsigned long last_slow_update_;
    unsigned long last_periodic_update_;
    unsigned long last_day_update_;
    unsigned long last_cc_update_;

    double current_remaining_capacity;
    double accumulated_charge_mAh;
    double accumulated_discharge_mAh;
    bool cc_ready_pending_;

    bool soc_initialized_;
    float last_stable_soc_;
    unsigned long last_soc_update_timestamp_;

    SOH_Learning_Context_t soh_learning_ctx_;
    unsigned long soc_stable_start_time_;
    bool soc_waiting_for_stable_;

    BMS_Fault_t hardware_fault_wait_;

    bool is_quiescent_;
    unsigned long quiescent_start_time_;

    bool temporary_soh_active_;
    static const int QUIESCENT_CURRENT_THRESHOLD = 5;
    static const unsigned long QUIESCENT_TIME_THRESHOLD = 10000;
    void updateQuiescentState(const BMS_State& bmsState);

    bool full_charge_calibrated_;
    bool empty_discharge_calibrated_;
    bool provisional_empty_ = false;
    unsigned long last_full_charge_time_;
    unsigned long last_empty_discharge_time_;

    double cc_accumulated_raw_mAh_;

    float cc_offset_lsb_ = 0.0f;
    bool cc_zero_window_ = false;
    float cc_zero_sum_lsb_ = 0.0f;
    uint16_t cc_zero_cnt_ = 0;
    static const uint16_t CC_ZERO_BLOCK_SAMPLES = 1200;

    unsigned long last_cc_read_ms_ = 0;
    bool ccFresh() const { return last_cc_read_ms_ && millis() - last_cc_read_ms_ <= 5000; }
    int16_t latest_current_mA_ = 0;

    float soc_error_est_pct_ = 5.0f;
    unsigned long last_calib_recommend_ms_ = 0;
    float getSocErrorEstimate() const { return soc_error_est_pct_; }
    float getCCOffsetLsb() const { return cc_offset_lsb_; }

    bool rest_sampled_ = false;

    float partial_cycles_;

    bool config_update_pending_;
    BMS_Config_t pending_config_;

    std::atomic<PendingFETAction> pending_fet_action_;
    void processPendingFETAction();

    bool queueFETAction(PendingFETAction action);

    void updateSOC(BMS_State& bmsState);
    void checkCriticalFaults(BMS_State& bmsState);
    void evaluateAndExecuteBalancing(BMS_State& bmsState);
    bool updateBasicInfo(BMS_State& bmsState);
    bool validateConfig(const BMS_Config_t& config);

    void handleBmsAlertInterrupt(uint8_t call_tag = 0);
    void handleCommunicationLoss(BMS_State& bmsState);

    float calculateSOC_Voltage(const BMS_State& bmsState);
    float calculateSOC_FromVoltage(uint16_t voltage_mv);
    float calculateSOC_Coulomb();
    float getAvailableCapacity() const;
    float getTemperatureCompensatedCapacity(float temperature) const;
    bool processCoulombCounterData();
    void compensateSelfDischarge(unsigned long delta_time_ms);
    void detectFullChargeCalibration(BMS_State& bmsState);
    void detectEmptyDischargeCalibration(BMS_State& bmsState);
    void updateSOHLearning(BMS_State& bmsState);
    void accumulatePartialCycle(float delta_mah);
    BQ76920_InitConfig generateChipConfig(const BMS_Config_t& config);

    inline void i2cPowerOn() {
        if (!i2c_power_enabled_) {
            gpio_set_level(static_cast<gpio_num_t>(BQ76920_I2CVCC_PIN), 1);
            esp_rom_delay_us(900);
            i2c_power_enabled_ = true;
        }
    }
    inline void i2cPowerOff() {
        if (i2c_power_enabled_) {
            gpio_set_level(static_cast<gpio_num_t>(BQ76920_I2CVCC_PIN), 0);
            i2c_power_enabled_ = false;
        }
    }

    unsigned long last_balancing_stop_time_ = 0;
    static const unsigned long BALANCE_COUNT_INTERVAL = 600000;

    RawSample raw_buffer_[RAW_BUFFER_SIZE];
    uint8_t raw_buffer_idx_ = 0;
    uint32_t last_raw_sample_time_ = 0;

    static const uint8_t BURST_BUFFER_SIZE = 5;
    BurstSample burst_buffer_[BURST_BUFFER_SIZE];
    uint8_t burst_buffer_idx_ = 0;

    uint32_t raw_call_count_ = 0;
    uint32_t raw_skip_ntp_ = 0;
    uint32_t raw_skip_interval_ = 0;
    uint32_t raw_flush_count_ = 0;
    uint32_t raw_flush_fail_ = 0;
    float self_consumption_mA_ = 0.0f;
    uint8_t sc_segment_count_ = 0;
    uint8_t sc_total_segments_ = 0;
    uint32_t sc_last_update_ = 0;
    uint32_t sc_last_check_ = 0;

    void collectRawSample(const BMS_State& bmsState);
    void flushRawBuffer();
    void flushBurstBuffer();
    void cleanupOldRawFiles();
    void loadSelfConsumption();
    void saveSelfConsumption();
    void loadIRData();
    void saveIRData();

    float ir_result_mΩ_[5] = {};
    uint8_t ir_sample_count_ = 0;
};

#endif
