#include "bms.h"
#include "protection.h"
#include "bms_ncm.h"
#include "bms_lfp.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include <math.h>
#include "power_nvs.h"
#include <dirent.h>
#include <unistd.h>
#include <ctime>
#include <cstdio>
#include "event_bus.h"
#include "time_utils.h"
#include "debug.h"

BMS* BMS::instancePtr = nullptr;

BMS::BMS(I2CInterface& i2c_interface, const BMS_Config_t& config)
    : bq76920_(i2c_interface), config_(config), initialized_(false), available_(false),
      discharge_enabled_(false), charge_enabled_(false), i2c_failure_count_(0), i2c_power_enabled_(false),
      ov_fault_latched_(false), uv_fault_latched_(false), last_init_retry_(0),
      last_fast_update_(0), last_medium_update_(0), last_slow_update_(0),
      last_periodic_update_(0), last_day_update_(0), last_cc_update_(0),
      current_remaining_capacity(-1.0),
      accumulated_charge_mAh(0.0f), accumulated_discharge_mAh(0.0f),
      cc_ready_pending_(false), soc_initialized_(false), last_stable_soc_(50.0f),
      last_soc_update_timestamp_(0),
      soc_stable_start_time_(0), soc_waiting_for_stable_(false),
      hardware_fault_wait_(BMS_FAULT_NONE),
      is_quiescent_(false), quiescent_start_time_(0),
      temporary_soh_active_(false),
      full_charge_calibrated_(false),
      empty_discharge_calibrated_(false),
      last_full_charge_time_(0),
      last_empty_discharge_time_(0),
      cc_accumulated_raw_mAh_(0.0f),
      partial_cycles_(0.0f),
      config_update_pending_(false),
      pending_fet_action_(FET_ACTION_NONE) {

    memset(&stats_, 0, sizeof(BMS_Statistics_t));

    memset(&soh_learning_ctx_, 0, sizeof(SOH_Learning_Context_t));

    preferences_.open(BMS_PREFS_NAMESPACE);
    DBG.println("BMS: Constructor done");
}

BMS* BMS::create(BatteryChemistry_t chemistry, I2CInterface& i2c_interface,
                 const BMS_Config_t& config) {
    switch (chemistry) {
        case CHEM_LFP: return new BMS_LFP(i2c_interface, config);
        case CHEM_NCM:
        default:
            return new BMS_NCM(i2c_interface, config);
    }
}

BMS_Config_t BMS::getDefaultConfig(uint8_t cell_count, BatteryChemistry_t chemistry) {
    const ChemistryLimits& L = getChemistryLimits(chemistry);
    return {
        .config_version = BMS_CONFIG_VERSION,
        .cell_count = cell_count,
        .chemistry = (uint8_t)chemistry,
        .nominal_capacity_mAh = 2000,
        .cell_ov_threshold = L.recommended_ov_mV,
        .cell_uv_threshold = L.recommended_uv_mV,
        .cell_ov_recover = L.recommended_ov_rec_mV,
        .cell_uv_recover = L.recommended_uv_rec_mV,
        .max_charge_current = 2000,
        .max_discharge_current = 12000,
        .short_circuit_threshold = 20000,
        .temp_overheat_threshold = 65.0f,
        .balancing_enabled = true,
        .balancing_voltage_diff = 20.0f
    };
}

bool BMS::begin() {
    DBG.println("BMS: Initializing...");

    instancePtr = this;

    if (!validateConfig(config_)) {
        DBG.println("BMS: Invalid config");
        return false;
    }

    loadFromStorage();

    uint8_t stored_chem = preferences_.getUChar(PREFS_KEY_DATA_CHEM, (uint8_t)CHEM_NCM);
    if (stored_chem != (uint8_t)chemistry()) {
        DBG.printf("BMS: stored data chemistry %u != %u, resetting battery data\n",
            stored_chem, (uint8_t)chemistry());
        initialized_ = true;
        resetBatteryData();
        initialized_ = false;

        memset(ir_result_mΩ_, 0, sizeof(ir_result_mΩ_));
        ir_sample_count_ = 0;
        saveIRData();
        preferences_.putUChar(PREFS_KEY_DATA_CHEM, (uint8_t)chemistry());
    }

    if (stats_.soh <= 0 || stats_.soh > 100) {
        stats_.soh = 100.0f;
        DBG.println("BMS: SOH reset to 100%");
    }

    float q_max = getAvailableCapacity();
    if (current_remaining_capacity >= 0 && current_remaining_capacity <= q_max) {
        DBG.printf("BMS: Restored capacity: %.1f mAh (%.1f%%)\n",
            current_remaining_capacity, (current_remaining_capacity / q_max) * 100.0f);
    } else {
        current_remaining_capacity = -1.0f;
        DBG.println("BMS: No valid stored capacity, will init from OCV");
    }

    soc_initialized_ = false;
    full_charge_calibrated_ = false;
    empty_discharge_calibrated_ = false;

    DBG.printf("BMS: SOH=%.1f%%, waiting for OCV init\n", stats_.soh);

    EventBus::getInstance().subscribe(EVT_BMS_ALARM_INTERRUPT,
        [](EventType type, void* param) {

            if (BMS::instancePtr) {
                BMS::instancePtr->handleBmsAlertInterrupt(0);
            }
        });
    initialized_ = true;
    available_ = configureChip(true);
    return true;
}

bool BMS::configureChip(bool startup) {
    last_init_retry_ = millis();
    sample_valid_ = false;
    cc_ready_pending_ = false;
    i2cPowerOn();
    bool charge = false, discharge = false;
    if (!bq76920_.getMOS(charge, discharge)) {
        fet_confirmed_ = false;
        return false;
    }
    handleBmsAlertInterrupt();
    const bool keepDischarge = discharge && (startup || (fet_confirmed_ && discharge_enabled_)) &&
        status_valid_ && !low_soc_blocked_ && !shutdown_locked_ && !protection_active_ &&
        !uv_fault_latched_ && pending_fet_action_ == FET_ACTION_NONE;
    if (!writeFets(false, keepDischarge)) return false;
    if (!status_valid_ || shutdown_locked_) return false;
    auto chip_config = generateChipConfig(config_);
    if (!bq76920_.initializeChip(chip_config)) return false;
    handleBmsAlertInterrupt();
    if (!status_valid_ || shutdown_locked_) return false;
    fet_confirmed_ = bq76920_.getMOS(charge, discharge);
    if (!fet_confirmed_) return false;
    charge_enabled_ = charge;
    discharge_enabled_ = discharge;
    const bool preserve = keepDischarge && discharge && !protection_active_ && pending_fet_action_ == FET_ACTION_NONE;
    if ((charge || (discharge && !preserve)) && !writeFets(false, preserve)) return false;
    i2c_failure_count_ = 0;
    invalid_sample_streak_ = 0;   // 与 i2c_failure_count_ 同步归零，失联周期不滞留旧水位
    return true;
}

void BMS::update(System_Global_State& globalState) {
    if (!initialized_) {
        globalState.bms.is_connected = false;
        return;
    }

    unsigned long current_time = millis();
    BMS_State& bmsState = globalState.bms;
    bmsState.chemistry = (uint8_t)chemistry();
    bmsState.soc_error_est = soc_error_est_pct_;

    if (config_update_pending_ && (available_ || current_time - last_init_retry_ >= 30000)) {
        applyPendingConfig();
    } else if (!available_ && !shutdown_locked_ && current_time - last_init_retry_ >= 30000) {
        available_ = configureChip();
    }
    bmsState.is_connected = available_ && sample_valid_ && !config_update_pending_;
    if (!available_) {
        bmsState.fault_type = short_locked_ ? BMS_FAULT_SHORT_CIRCUIT : BMS_FAULT_CHIP_ERROR;
        bmsState.bms_mode = BMS_MODE_FAULT;
        if ((!fet_confirmed_ || charge_enabled_ || discharge_enabled_) && millis() - last_fet_check_ >= 1000) {
            last_fet_check_ = millis();
            disableBothFETs();
        }
        processPendingFETAction();
        return;
    }
    if (current_time - last_cc_update_ > 1000 && !cc_ready_pending_) {
        last_cc_update_ = current_time;
        handleBmsAlertInterrupt(2);
        if (!status_valid_) bmsState.is_connected = false;
    }

    cc_zero_window_ = globalState.power.ac_present &&
                      !globalState.power.charger_enabled &&
                      is_quiescent_;

    if (cc_ready_pending_) {
        last_cc_update_ = current_time;
        processCoulombCounterData();
    }

    if (last_fast_update_ == 0) {
        last_medium_update_ = last_slow_update_ = last_periodic_update_ = last_day_update_ = current_time;
    }

    unsigned long fast_interval = is_quiescent_ ? 2000 : 500;
    unsigned long medium_interval = is_quiescent_ ? 4000 : 1000;
    unsigned long slow_interval = is_quiescent_ ? 30000 : 10000;

    bool do_fast = (current_time - last_fast_update_ >= fast_interval) ||
                   (!sample_valid_ && !i2c_failure_count_) ||
                   (hardware_fault_wait_ != BMS_FAULT_NONE && bmsState.fault_type == BMS_FAULT_NONE);
    bool do_medium = (current_time - last_medium_update_ >= medium_interval);
    bool do_slow = (current_time - last_slow_update_ >= slow_interval);
    bool do_periodic = (current_time - last_periodic_update_ >= 60000);
    bool do_day = (current_time - last_day_update_ >= 86400000);

    if (do_fast) {
        handleBmsAlertInterrupt(2);
        sample_valid_ = updateBasicInfo(bmsState) && status_valid_;
        bmsState.is_connected = sample_valid_ && !config_update_pending_;
        if (sample_valid_) {
            i2c_failure_count_ = 0;
            bmsState.last_update_time = millis();
            updateQuiescentState(bmsState);
        } else {
            handleCommunicationLoss(bmsState);
        }
        checkCriticalFaults(bmsState);
        last_fast_update_ = current_time;
    }

    const bool sample_valid = bmsState.is_connected;
    if (do_fast && !sample_valid) invalidateLearning();
    if (bmsState.balancing_active && (!sample_valid || protection_active_ || shutdown_locked_ ||
        bmsState.current < -5 || bmsState.current > 50 || !balancingPermitted(bmsState))) stopBalancing(bmsState);

    if (do_periodic) {
        if (i2c_failure_count_ < 10) {
            i2cPowerOn();
            bq76920_.readAllRegisters(bmsState.bq76920_registers);
            if (sample_valid) evaluateAndExecuteBalancing(bmsState);
        }
    }

    processPendingFETAction();

    if (do_medium) {
        if (sample_valid) {
            if (!ccFresh()) {
                soh_learning_ctx_ = {};
                resetAnchorTracking(false);
            }
            updateSOC(bmsState);
            bmsState.capacity_remaining = current_remaining_capacity;
            detectFullChargeCalibration(bmsState);
            detectEmptyDischargeCalibration(bmsState);
        }
        last_medium_update_ = current_time;
    }

    if (do_slow) {
        if (sample_valid && ccFresh()) updateSOHLearning(bmsState);
        bmsState.soh = stats_.soh;
        bmsState.cycle_count = stats_.total_cycles;
        if (sample_valid) collectRawSample(bmsState);
        flushBurstBuffer();

        if (soc_error_est_pct_ > 5.0f &&
            (last_calib_recommend_ms_ == 0 ||
             current_time - last_calib_recommend_ms_ >= 86400000UL)) {
            last_calib_recommend_ms_ = current_time;
            EventBus::getInstance().publish(EVT_BMS_CALIBRATION_RECOMMENDED, &soc_error_est_pct_);
            DBG.printf("BMS: SOC error budget %.1f%% > 5%%, calibration charge recommended\n",
                soc_error_est_pct_);
        }

        last_slow_update_ = current_time;
    }

    if (do_periodic) {
        bmsState.balancing_events_total = (stats_.balancing_events >> 50) & 0x3FFF;
        for (uint8_t i = 0; i < config_.cell_count && i < 5; i++) {
            uint8_t cell_shift = i * 10;
            bmsState.cell_balancing_count[i] = (stats_.balancing_events >> cell_shift) & 0x3FF;
        }
        last_periodic_update_ = current_time;
    }

    if (do_day) {
        saveToStorage();
        last_day_update_ = current_time;
    }
    bmsState.soc_provisional = soc_initialized_ && soc_waiting_for_stable_;
    bmsState.soc_error_est = soc_error_est_pct_;
    if (bmsState.current < 50) i2cPowerOff();

}

bool BMS::queueFETAction(PendingFETAction action) {

    if (!initialized_) return false;
    if (action == FET_ACTION_EMERGENCY_SHUTDOWN || action == FET_ACTION_ENTER_SHIP_MODE)
        shutdown_locked_ = true;
    if (power_logic::restoresFet(action) && (!available_ || !sample_valid_ || protection_active_ || shutdown_locked_)) return false;
    return power_logic::enqueueFet(pending_fet_action_, action);
}

bool BMS::disableDischarge() {
    return queueFETAction(FET_ACTION_DISABLE_DISCHARGE);
}

bool BMS::enableDischarge() {
    return queueFETAction(FET_ACTION_ENABLE_DISCHARGE);
}

bool BMS::disableCharge() {
    return queueFETAction(FET_ACTION_DISABLE_CHARGE);
}

bool BMS::enableCharge() {
    return queueFETAction(FET_ACTION_ENABLE_CHARGE);
}

bool BMS::disableBothFETs() {
    return queueFETAction(FET_ACTION_DISABLE_BOTH);
}

bool BMS::enterShipMode() {
    if (!initialized_ || !available_) return false;
    return queueFETAction(FET_ACTION_ENTER_SHIP_MODE);
}

void BMS::processAlertStatus(uint8_t fault_reg) {

    uint8_t real_faults = fault_reg & (~STAT_CC_READY);
    hardware_fault_bits_ |= real_faults;
    if (real_faults & STAT_OV) ov_fault_latched_ = true;
    if (real_faults & STAT_UV) uv_fault_latched_ = true;
    if (real_faults & STAT_SCD) short_locked_ = true;

    if (real_faults == 0 && (fault_reg & STAT_CC_READY)) {

        cc_ready_pending_ = true;
        return;
    }

    if (real_faults != 0) {
        cc_ready_pending_ = false;
        BMS_Fault_t chip_fault = translateChipFault(real_faults);
        if (chip_fault != BMS_FAULT_NONE) {

            protection_active_ = true;
            if (short_locked_) emergencyShutdown();
            else if (real_faults == STAT_OV) disableCharge();
            else if (real_faults == STAT_UV) disableDischarge();
            else disableBothFETs();
            if (hardware_fault_wait_ != BMS_FAULT_SHORT_CIRCUIT &&
                (hardware_fault_wait_ != BMS_FAULT_OVER_CURRENT || chip_fault == BMS_FAULT_SHORT_CIRCUIT)) {
                hardware_fault_wait_ = chip_fault;
            }
        }
    }
}

void BMS::handleBmsAlertInterrupt(uint8_t call_tag) {
    i2cPowerOn();
    uint8_t fault_reg = 0;
    status_valid_ = bq76920_.readRegister(STATUS_REG_ADDR, &fault_reg);
    if (!status_valid_) {
        // 读失败按全 0 状态处理（与原固件 getFaultStatus 语义一致）：ALERT 线上
        // 一次读失败不足以证明故障，直关 FET 会让一次总线 CRC 毛刺变成输出闪断；
        // 持续通信劣化由采样路径 handleCommunicationLoss 的 5 次去抖兜底
        sample_valid_ = false;
        processAlertStatus(0);
        return;
    }
    processAlertStatus(fault_reg);
}

void BMS::handleCommunicationLoss(BMS_State& bmsState) {
    if (i2c_failure_count_ < 255) ++i2c_failure_count_;
    if (i2c_failure_count_ >= 5) {
        available_ = false;
        last_init_retry_ = millis();
    }
}

static uint16_t balancingHysteresis_mV(uint16_t start_threshold_mV) {
    uint16_t h = (start_threshold_mV >= 10) ? 2 : 1;
    if (start_threshold_mV < h + 2) {
        h = (start_threshold_mV > 2) ? (start_threshold_mV - 2) : 0;
    }
    return h;
}

bool BMS::startBalancing(BMS_State& bmsState) {
    if (!initialized_ || !sample_valid_ || !bmsState.is_connected || protection_active_ || shutdown_locked_ || !config_.balancing_enabled) return false;

    bool valid_data = (bmsState.cell_voltage_max > limits().valid_cell_min_mV &&
                       bmsState.cell_voltage_max < limits().valid_cell_max_mV &&
                       bmsState.cell_voltage_min > limits().valid_cell_min_mV &&
                       bmsState.cell_voltage_min < limits().valid_cell_max_mV);
    if (!valid_data) return false;

    uint8_t balance_mask = 0;
    const uint16_t* cell_voltages = bmsState.cell_voltages;
    uint16_t start_threshold = bmsState.cell_voltage_min + (uint16_t)config_.balancing_voltage_diff;

    uint16_t stop_threshold = start_threshold - balancingHysteresis_mV((uint16_t)config_.balancing_voltage_diff);

    for (uint8_t i = 0; i < config_.cell_count; i++) {
        bool already_balancing = bmsState.balance_mask & (1 << i);
        uint16_t threshold_voltage = already_balancing ? stop_threshold : start_threshold;
        bool should_balance = (cell_voltages[i] > threshold_voltage);
        if (should_balance && i > 0 && (balance_mask & (1 << (i - 1)))) {
            should_balance = false;
        }
        if (should_balance) balance_mask |= (1 << i);
    }

    if (balance_mask == 0) return false;

    i2cPowerOn();

    if (bq76920_.setCellBalance(balance_mask)) {
        auto countCells = [&](uint8_t mask) {
            for (uint8_t i=0; i<config_.cell_count; ++i) {
                const unsigned shift=i*10;
                if ((mask & (1u<<i)) && ((stats_.balancing_events>>shift)&0x3ffu)<0x3ffu)
                    stats_.balancing_events += uint64_t{1}<<shift;
            }
        };

        if (!bmsState.balancing_active) {
            unsigned long current_time = millis();
            bool should_count = false;

            if (last_balancing_stop_time_ != 0) {

                if (current_time - last_balancing_stop_time_ >= BALANCE_COUNT_INTERVAL) {
                    should_count = true;
                }
                last_balancing_stop_time_ = 0;
            } else {

                should_count = true;
            }

            if (should_count) {
                countCells(balance_mask);
                if ((stats_.balancing_events>>50)<0x3fffu) stats_.balancing_events += uint64_t{1}<<50;
            }
        }

        else if (bmsState.balance_mask != balance_mask) {
            uint8_t added = balance_mask & ~bmsState.balance_mask;
            if (added) {
                countCells(added);
                EventBus::getInstance().publish(EVT_BMS_BALANCING_STARTED, &balance_mask);
            }
        }

        bmsState.balance_mask = balance_mask;

        if (!bmsState.balancing_active) {
            EventBus::getInstance().publish(EVT_BMS_BALANCING_STARTED, &balance_mask);
        }
        bmsState.balancing_active = true;
        return true;
    }
    return false;
}

bool BMS::stopBalancing(BMS_State& bmsState) {
    if (!initialized_) return false;
    i2cPowerOn();
    if (bq76920_.setCellBalance(0)) {
        if (bmsState.balancing_active) {
            EventBus::getInstance().publish(EVT_BMS_BALANCING_STOPPED, nullptr);
            last_balancing_stop_time_ = millis();
            bmsState.balancing_active = false;
            bmsState.balance_mask = 0;
        }
        return true;
    }
    return false;
}

void BMS::evaluateAndExecuteBalancing(BMS_State& bmsState) {
    if (!initialized_ || !config_.balancing_enabled) {
        if (initialized_) stopBalancing(bmsState);
        return;
    }

    const int16_t BALANCING_MAX_CURRENT_MA = 50;
    bool is_current_suitable = (bmsState.current >= -5 && bmsState.current <= BALANCING_MAX_CURRENT_MA);
    if (!is_current_suitable) {
        stopBalancing(bmsState);
        return;
    }

    bool valid_reading = false;
    for (uint8_t i = 0; i < config_.cell_count; i++) {
        if (bmsState.cell_voltages[i] > limits().valid_cell_min_mV &&
            bmsState.cell_voltages[i] < limits().valid_cell_max_mV) {
            valid_reading = true;
            break;
        }
    }
    if (!valid_reading) {
        stopBalancing(bmsState);
        return;
    }

    if (!balancingPermitted(bmsState)) {
        stopBalancing(bmsState);
        return;
    }

    uint16_t voltage_diff = bmsState.cell_voltage_max - bmsState.cell_voltage_min;
    uint16_t start_diff = (uint16_t)config_.balancing_voltage_diff;
    uint16_t stop_diff = start_diff - balancingHysteresis_mV(start_diff);

    if (bmsState.balancing_active) {

        if (voltage_diff < stop_diff) {
            stopBalancing(bmsState);
            return;
        }
    } else {

        if (voltage_diff < start_diff) {
            return;
        }
    }

    float min_balancing_soc;
    if (voltage_diff >= 200) {
        min_balancing_soc = 50.0f;
    } else if (voltage_diff >= 150) {
        min_balancing_soc = 60.0f;
    } else if (voltage_diff >= 100) {
        min_balancing_soc = 65.0f;
    } else if (voltage_diff >= 50) {
        min_balancing_soc = 70.0f;
    } else {
        min_balancing_soc = 75.0f;
    }

    if (bmsState.soc < min_balancing_soc) {
        stopBalancing(bmsState);
        return;
    }

    if (!startBalancing(bmsState)) {

        if (bmsState.balancing_active) {
            stopBalancing(bmsState);
        } else {
            bmsState.balancing_active = false;
            bmsState.balance_mask = 0;
        }
    }
}

bool BMS::clearFault() {
    if (!initialized_) return false;
    i2cPowerOn();
    if (!sample_valid_ || short_locked_ || shutdown_locked_ || protection_active_) return false;
    return bq76920_.clearFaults(hardware_fault_bits_ & ~STAT_SCD);
}

bool BMS::emergencyShutdown() {
    if (!initialized_) return false;
    return queueFETAction(FET_ACTION_EMERGENCY_SHUTDOWN);
}

bool BMS::socReady() const {
    return available_ && sample_valid_ && !config_update_pending_ && soc_initialized_ && !soc_waiting_for_stable_;
}

bool BMS::writeFets(bool charge, bool discharge) {
    i2cPowerOn();
    fet_confirmed_ = bq76920_.trySetMOS(charge, discharge);
    if (!fet_confirmed_) return false;
    charge_enabled_ = charge;
    discharge_enabled_ = discharge;
    return true;
}

void BMS::reconcileFets(bool normal, bool lowSocBlocked, bool allowUvCharge) {
    if (!initialized_) return;
    const bool newlyBlocked = lowSocBlocked && !low_soc_blocked_;
    low_soc_blocked_ = lowSocBlocked;
    auto action = pending_fet_action_.load();
    if (power_logic::restoresFet(action)) {
        if (!pending_fet_action_.compare_exchange_strong(action, FET_ACTION_NONE)) return;
    } else if (action != FET_ACTION_NONE) {
        if (lowSocBlocked && action == FET_ACTION_DISABLE_CHARGE) disableBothFETs();
        processPendingFETAction();
        return;
    }
    // 失联判定与 checkCriticalFaults 同一把去抖尺（连续 3 次无效）：单次毛刺样本
    // 不拆 FET；连续劣化到 available_=false 时另有 CHIP_ERROR 兜底
    if (shutdown_locked_ || !available_ || (!sample_valid_ && invalid_sample_streak_ >= 3)) {
        if (!fet_confirmed_ || charge_enabled_ || discharge_enabled_) writeFets(false, false);
        return;
    }
    const bool restore = normal && sample_valid_ && !config_update_pending_ && !protection_active_ && status_valid_ &&
                         hardware_fault_wait_ == BMS_FAULT_NONE && !ov_fault_latched_ && !uv_fault_latched_;
    const bool uvOnly = allowUvCharge && sample_valid_ && status_valid_ && !config_update_pending_ &&
        uv_fault_latched_ && !ov_fault_latched_ && !short_locked_ && !(hardware_fault_bits_ & ~STAT_UV);
    if (uvOnly && (!fet_confirmed_ || !charge_enabled_ || discharge_enabled_)) {
        i2cPowerOn();
        uint8_t status=0;
        if (!bq76920_.readRegister(STATUS_REG_ADDR,&status)) return;
        if (status & ~(STAT_UV | STAT_CC_READY)) {
            processAlertStatus(status);
            processPendingFETAction();
            return;
        }
        if (!writeFets(true,false)) writeFets(false,false);
        return;
    }
    const bool charge = restore || (fet_confirmed_ && charge_enabled_);
    const bool discharge = !lowSocBlocked && ((restore && soc_initialized_) || (fet_confirmed_ && discharge_enabled_));
    if (lowSocBlocked && !newlyBlocked && millis() - last_fet_check_ < 250) return;
    if (fet_confirmed_ && charge == charge_enabled_ && discharge == discharge_enabled_) {
        if (!lowSocBlocked || (!newlyBlocked && millis() - last_fet_check_ < 1000)) return;
        last_fet_check_ = millis();
        i2cPowerOn();
        bool actualCharge = false, actualDischarge = false;
        if (bq76920_.getMOS(actualCharge, actualDischarge) && !actualDischarge && actualCharge == charge) return;
    }
    i2cPowerOn();
    if (shutdown_locked_ || pending_fet_action_ != FET_ACTION_NONE) return;
    if ((charge || discharge) && restore) {
        handleBmsAlertInterrupt();
        if (!status_valid_ || protection_active_ || shutdown_locked_ || pending_fet_action_ != FET_ACTION_NONE) {
            if (lowSocBlocked) disableDischarge();
            processPendingFETAction();
            return;
        }
    }
    if (!restore && charge) {
        bool actualCharge = false, actualDischarge = false;
        if (!bq76920_.getMOS(actualCharge, actualDischarge) || !actualCharge) {
            writeFets(false, false);
            return;
        }
    }
    last_fet_check_ = millis();
    if (!writeFets(charge, discharge)) {
        bool actualCharge = false, actualDischarge = false;
        const bool keep = discharge && discharge_enabled_ && !shutdown_locked_ &&
            bq76920_.getMOS(actualCharge, actualDischarge) && actualDischarge;
        writeFets(false, keep);
    }
}

void BMS::processPendingFETAction() {
    PendingFETAction action = pending_fet_action_;
    if (action == FET_ACTION_NONE || power_logic::restoresFet(action)) return;
    if (!fet_confirmed_ && action != FET_ACTION_EMERGENCY_SHUTDOWN && millis() - last_fet_check_ < 250) return;

    i2cPowerOn();
    if (pending_fet_action_ != action) return;
    bool charge = false, discharge = false;
    const bool keep = available_ && sample_valid_ && fet_confirmed_ && !shutdown_locked_ &&
                      (action == FET_ACTION_DISABLE_DISCHARGE || action == FET_ACTION_DISABLE_CHARGE) &&
                      bq76920_.getMOS(charge, discharge);
    last_fet_check_ = millis();
    if (!writeFets(keep && action == FET_ACTION_DISABLE_DISCHARGE && charge_enabled_ && charge,
                   keep && !low_soc_blocked_ && action == FET_ACTION_DISABLE_CHARGE && discharge_enabled_ && discharge)) return;
    if (action == FET_ACTION_ENTER_SHIP_MODE && !bq76920_.enterShipMode()) return;
    pending_fet_action_.compare_exchange_strong(action, FET_ACTION_NONE);
}

float BMS::getAvailableCapacity() const {
    float q_nominal = (float)config_.nominal_capacity_mAh;

    float q_soh = q_nominal;
    if (stats_.soh > 0 && stats_.soh <= 100) {
        q_soh = q_nominal * (stats_.soh / 100.0f);
    }

    return q_soh;
}

float BMS::getTemperatureCompensatedCapacity(float temperature) const {
    float q_base = getAvailableCapacity();
    float k_temp = 1.0f;

    if (temperature < 0.0f) {

        k_temp = 0.6f + ((temperature + 20.0f) / 20.0f) * 0.2f;
        if (k_temp < 0.6f) k_temp = 0.6f;
        if (k_temp > 0.8f) k_temp = 0.8f;
    } else if (temperature <= 25.0f) {

        k_temp = 0.8f + (temperature / 25.0f) * 0.2f;
    } else if (temperature <= 45.0f) {

        k_temp = 1.0f;
    } else {

        k_temp = 1.0f - ((temperature - 45.0f) / 20.0f) * 0.1f;
        if (k_temp < 0.9f) k_temp = 0.9f;
    }

    return q_base * k_temp;
}

void BMS::compensateSelfDischarge(unsigned long delta_time_ms) {
    if (delta_time_ms == 0) return;

    float days = (float)delta_time_ms / (1000.0f * 3600.0f * 24.0f);
    float q_max = getAvailableCapacity();

    float sc_rate = self_consumption_mA_ * 24.0f / q_max;

    float loss_mah = q_max * sc_rate * days;

    current_remaining_capacity -= loss_mah;
    if (current_remaining_capacity < 0) current_remaining_capacity = 0;

    if (loss_mah > 1.0f) {
        DBG.printf("BMS: Self-discharge %.2fmAh over %.2f days (rate=%.4f)\n", loss_mah, days, sc_rate);
    }
}

void BMS::collectRawSample(const BMS_State& bmsState) {
    raw_call_count_++;

    uint32_t now = getTimestamp();
    if (now < 1000000000) { raw_skip_ntp_++; return; }
    if (now - last_raw_sample_time_ < 60) { raw_skip_interval_++; return; }

    if (raw_buffer_idx_ >= RAW_BUFFER_SIZE) {
        flushRawBuffer();
        if (raw_buffer_idx_ >= RAW_BUFFER_SIZE) return;
    }
    RawSample& s = raw_buffer_[raw_buffer_idx_];
    s.timestamp = now;
    s.voltage_mV = bmsState.voltage;
    s.current_mA = bmsState.current;
    s.soc_pct = (uint8_t)std::clamp(bmsState.soc, 0.0f, 100.0f);
    s.temperature = (int8_t)std::clamp(bmsState.temperature, -127.0f, 127.0f);
    for (uint8_t i = 0; i < 5; i++) {
        s.cell_mv[i] = bmsState.cell_voltages[i];
    }

    s.cc_raw = (int32_t)cc_accumulated_raw_mAh_;

    raw_buffer_idx_++;
    last_raw_sample_time_ = now;

    if (raw_buffer_idx_ >= RAW_BUFFER_SIZE) {
        flushRawBuffer();
    }
}

extern SemaphoreHandle_t g_spiffs_mutex;

void BMS::flushRawBuffer() {
    raw_flush_count_++;
    if (raw_buffer_idx_ == 0) return;

    time_t now;
    time(&now);
    struct tm local{};
    struct tm* tm_info = localtime_r(&now, &local);
    if (!tm_info) {
        raw_flush_fail_++;
        raw_buffer_idx_ = 0;
        return;
    }
    char filename[64];
    snprintf(filename, sizeof(filename), "/spiffs/raw/%04d%02d%02d.bin",
             tm_info->tm_year + 1900, tm_info->tm_mon + 1, tm_info->tm_mday);

    if (!g_spiffs_mutex || !xSemaphoreTake(g_spiffs_mutex, 0)) return;

    FILE* file = fopen(filename, "ab");
    if (!file) {
        raw_flush_fail_++;
        if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
        raw_buffer_idx_ = 0;
        return;
    }

    size_t written = fwrite(raw_buffer_, sizeof(RawSample), raw_buffer_idx_, file);
    if (fclose(file) || written != raw_buffer_idx_) raw_flush_fail_++;

    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);

    raw_buffer_idx_ = 0;

    cleanupOldRawFiles();
}

void BMS::flushBurstBuffer() {
    if (burst_buffer_idx_ == 0) return;

    if (!g_spiffs_mutex || !xSemaphoreTake(g_spiffs_mutex, 0)) return;
    constexpr auto path="/spiffs/raw/burst.bin";
    FILE* file = fopen(path, "ab");
    if (file) {
        long length = fseek(file,0,SEEK_END) ? -1 : ftell(file);
        if (length >= 0) {
            const long aligned = length - length % sizeof(BurstSample);
            if (aligned == length || !ftruncate(fileno(file),aligned)) {
                const size_t written = fwrite(burst_buffer_,sizeof(BurstSample),burst_buffer_idx_,file);
                if (!fclose(file) && written == burst_buffer_idx_) burst_buffer_idx_ = 0;
                else if (truncate(path,aligned)) burst_buffer_idx_ = 0;
                file = nullptr;
            }
        }
        if (file) fclose(file);
    }
    xSemaphoreGive(g_spiffs_mutex);
}

void BMS::cleanupOldRawFiles() {
    uint32_t now = getTimestamp();
    if (now < 1000000000) return;

    uint32_t cutoff = now - (30 * 86400);

    if (g_spiffs_mutex && !xSemaphoreTake(g_spiffs_mutex, 0)) return;

    DIR* root = opendir("/spiffs");
    if (root) {
      while (auto* entry = readdir(root)) {
        const char* name = entry->d_name;
        if (*name == '/') ++name;
        if (strlen(name) != 16 || strncmp(name, "raw/", 4) || strcmp(name + 12, ".bin")) continue;
        name += 4;
        int year = 0, month = 0, day = 0;
        if (sscanf(name, "%04d%02d%02d.bin", &year, &month, &day) != 3) continue;
        if (year > 0) {
            struct tm tm_info = {};
            tm_info.tm_year = year - 1900;
            tm_info.tm_mon = month - 1;
            tm_info.tm_mday = day;
            time_t file_time = mktime(&tm_info);

            if (file_time < (time_t)cutoff) {
                char path[64];
                snprintf(path, sizeof(path), "/spiffs/raw/%04d%02d%02d.bin", year, month, day);
                remove(path);
            }
        }
      }
      closedir(root);
    }
    if (g_spiffs_mutex) xSemaphoreGive(g_spiffs_mutex);
}

void BMS::loadSelfConsumption() {
    self_consumption_mA_ = preferences_.getFloat(PREFS_KEY_SELF_CONSUMP, 0.83f);
    if (!(self_consumption_mA_ >= 0 && self_consumption_mA_ <= 20)) self_consumption_mA_ = 0.83f;
    sc_segment_count_ = preferences_.getUInt(PREFS_KEY_SC_SEG_COUNT, 0);
    sc_total_segments_ = preferences_.getUInt(PREFS_KEY_SC_TOTAL_SEG, 0);
    sc_last_update_ = preferences_.getUInt(PREFS_KEY_SC_LAST_UPD, 0);
    sc_last_check_ = preferences_.getUInt(PREFS_KEY_SC_LAST_CHK, 0);
}

void BMS::saveSelfConsumption() {
    const PowerNvs::Batch batch(preferences_);
    preferences_.putFloat(PREFS_KEY_SELF_CONSUMP, self_consumption_mA_);
    preferences_.putUInt(PREFS_KEY_SC_SEG_COUNT, sc_segment_count_);
    preferences_.putUInt(PREFS_KEY_SC_TOTAL_SEG, sc_total_segments_);
    preferences_.putUInt(PREFS_KEY_SC_LAST_UPD, sc_last_update_);
    preferences_.putUInt(PREFS_KEY_SC_LAST_CHK, sc_last_check_);
}

void BMS::loadIRData() {

    preferences_.getBytes(PREFS_KEY_IR_RESULT, ir_result_mΩ_, sizeof(ir_result_mΩ_));
    ir_sample_count_ = preferences_.getUInt(PREFS_KEY_IR_COUNT, 0);
}

void BMS::saveIRData() {
    preferences_.putBytes(PREFS_KEY_IR_RESULT, ir_result_mΩ_, sizeof(ir_result_mΩ_));
    preferences_.putUInt(PREFS_KEY_IR_COUNT, ir_sample_count_);
}

float BMS::calculateSOC_Voltage(const BMS_State& bmsState) {
    if (!initialized_ || !bq76920_.isConnected()) return -1.0f;

    uint16_t ref_cell_mv;
    if (bmsState.current > 100) {
        ref_cell_mv = bmsState.cell_voltage_max;
    } else if (bmsState.current < -100) {
        ref_cell_mv = bmsState.cell_voltage_min;
    } else {
        ref_cell_mv = bmsState.cell_voltage_avg;
    }

    return calculateSOC_FromVoltage(ref_cell_mv);
}

float BMS::calculateSOC_FromVoltage(uint16_t voltage_mv) {
    if (voltage_mv < limits().valid_cell_min_mV ||
        voltage_mv > limits().valid_cell_max_mV) return -1.0f;
    return ocvToSoc(voltage_mv);
}

float BMS::calculateSOC_Coulomb() {

    float q_max = getAvailableCapacity();
    if (q_max <= 0) q_max = (float)config_.nominal_capacity_mAh;
    return std::clamp((current_remaining_capacity / q_max) * 100.0, 0.0, 100.0);
}

bool BMS::applyNewConfig(const BMS_Config_t& config) {
    if (!validateConfig(config)) return false;

    if (config.chemistry != config_.chemistry) {
        DBG.println("BMS: chemistry change requires restart - config rejected");
        return false;
    }

    pending_config_ = config;
    config_update_pending_ = true;

    DBG.println("BMS: Config update marked, will apply in next update cycle");
    return true;
}

void BMS::applyPendingConfig() {
    if (!config_update_pending_ || shutdown_locked_) return;
    config_ = pending_config_;
    invalidateLearning();
    available_ = configureChip();
    config_update_pending_ = !available_;
}

void BMS::updateSOC(BMS_State& bmsState) {
    unsigned long current_time = millis();
    unsigned long delta_ms = current_time - last_soc_update_timestamp_;

    if (last_soc_update_timestamp_ > 0 && soc_initialized_) {
        compensateSelfDischarge(delta_ms);
    }
    last_soc_update_timestamp_ = current_time;

    float q_max = getTemperatureCompensatedCapacity(bmsState.temperature);
    if (q_max <= 0) q_max = (float)config_.nominal_capacity_mAh;

    updateTemporarySOH(bmsState);
    if (stats_.soh > 0 && bmsState.temporary_soh > 0) {
        q_max = q_max * (bmsState.temporary_soh / stats_.soh);
    }

    float stable_current_threshold = config_.nominal_capacity_mAh / 20.0f;

    if (!soc_initialized_) {
        DBG.println("BMS: SOC init starting...");

        if (current_remaining_capacity >= 0 && current_remaining_capacity <= getAvailableCapacity()) {
            last_stable_soc_ = fminf(100.0f, (current_remaining_capacity / q_max) * 100.0f);
            soc_initialized_ = true;
            soc_waiting_for_stable_ = false;
            bmsState.soc = std::clamp(last_stable_soc_, 0.0f, 100.0f);
            DBG.printf("BMS: SOC init from stored capacity: %.1f%%\n", bmsState.soc);
            return;
        }

        if (std::abs(bmsState.current) > stable_current_threshold ||
            (fallbackWaitsForAnchor() && (std::abs(bmsState.current) > QUIESCENT_CURRENT_THRESHOLD ||
             bmsState.cell_voltage_max - bmsState.cell_voltage_min >= 30 || bmsState.balancing_active))) {
            current_remaining_capacity = q_max * 0.5f;
            last_stable_soc_ = 50.0f;
            soc_initialized_ = true;
            soc_waiting_for_stable_ = true;
            soc_error_est_pct_ = 50.0f;
            soc_stable_start_time_ = current_time;
            bmsState.soc = 50.0f;
            DBG.println("BMS: SOC init 50% (high current, waiting for stable)");
            return;
        }

        float soc_ocv = calculateSOC_Voltage(bmsState);
        if (soc_ocv >= 0.0f && soc_ocv <= 100.0f) {
            current_remaining_capacity = q_max * (soc_ocv / 100.0f);
            last_stable_soc_ = soc_ocv;
            soc_waiting_for_stable_ = false;
            DBG.printf("BMS: SOC init by OCV: %.1f%%\n", soc_ocv);
        } else {

            current_remaining_capacity = q_max * 0.5f;
            last_stable_soc_ = 50.0f;
            soc_waiting_for_stable_ = true;
            soc_error_est_pct_ = 50.0f;
            if (soc_waiting_for_stable_) soc_stable_start_time_ = current_time;
            DBG.println("BMS: SOC init default 50% (OCV unavailable)");
        }

        soc_initialized_ = true;
        bmsState.soc = std::clamp(last_stable_soc_, 0.0f, 100.0f);
        DBG.printf("BMS: SOC init done: %.1f%%\n", bmsState.soc);
        return;
    }

    if (soc_waiting_for_stable_ && !fallbackWaitsForAnchor()) {
        if (std::abs(bmsState.current) <= stable_current_threshold) {
            if (current_time - soc_stable_start_time_ >= 60000) {
                float soc_ocv = calculateSOC_Voltage(bmsState);
                if (soc_ocv >= 0.0f && soc_ocv <= 100.0f) {
                    current_remaining_capacity = q_max * (soc_ocv / 100.0f);
                    last_stable_soc_ = soc_ocv;
                    soc_error_est_pct_ = 5.0f;
                    soc_waiting_for_stable_ = false;
                    DBG.printf("BMS: SOC recalibrated by OCV: %.1f%%\n", soc_ocv);
                }
            }
        } else {
            soc_stable_start_time_ = current_time;
        }
    }

    float soc_coulomb = (current_remaining_capacity / q_max) * 100.0f;
    fuseSoc(bmsState, soc_coulomb, q_max);

    float soc_delta = std::abs(bmsState.soc - last_stable_soc_);
    bmsState.soc = std::clamp(last_stable_soc_, 0.0f, 100.0f);
    bmsState.capacity_remaining = current_remaining_capacity;

    if (soc_delta >= 1.0f) {
        EventBus::getInstance().publish(EVT_BMS_SOC_CHANGED, &bmsState.soc);
        DBG.printf("BMS: SOC %.1f%% (delta=%.1f%%)\n", bmsState.soc, soc_delta);
    }
}

void BMS::invalidateLearning() {
    soh_learning_ctx_ = {};
    rest_sampled_ = false;
    is_quiescent_ = false;
    quiescent_start_time_ = 0;
    soc_stable_start_time_ = millis();
    resetAnchorTracking(true);
}

void BMS::recordSohPoint(BMS_State& s, float soc) {
    auto& ctx = soh_learning_ctx_;
    if (!(soc >= 0 && soc <= 100 && s.temperature >= 15 && s.temperature <= 35) ||
        s.balancing_active || s.cell_voltage_max - s.cell_voltage_min >= 30) {
        ctx = {};
        return;
    }
    if (ctx.is_learning) {
        const float delta = soc - ctx.soc_start;
        const double net = cc_accumulated_raw_mAh_ - ctx.ah_start;
        if (fabsf(delta) >= 30 && net * delta > 0) {
            const float ratio = net * 100.0 / (delta * config_.nominal_capacity_mAh);
            if (ratio >= 0.3f && ratio <= 1.2f) {
                const float weight = fabsf(delta) * 0.002f;
                const float old = stats_.soh;
                stats_.soh = std::clamp(old + weight * (100.0f * ratio - old), 40.0f, 100.0f);
                current_remaining_capacity *= stats_.soh / old;
                s.capacity_remaining = current_remaining_capacity;
                s.soh = stats_.soh;
                updateTemporarySOH(s);
            }
        } else if (fabsf(delta) < 30 && soc > 0 && soc < 100) {
            return;
        }
    }
    ctx = {true, soc, cc_accumulated_raw_mAh_};
}

void BMS::updateSOHLearning(BMS_State& s) {
    if (!restSohLearningEnabled() || rest_sampled_ || !is_quiescent_ || !soc_initialized_ ||
        millis() - quiescent_start_time_ < 1800000UL || s.balancing_active) return;
    const float soc = calculateSOC_Voltage(s);
    if (soc < 0) return;
    rest_sampled_ = true;
    const float old = stats_.soh;
    recordSohPoint(s, soc);
    if (old != stats_.soh) saveToStorage();
}

void BMS::detectFullChargeCalibration(BMS_State& bmsState) {
    float cutoff_current = config_.nominal_capacity_mAh / 20.0f;
    unsigned long current_time = millis();

    if (isFullChargeAnchor(bmsState, cutoff_current) &&
        (!full_charge_calibrated_ || current_time - last_full_charge_time_ > 600000)) {

        if (ccFresh()) {
            onFullChargeAnchor(bmsState);
            if (restSohLearningEnabled()) recordSohPoint(bmsState, 100.0f);
        }
        float q_max = getTemperatureCompensatedCapacity(bmsState.temperature);
        bmsState.soh = stats_.soh;
        updateTemporarySOH(bmsState);
        soc_waiting_for_stable_ = false;

        float old_soc = bmsState.soc;
        current_remaining_capacity = q_max;
        last_stable_soc_ = 100.0f;
        bmsState.soc = 100.0f;
        bmsState.capacity_remaining = current_remaining_capacity;
        full_charge_calibrated_ = true;
        last_full_charge_time_ = current_time;

        cc_accumulated_raw_mAh_ = 0.0f;
        soh_learning_ctx_.ah_start = 0;
        soc_error_est_pct_ = 1.0f;

        saveToStorage();

        DBG.printf("BMS: FULL CHARGE calibration: %.1f%% -> 100%% (cap=%.1fmAh)\n",
            old_soc, q_max);
        EventBus::getInstance().publish(EVT_BMS_SOC_CHANGED, &bmsState.soc);
    }
}

void BMS::detectEmptyDischargeCalibration(BMS_State& bmsState) {
    float cutoff_current = config_.nominal_capacity_mAh / 20.0f;
    unsigned long current_time = millis();

    if (isEmptyAnchor(bmsState, cutoff_current) &&
        (!empty_discharge_calibrated_ || current_time - last_empty_discharge_time_ > 600000 ||
         (provisional_empty_ && emptyAnchorSoc(bmsState) == 0))) {
        float anchor_soc = emptyAnchorSoc(bmsState);

        provisional_empty_ = anchor_soc > 0;
        if (ccFresh()) {
            onEmptyDischargeAnchor(bmsState);
            if (restSohLearningEnabled()) recordSohPoint(bmsState, anchor_soc);
        }
        if (provisional_empty_) anchor_soc = fminf(anchor_soc, bmsState.soc);
        float q_max = getTemperatureCompensatedCapacity(bmsState.temperature);
        bmsState.soh = stats_.soh;
        updateTemporarySOH(bmsState);
        soc_waiting_for_stable_ = false;

        float old_soc = bmsState.soc;
        current_remaining_capacity = q_max * anchor_soc / 100.0f;
        last_stable_soc_ = anchor_soc;
        bmsState.soc = anchor_soc;
        bmsState.capacity_remaining = current_remaining_capacity;
        empty_discharge_calibrated_ = true;
        last_empty_discharge_time_ = current_time;

        cc_accumulated_raw_mAh_ = 0.0f;
        soh_learning_ctx_.ah_start = 0;

        soc_error_est_pct_ = provisional_empty_ ? 5.0f : 2.0f;

        saveToStorage();

        DBG.printf("BMS: EMPTY calibration: %.1f%% -> %.1f%%\n", old_soc, anchor_soc);
        EventBus::getInstance().publish(EVT_BMS_SOC_CHANGED, &bmsState.soc);
    }
}

void BMS::updateQuiescentState(const BMS_State& bmsState) {
    unsigned long current_time = millis();

    if (std::abs(bmsState.current) <= QUIESCENT_CURRENT_THRESHOLD && !bmsState.balancing_active) {

        if (!is_quiescent_) {

            if (quiescent_start_time_ == 0) {
                quiescent_start_time_ = current_time;
            } else if (current_time - quiescent_start_time_ >= QUIESCENT_TIME_THRESHOLD) {

                is_quiescent_ = true;
                DBG.println("BMS: Entered quiescent state");
            }
        }
    } else {
        rest_sampled_ = false;
        if (is_quiescent_) {
            is_quiescent_ = false;
            quiescent_start_time_ = 0;
            DBG.printf("BMS: Entered active state (current=%dmA)\n", bmsState.current);
        } else {
            quiescent_start_time_ = 0;
        }
    }
}

void BMS::checkCriticalFaults(BMS_State& bmsState) {
    BMS_Fault_t current_fault = BMS_FAULT_NONE;

    const auto max_v = bmsState.cell_voltage_max;
    const auto min_v = bmsState.cell_voltage_min;
    const bool voltage_valid = sample_valid_ && bmsState.is_connected;

    if (!ov_fault_latched_ && voltage_valid && max_v > config_.cell_ov_threshold) {
        ov_fault_latched_ = true;
    } else if (ov_fault_latched_ && voltage_valid && max_v < config_.cell_ov_recover) {
        ov_fault_latched_ = false;
    }
    if (!uv_fault_latched_ && voltage_valid && min_v < config_.cell_uv_threshold) {
        uv_fault_latched_ = true;
    } else if (uv_fault_latched_ && voltage_valid && min_v > config_.cell_uv_recover) {
        uv_fault_latched_ = false;
    }

    if (bmsState.current < -(int32_t)config_.short_circuit_threshold) short_locked_ = true;
    if (voltage_valid) invalid_sample_streak_ = 0;
    else if (invalid_sample_streak_ < 255) ++invalid_sample_streak_;
    if (short_locked_) {
        current_fault = BMS_FAULT_SHORT_CIRCUIT;
    } else if (!voltage_valid) {
        // 单次读毛刺（CRC/超时）不足以证明芯片故障：连续 3 次无效才判 CHIP_ERROR，
        // 去抖未满继承上一轮故障，避免电池供电时一次 I2C 错误造成输出闪断
        current_fault = invalid_sample_streak_ >= 3 ? BMS_FAULT_CHIP_ERROR : bmsState.fault_type;
    } else if (bmsState.current > (int32_t)config_.max_charge_current ||
               bmsState.current < -(int32_t)config_.max_discharge_current) {
        current_fault = BMS_FAULT_OVER_CURRENT;
    } else if (bmsState.temperature > config_.temp_overheat_threshold) {
        current_fault = BMS_FAULT_OVER_TEMP;
    } else if (hardware_fault_wait_ != BMS_FAULT_NONE) {
        current_fault = hardware_fault_wait_;
    } else if (ov_fault_latched_) {
        current_fault = BMS_FAULT_OVER_VOLTAGE;
    } else if (uv_fault_latched_) {
        current_fault = BMS_FAULT_UNDER_VOLTAGE;
    }

    if (voltage_valid && !short_locked_ && hardware_fault_bits_) {
        uint8_t clear = hardware_fault_bits_ & (STAT_DEVICE_XREADY | STAT_OVRD_ALERT);
        if (!ov_fault_latched_) clear |= hardware_fault_bits_ & STAT_OV;
        if (!uv_fault_latched_) clear |= hardware_fault_bits_ & STAT_UV;
        if (bmsState.current >= -(int32_t)config_.max_discharge_current &&
            bmsState.current <= (int32_t)config_.max_charge_current)
            clear |= hardware_fault_bits_ & STAT_OCD;
        if (clear && bq76920_.clearFaults(clear)) hardware_fault_bits_ &= ~clear;
    }
    hardware_fault_wait_ = translateChipFault(hardware_fault_bits_);
    protection_active_ = current_fault != BMS_FAULT_NONE;
    const bool changed = bmsState.fault_type != current_fault;
    bmsState.fault_type = current_fault;

    if (current_fault != BMS_FAULT_NONE) {
        bmsState.bms_mode = BMS_MODE_FAULT;
        stats_.last_fault = current_fault;
        stats_.last_fault_time = getTimestamp();

        switch (current_fault) {
            case BMS_FAULT_SHORT_CIRCUIT:
                queueFETAction(FET_ACTION_EMERGENCY_SHUTDOWN);
                break;
            case BMS_FAULT_OVER_TEMP:
            case BMS_FAULT_OVER_CURRENT:
            case BMS_FAULT_CHIP_ERROR:
            case BMS_FAULT_PASSIVE_SHUTDOWN:
                queueFETAction(FET_ACTION_DISABLE_BOTH);
                break;
            case BMS_FAULT_OVER_VOLTAGE:
                queueFETAction(FET_ACTION_DISABLE_CHARGE);
                break;
            case BMS_FAULT_UNDER_VOLTAGE:
                queueFETAction(FET_ACTION_DISABLE_DISCHARGE);
                break;
            default:
                break;
        }
        if (ov_fault_latched_ && uv_fault_latched_) disableBothFETs();
        if (changed) EventBus::getInstance().publishInt(EVT_BMS_FAULT_DETECTED, static_cast<int>(current_fault));
    } else {
        bmsState.bms_mode = BMS_MODE_NORMAL;
    }
}

bool BMS::updateBasicInfo(BMS_State& bmsState) {
    bool read_success = true;
    bmsState.capacity_full = config_.nominal_capacity_mAh;

    i2cPowerOn();

    bool burst_detected = false;
    int16_t old_current = 0;
    uint16_t old_voltage = 0;
    uint16_t old_cell_voltages[5];

    int16_t current = bq76920_.getCurrent_mA();
    if (current != -32768) {
        if (current >= -5 && current <= 5) current = 0;

        if (burst_buffer_idx_ < BURST_BUFFER_SIZE) {
            bool old_quiet = (bmsState.current == 0);
            bool new_quiet = (current == 0);
            int16_t burst_th = limits().burst_min_delta_mA;
            bool old_high = (bmsState.current >= burst_th || bmsState.current <= -burst_th);
            bool new_high = (current >= burst_th || current <= -burst_th);

            if ((old_quiet && new_high) || (old_high && new_quiet)) {
                burst_detected = true;
                old_current = bmsState.current;
                old_voltage = bmsState.voltage;
                for (uint8_t i = 0; i < 5; i++) old_cell_voltages[i] = bmsState.cell_voltages[i];
            }
        }

        bmsState.current = current;
        latest_current_mA_ = current;
    } else {
        read_success = false;
    }

    uint16_t cell_voltages[5] = {};
    if (bq76920_.getCellVoltages_mV(cell_voltages, config_.cell_count)) {
        for (uint8_t i = 0; i < config_.cell_count && i < 5; i++) {
            bmsState.cell_voltages[i] = cell_voltages[i];
            if (!cell_voltages[i] || cell_voltages[i] < limits().valid_cell_min_mV ||
                cell_voltages[i] > limits().valid_cell_max_mV) read_success = false;
        }

        uint32_t sum = 0;
        bmsState.cell_voltage_min = bmsState.cell_voltage_max = cell_voltages[0];

        for (uint8_t i = 0; i < config_.cell_count; i++) {
            if (cell_voltages[i] < bmsState.cell_voltage_min) bmsState.cell_voltage_min = cell_voltages[i];
            if (cell_voltages[i] > bmsState.cell_voltage_max) bmsState.cell_voltage_max = cell_voltages[i];
            sum += cell_voltages[i];
        }
        bmsState.cell_voltage_avg = sum / config_.cell_count;
        bmsState.voltage = sum;
    } else {
        read_success = false;
        uint16_t total_voltage = bq76920_.getTotalVoltage_mV();
        if (total_voltage > 9000) bmsState.voltage = total_voltage;
    }

    if (burst_detected && read_success) {
        BurstSample& bs = burst_buffer_[burst_buffer_idx_];
        bs.timestamp_before = getTimestamp();
        bs.timestamp_after = bs.timestamp_before;
        bs.current_before = old_current;
        bs.current_after = current;
        bs.voltage_before = old_voltage;
        bs.voltage_after = bmsState.voltage;
        for (uint8_t i = 0; i < 5; i++) {
            bs.cell_before[i] = old_cell_voltages[i];
            bs.cell_after[i] = bmsState.cell_voltages[i];
        }
        burst_buffer_idx_++;
    }

    float temp = bq76920_.getTempCelsius();
    if (temp > -98.0f && temp < 150.0f) {
        bmsState.temperature = temp;
    } else {
        read_success = false;
    }

    return read_success;
}

bool BMS::processCoulombCounterData() {
    i2cPowerOn();
    if (!initialized_ || !bq76920_.isConnected()) return false;
    if (!cc_ready_pending_) return false;

    int16_t raw_cc_value = 0;
    if (!bq76920_.readCoulombCounterRaw(raw_cc_value)) {
        DBG.println("BMS: CC read failed");
        cc_ready_pending_ = false;
        return false;
    }

    bq76920_.clearCoulombCounterFlag();
    cc_ready_pending_ = false;

    unsigned long now_ms = millis();

    if (cc_zero_window_) {
        cc_zero_sum_lsb_ += (float)raw_cc_value;
        cc_zero_cnt_++;
        if (cc_zero_cnt_ >= CC_ZERO_BLOCK_SAMPLES) {
            float block_mean = cc_zero_sum_lsb_ / cc_zero_cnt_;
            if (fabsf(block_mean) < 4.0f) {
                cc_offset_lsb_ = 0.9f * cc_offset_lsb_ + 0.1f * block_mean;
            }
            cc_zero_sum_lsb_ = 0.0f;
            cc_zero_cnt_ = 0;
        }
    } else if (cc_zero_cnt_ > 0) {

        cc_zero_sum_lsb_ = 0.0f;
        cc_zero_cnt_ = 0;
    }

    constexpr float CC_LSB_TO_MAH = CURRENT_SCALE_FACTOR / 14400.0f;
    float delta_mah = ((float)raw_cc_value - cc_offset_lsb_) * CC_LSB_TO_MAH;

    if (last_cc_read_ms_ > 0) {
        unsigned long gap_ms = now_ms - last_cc_read_ms_;
        if (gap_ms > 5000) {
            invalidateLearning();
            soc_error_est_pct_ = fminf(50.0f, soc_error_est_pct_ +
                fmaxf(config_.max_charge_current, config_.max_discharge_current) * gap_ms /
                (36000.0f * getAvailableCapacity()));
        } else if (gap_ms >= 500) {
            uint32_t lost_windows = (gap_ms / 250) - 1;
            float gap_mah = latest_current_mA_ * (lost_windows * 250.0f) / 3600000.0f;
            delta_mah += gap_mah;
            if (fabsf(gap_mah) > 0.05f) {
                DBG.printf("BMS: CC %lu lost windows compensated %.3f mAh\n",
                    lost_windows, gap_mah);
            }
        }
    }
    last_cc_read_ms_ = now_ms;

    if (current_remaining_capacity >= 0) current_remaining_capacity = fmax(0.0, current_remaining_capacity + delta_mah);
    if (delta_mah > 0) {
        accumulated_charge_mAh += delta_mah;
    } else {
        accumulated_discharge_mAh -= delta_mah;
    }

    cc_accumulated_raw_mAh_ += delta_mah;

    float q_max = getAvailableCapacity();
    if (q_max <= 0) q_max = (float)config_.nominal_capacity_mAh;
    if (current_remaining_capacity > q_max) current_remaining_capacity = q_max;

    {
        float residual_mA = (cc_offset_lsb_ == 0.0f) ? 1.7f : 0.35f;
        float err_mah = residual_mA * 0.25f / 3600.0f + fabsf(delta_mah) * 0.005f;
        soc_error_est_pct_ += (err_mah / q_max) * 100.0f;
        if (soc_error_est_pct_ > 50.0f) soc_error_est_pct_ = 50.0f;
    }

    accumulatePartialCycle(delta_mah);

    return true;
}

void BMS::accumulatePartialCycle(float delta_mah) {

    if (delta_mah <= 0) return;

    float q_nominal = (float)config_.nominal_capacity_mAh;
    partial_cycles_ += delta_mah / q_nominal;

    while (partial_cycles_ >= 1.0f) {
        stats_.total_cycles++;
        partial_cycles_ -= 1.0f;
        DBG.printf("BMS: Cycle count incremented to %u (partial=%.3f)\n",
            stats_.total_cycles, partial_cycles_);
        saveToStorage();
    }
}

BMS_Fault_t BMS::translateChipFault(uint8_t fault_register) {
    uint8_t faults = fault_register & (~STAT_CC_READY);
    if (faults == 0) return BMS_FAULT_NONE;
    if (faults & STAT_SCD) return BMS_FAULT_SHORT_CIRCUIT;
    if (faults & STAT_OCD) return BMS_FAULT_OVER_CURRENT;
    if (faults & STAT_OV) return BMS_FAULT_OVER_VOLTAGE;
    if (faults & STAT_UV) return BMS_FAULT_UNDER_VOLTAGE;
    if (faults & STAT_DEVICE_XREADY) return BMS_FAULT_CHIP_ERROR;
    if (faults & STAT_OVRD_ALERT) return BMS_FAULT_PASSIVE_SHUTDOWN;
    return BMS_FAULT_NONE;
}

bool BMS::saveToStorage() {
    if (!initialized_) return false;
    const PowerNvs::Batch batch(preferences_);   // 十余个键合并一次 commit
    preferences_.putFloat(PREFS_KEY_SOH, stats_.soh);
    preferences_.putUInt(PREFS_KEY_CYCLES, stats_.total_cycles);
    preferences_.putUInt(PREFS_KEY_LAST_FAULT, static_cast<uint32_t>(stats_.last_fault));
    preferences_.putUInt(PREFS_KEY_LAST_FAULT_TIME, stats_.last_fault_time);
    preferences_.putULong64(PREFS_KEY_BAL_EVENTS, stats_.balancing_events);

    preferences_.putFloat(PREFS_KEY_REMAINING_CAP, soc_waiting_for_stable_ ? -1.0f : current_remaining_capacity);

    preferences_.putFloat(PREFS_KEY_ACC_CHARGE, accumulated_charge_mAh);
    preferences_.putFloat(PREFS_KEY_ACC_DISCHARGE, accumulated_discharge_mAh);
    preferences_.putFloat(PREFS_KEY_CC_RAW_MAH, cc_accumulated_raw_mAh_);
    preferences_.putFloat(PREFS_KEY_PARTIAL_CYCLES, partial_cycles_);

    preferences_.putFloat(PREFS_KEY_CC_OFFSET, cc_offset_lsb_);
    preferences_.putFloat(PREFS_KEY_SOC_ERR_EST, soc_error_est_pct_);

    DBG.printf("BMS: Saved (SOH=%.1f%%, cap=%.1f mAh, acc_ch=%.1f, acc_dch=%.1f)\n",
        stats_.soh, current_remaining_capacity, accumulated_charge_mAh, accumulated_discharge_mAh);

    saveSelfConsumption();

    return true;
}

bool BMS::resetBatteryData() {

    stats_.soh = 100.0f;
    stats_.total_cycles = 0;
    stats_.balancing_events = 0;
    stats_.last_fault = BMS_FAULT_NONE;
    stats_.last_fault_time = 0;

    current_remaining_capacity = -1.0f;
    accumulated_charge_mAh = 0;
    accumulated_discharge_mAh = 0;
    cc_accumulated_raw_mAh_ = 0;

    soc_initialized_ = false;
    last_stable_soc_ = 0;

    invalidateLearning();
    last_cc_read_ms_ = 0;

    partial_cycles_ = 0;

    full_charge_calibrated_ = false;
    empty_discharge_calibrated_ = false;
    provisional_empty_ = false;

    temporary_soh_active_ = false;

    soc_error_est_pct_ = 10.0f;
    cc_zero_sum_lsb_ = 0.0f;
    cc_zero_cnt_ = 0;

    bool result = saveToStorage();

    DBG.println("[BMS] 电池数据已重置");
    return result;
}

bool BMS::loadFromStorage() {
    stats_.soh = preferences_.getFloat(PREFS_KEY_SOH, 100.0f);
    stats_.total_cycles = preferences_.getUInt(PREFS_KEY_CYCLES, 0);
    stats_.last_fault = static_cast<BMS_Fault_t>(preferences_.getUInt(PREFS_KEY_LAST_FAULT, 0));
    stats_.last_fault_time = preferences_.getUInt(PREFS_KEY_LAST_FAULT_TIME, 0);
    stats_.balancing_events = preferences_.getULong64(PREFS_KEY_BAL_EVENTS, 0);

    current_remaining_capacity = preferences_.getFloat(PREFS_KEY_REMAINING_CAP, -1.0f);

    accumulated_charge_mAh = preferences_.getFloat(PREFS_KEY_ACC_CHARGE, 0.0f);
    accumulated_discharge_mAh = preferences_.getFloat(PREFS_KEY_ACC_DISCHARGE, 0.0f);
    cc_accumulated_raw_mAh_ = preferences_.getFloat(PREFS_KEY_CC_RAW_MAH, 0.0f);
    invalidateLearning();
    partial_cycles_ = preferences_.getFloat(PREFS_KEY_PARTIAL_CYCLES, 0.0f);
    if (!(partial_cycles_ >= 0 && partial_cycles_ < 1)) partial_cycles_ = 0;

    cc_offset_lsb_ = preferences_.getFloat(PREFS_KEY_CC_OFFSET, 0.0f);
    if (fabsf(cc_offset_lsb_) > 10.0f) cc_offset_lsb_ = 0.0f;
    soc_error_est_pct_ = preferences_.getFloat(PREFS_KEY_SOC_ERR_EST, 5.0f) + 0.5f;
    soc_error_est_pct_ = std::clamp(soc_error_est_pct_, 0.0f, 50.0f);

    if (!(stats_.soh > 0 && stats_.soh <= 100)) stats_.soh = 100.0f;
    if (!isfinite(cc_offset_lsb_)) cc_offset_lsb_ = 0;
    if (!isfinite(cc_accumulated_raw_mAh_)) cc_accumulated_raw_mAh_ = 0;
    if (!isfinite(soc_error_est_pct_)) soc_error_est_pct_ = 50;

    loadSelfConsumption();

    loadIRData();

    return true;
}

bool BMS::validateConfig(const BMS_Config_t& config) {
    if (config.cell_count < 3 || config.cell_count > 5) return false;
    if (config.nominal_capacity_mAh == 0) return false;
    if (config.cell_ov_threshold <= config.cell_uv_threshold) return false;
    if (config.chemistry > CHEM_LFP) return false;
    return true;
}

BQ76920_InitConfig BMS::generateChipConfig(const BMS_Config_t& config) {
    return {
        .cell_count = config.cell_count,
        .cell_ov_threshold = config.cell_ov_threshold,
        .cell_uv_threshold = config.cell_uv_threshold,
        .ov_delay = OV_DELAY_1_S,
        .uv_delay = UV_DELAY_1_S,
        .max_discharge_current = config.max_discharge_current,
        .ocd_delay = OCD_DELAY_80_MS,
        .short_circuit_threshold = config.short_circuit_threshold,
        .scd_delay = SCD_DELAY_100_US,
        .coulomb_counter_enabled = true
    };
}

static const ChemistryLimits CHEM_LIMITS_NCM = {
    .valid_cell_min_mV = 2500, .valid_cell_max_mV = 4500,
    .ov_range_min_mV = 4000, .ov_range_max_mV = 4500,
    .ov_rec_min_mV   = 4000, .ov_rec_max_mV   = 4300,
    .uv_range_min_mV = 2500, .uv_range_max_mV = 3500,
    .uv_rec_min_mV   = 2800, .uv_rec_max_mV   = 3300,
    .recommended_ov_mV = 4210, .recommended_ov_rec_mV = 4180,
    .recommended_uv_mV = 3000, .recommended_uv_rec_mV = 3050,
    .recommended_charge_cell_mV = 4150,
    .nominal_cell_mV = 3700,
    .burst_min_delta_mA = 1000,
    .name = "NCM",
};
static const ChemistryLimits CHEM_LIMITS_LFP = {
    .valid_cell_min_mV = 2000, .valid_cell_max_mV = 4000,
    .ov_range_min_mV = 3500, .ov_range_max_mV = 3800,
    .ov_rec_min_mV   = 3400, .ov_rec_max_mV   = 3600,
    .uv_range_min_mV = 2000, .uv_range_max_mV = 2900,
    .uv_rec_min_mV   = 2300, .uv_rec_max_mV   = 3000,
    .recommended_ov_mV = 3650, .recommended_ov_rec_mV = 3550,
    .recommended_uv_mV = 2500, .recommended_uv_rec_mV = 2800,
    .recommended_charge_cell_mV = 3600,
    .nominal_cell_mV = 3200,
    .burst_min_delta_mA = 2000,
    .name = "LiFePO4",
};

const ChemistryLimits& getChemistryLimits(BatteryChemistry_t chem) {
    return (chem == CHEM_LFP) ? CHEM_LIMITS_LFP : CHEM_LIMITS_NCM;
}
