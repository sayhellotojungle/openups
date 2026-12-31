#include "power_management.h"
#include <Arduino.h>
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
    , ac_connect_time_(0)  // 初始化为 0，表示 AC 未连接
    , startup_time_(10000)  // 初始化为 10000，表示需要启动延迟
    , charge_mgmt_state_(CHARGE_STATE_IDLE)
    , last_stop_time_(0)
    , suspend_start_time_(0)
    , suspend_fault_time_(0)
    , adaptive_charge_current_(0)
    , i2c_error_count_(0)
    , stop_pending_(false)
    , stop_reason_(CHARGE_STOP_EXTERNAL)
    , stop_was_charging_(false)
    , stop_set_i2c_fault_(false)
    , temp_stop_latched_(false)
    , stop_first_attempt_time_(0)
    , stop_next_attempt_time_(0)
    , stop_attempt_count_(0)
    , config_update_pending_(false) {

    // 保存配置（直接赋值即可，memset 再赋值是多余操作）
    config_ = config;
}

Power_Config_t PowerManagement::getDefaultConfig() {
    Power_Config_t config = {};
    
    // BQ24780S 硬件配置 - 默认增益设置
    config.iadp_gain_setting = BQ24780SConst::IadpGain::Gain20x;      // 20 倍增益
    config.idchg_gain_setting = BQ24780SConst::IdchgGain::Gain16x;    // 16 倍增益


    // 充电配置
    config.max_charge_current = 500; // 500mA
    config.charge_voltage_limit = 12600; // 12.6V (3 串三元锂)
    config.charge_soc_start = 40.0f; // 40% 开始充电
    config.charge_soc_stop = 80.0f; // 80% 停止充电

    // 放电配置
    config.max_discharge_current = 10000; // 10A
    config.discharge_soc_stop = 5.0f; // 5% 停止放电

    // 混合供电配置
    config.enable_hybrid_boost = true;

    // 保护配置
    config.over_current_threshold = 8064;
    config.over_temp_threshold = 75.0f;

    config.charge_timeout_ms = 8 * 3600 * 1000; // 充电超时 8 小时
    config.ac_stable_delay_ms = 60000; // AC 电源稳定延迟 60 秒（防止电源质量差时立即充电导致掉电）

    // 温度相关充电配置
    config.charge_temp_high_limit = 55.0f; // 高温充电限制 55°C
    config.charge_temp_low_limit = 5.0f; // 低温充电限制 5°C
    
    // 时间窗口充电配置 - 默认示例：工作日 10:00-18:00
    config.charging_window_count = 2;

    // 窗口 1: 周一至周五 10:00-18:00 (bit1-bit5 = 0b00111110)
    config.charging_windows[0].day_mask = 0b00111110;  
    config.charging_windows[0].start_hour = 10;
    config.charging_windows[0].end_hour = 18;

    // 窗口 2: 周六 12:00-16:00 (bit6 = 0b01000000)
    config.charging_windows[1].day_mask = 0b01000000;
    config.charging_windows[1].start_hour = 12;
    config.charging_windows[1].end_hour = 16;

    // 其余窗口清零
    for (int i = 2; i < 5; i++) {
        config.charging_windows[i].day_mask = 0;
        config.charging_windows[i].start_hour = 0;
        config.charging_windows[i].end_hour = 0;
    }

    // BQ24800 专用
    config.vsys_min_mV = 8960; // 8960mV

  return config;
}

bool PowerManagement::begin() {
    DBG.println(F("PowerManagement: Initializing..."));
    
    // 初始化 BQ24780S - 失败时不阻止系统运行
    if (!bq24780s_.begin()) {
        DBG.println(F("PowerManagement: WARNING - Failed to initialize BQ24780S"));
        available_ = false;
    } else {
        DBG.println(F("PowerManagement: BQ24780S initialized successfully"));
        available_ = true;
        
        // 应用电源配置中的 BQ24780S 硬件配置
        BQ24780S::HardwareConfig hw_config;
        hw_config.iadp_gain = config_.iadp_gain_setting;
        hw_config.idchg_gain = config_.idchg_gain_setting;
        hw_config.enable_idchg_monitor = true;   // 强制开启 IDCHG 输出
        hw_config.enable_pmon_monitor = true;    // 强制开启 PMON 输出
        hw_config.enable_discharge_regulation = true;  // 开启放电调节
        hw_config.enable_hybrid_boost = config_.enable_hybrid_boost;
        
        // 电流限制配置（从 config_ 映射）
        hw_config.input_current_limit = config_.over_current_threshold;     // 输入电流限制 (mA)
        hw_config.discharge_current_max = config_.max_discharge_current; // 最大放电电流 (mA)
        
        if (bq24780s_.applyHardwareConfig(hw_config)) {
            DBG.println(F("PowerManagement: BQ24780S hardware configuration applied"));
        } else {
            DBG.println(F("PowerManagement: WARNING - Failed to apply BQ24780S config"));
        }

        // BQ24800: 设置最小系统电压
        if (bq24780s_.getChipVariant() == BQ24780SConst::ChipVariant::BQ24800) {
            if (bq24780s_.setVsysMin(config_.vsys_min_mV)) {
                DBG.printf_P(PSTR("PowerManagement: VsysMin set to %u mV\n"), config_.vsys_min_mV);
            } else {
                DBG.println(F("PowerManagement: WARNING - Failed to set VsysMin"));
            }
        }

        EventBus::getInstance().subscribe(EVT_HW_ACOK_CHANGED, &PowerManagement::onAcokChangedStatic);
        EventBus::getInstance().subscribe(EVT_HW_PROCHOT_ALERT, &PowerManagement::onProchotAlertStatic);
        EventBus::getInstance().subscribe(EVT_HW_TBSTAT_CHANGED, &PowerManagement::onTbstatChangedStatic);
    }
    
    initialized_ = true;
    
    // 记录启动时间，用于启动延迟
    startup_time_ = millis();
    
    DBG.println(F("PowerManagement: Initialization complete"));
    return true;  // 总是返回 true，即使芯片不可用
}

void PowerManagement::handleAcokStateChanged(bool acok_state) {
    // 更新内部状态标志（事件驱动的核心）
    bool was_present = ac_present_;
    ac_present_ = acok_state;

    if (acok_state)
    {
       hal_->setLED(POWER_LED_PIN, LED_MODE_ON);
       // 仅在 AC 从断开变为连接时记录时间（上升沿），避免重复重置
       if (!was_present) {
           ac_connect_time_ = millis();
       }
    }
    else{
       hal_->setLED(POWER_LED_PIN, LED_MODE_OFF);
       // AC 断开，重置连接时间
       ac_connect_time_ = 0;
    }

}

void PowerManagement::handleProchotAlert(bool prochot_state) {
    // PROCHOT# 低电平有效（false = 有故障，true = 正常）
    // 当 prochot_state = false 时，表示有故障，需要查询芯片状态
    if (!prochot_state) {
        // PROCHOT# 被拉低，标记需要查询芯片状态
        prochot_pending_clear_ = true;
    }
    prochot_latched_ = prochot_state;
}

void PowerManagement::handleTbstatChanged(bool tbstat_state) {
    // 更新内部锁存标志（事件驱动的核心）
    tbstat_latched_ = tbstat_state;
}

void PowerManagement::update(System_Global_State& globalState) {
    if (!initialized_) {
        return;
    }

    gs_ref_ = &globalState;

    // 处理待更新的配置（优先执行，确保后续操作使用新配置）
    if (config_update_pending_) {
        applyPendingConfig(globalState);
    }
    
    if (!available_) {
        // 标记基本状态
        globalState.power.ac_present = ac_present_;
        globalState.power.charger_enabled = false;
        globalState.power.bq24780s_connected = false;
        return;
    } else if (!globalState.power.bq24780s_connected) {

        globalState.power.bq24780s_connected = bq24780s_.isConnected();

    }
    
    unsigned long current_time = millis();

    if (last_fast_update_ == 0)
    {
        last_fast_update_ = last_medium_update_ = last_slow_update_ =last_periodic_update_ = current_time;
    }
    
    
    // 分层更新任务 - 直接填充全局状态数据
    if (current_time - last_fast_update_ >= 100) {
        updateCriticalParameters(globalState);
        globalState.power.last_update_time = millis();
        last_fast_update_ = current_time;
    }
    
    if (current_time - last_medium_update_ >= 1000) {
        updateOperationalData(globalState);
        last_medium_update_ = current_time;
    }
    
    if (current_time - last_slow_update_ >= 5000) {
        updateStatisticalData(globalState);
        last_slow_update_ = current_time;
    }
    
    if (current_time - last_periodic_update_ >= 60000) {
        updateHistoricalData(globalState);
        last_periodic_update_ = current_time;
    }
}

void PowerManagement::updateCriticalParameters(System_Global_State& globalState) {
    
    globalState.power.charger_enabled = (charge_start_time_ > 0);
    globalState.power.ac_present = ac_present_;
    globalState.power.prochot_status = prochot_latched_;
    globalState.power.tbstat_status = tbstat_latched_;
    
}

void PowerManagement::updateOperationalData(System_Global_State& globalState) {

    // 智能充电规则评估
    evaluateChargingRulesAndApply(globalState);
    // 检查 BQ24780S 芯片连接状态
    globalState.power.bq24780s_connected = bq24780s_.isConnected();
    
    // 【重构】直接读取三个关键模拟引脚电压并计算
   if (hal_ != nullptr) {
        // 1. 读取原始电压值 (mV)
       uint16_t iadp_voltage = hal_->readVoltage(BQ24780S_IADP_PIN);
       uint16_t idchg_voltage = hal_->readVoltage(BQ24780S_IDCHG_PIN);
       uint16_t pmon_voltage = hal_->readVoltage(BQ24780S_PMON_PIN);
        
        // 调用 bq24780s_ 内部函数进行计算（使用内部缓存的增益配置）
        globalState.power.input_current = bq24780s_.calculateIadpCurrent(iadp_voltage);
        globalState.power.battery_current = bq24780s_.calculateIdchgCurrent(idchg_voltage);
        globalState.power.output_power = bq24780s_.calculatePmonPower(pmon_voltage);
        
    }
    
    // 更新故障状态（PROCHOT 等）
    updateFault(globalState);
}


void PowerManagement::updateStatisticalData(System_Global_State& globalState) {
    // 更新一般统计数据（5s 级）
    if (hal_ != nullptr) {
        globalState.power.input_voltage = hal_->readVoltage(INPUT_VOLTAGE_PIN, 10.1f);
        
        globalState.power.battery_voltage = hal_->readVoltage(BATTERY_VOLTAGE_PIN, 10.1f);

        hal_->readAllTemperatures(globalState.system.board_temperature,
                                   globalState.system.environment_temperature);
    }
    
    // 过温保护检查（在温度数据读取后执行）
    checkOverTemperatureProtection(globalState);
    
    //充电维持逻辑（动态喂狗 + 终止条件检测）
    // 始终喂狗保持BQ24780S活跃，SOC停止逻辑由maintainCharging内部和evaluateChargingRulesAndApply处理
    if (globalState.power.charger_enabled) {
        maintainCharging(globalState);
    }

    //同步所有的寄存器值
    bq24780s_.readAllRegisters(globalState.power.bq24780s_registers);
    globalState.power.chip_variant = static_cast<uint8_t>(bq24780s_.getChipVariant());
    
}

void PowerManagement::updateHistoricalData(System_Global_State& globalState) {
    // 更新长周期历史数据（1min 级）
    
}

bool PowerManagement::setChargingCurrent(uint16_t current_mA) {
    if (!initialized_ || !available_) {
        DBG.println("PowerManagement: Not initialized or available");
        return false;
    }

    // 检查 AC 电源是否存在
    if (!ac_present_) {
        DBG.println("PowerManagement: AC not present, charging aborted");
        return false;
    }

    // 限制电流范围：0 表示“不充电”，必须走 stopCharging()，
    // 此前 <=0 被钳成最大电流，语义与“停止充电”相反
    if (current_mA == 0) {
        DBG.println(F("PowerManagement: Charge current 0 rejected (use stopCharging)"));
        return false;
    }
    if (current_mA > config_.max_charge_current) {
        current_mA = config_.max_charge_current;
    }

    uint16_t charge_mv = effectiveChargeVoltage_mV();

    DBG.printf_P(PSTR("PowerManagement: Starting charging with %d mA\n"), current_mA);

    // 1. 启用 BQ24780S 充电功能
    bool result = bq24780s_.setCharging(true);
    if (!result) {
        DBG.println("PowerManagement: Failed to enable charging");
        return false;
    }

    // 2. 设置充电电压为配置最大值（已钳位到化学硬上限）
    result = bq24780s_.setChargeVoltage(charge_mv);
    if (!result) {
        DBG.println("PowerManagement: Failed to set charge voltage");
        bq24780s_.setCharging(false);
        return false;
    }

    // 3. 设置充电电流
    result = bq24780s_.setChargeCurrent(current_mA);
    if (!result) {
        DBG.println("PowerManagement: Failed to set charge current");
        bq24780s_.setCharging(false);
        return false;
    }

    // 4. 更新内部状态跟踪
    charge_start_time_ = millis();
    last_charge_current_mA_ = current_mA;
    adaptive_charge_current_ = current_mA;  // 初始化自适应电流

    // 5. 点亮充电指示灯
    if (hal_ != nullptr) {
        hal_->setLED(CHARGING_LED_PIN, LED_MODE_ON);
    }

    DBG.printf_P(PSTR("PowerManagement: Charging started - Voltage: %d mV, Current: %d mA\n"),
                  charge_mv, current_mA);

    // 发布充电启动事件，将电流和电压打包为 uint32 传递
    uint32_t charge_info = (uint32_t)current_mA | ((uint32_t)charge_mv << 16);
    EventBus::getInstance().publish(EVT_PM_CHARGE_STARTED, &charge_info);

    return true;
}

uint16_t PowerManagement::effectiveChargeVoltage_mV() const {
    uint16_t v = config_.charge_voltage_limit;
    if (charge_voltage_hard_max_mV_ > 0 && v > charge_voltage_hard_max_mV_) {
        DBG.printf_P(PSTR("[PowerMgr] Charge voltage %d mV clamped to hard max %d mV\n"),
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

    if (inhibit_ok && zero_ok) {
        return true;
    }

    if (bq24780s_.isChargingEnabled()) {
        return false;
    }

    uint16_t readback_mA = 0;
    if (!bq24780s_.getChargeCurrent(&readback_mA)) {
        return false;
    }
    return readback_mA == 0;
}

void PowerManagement::finalizeConfirmedStop(unsigned long now) {
    stop_pending_ = false;

    charge_start_time_ = 0;
    last_charge_current_mA_ = 0;
    adaptive_charge_current_ = 0;
    zero_current_detect_count_ = 0;
    i2c_error_count_ = 0;

    if (hal_ != nullptr) {
        hal_->setLED(CHARGING_LED_PIN, LED_MODE_OFF);
    }

    if (stop_set_i2c_fault_) {
        if (gs_ref_ != nullptr && gs_ref_->power.fault_type == POWER_FAULT_I2C_COMMUNICATION) {
            gs_ref_->power.fault_type = POWER_FAULT_NONE;
        }
        stop_set_i2c_fault_ = false;
    }

    DBG.printf_P(PSTR("[ChargeStop] Confirmed reason=%d attempts=%lu\n"),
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

    unsigned long elapsed = now - stop_first_attempt_time_;
    if (stop_attempt_count_ == 1 ||
        (elapsed >= STOP_PENDING_LOG_INTERVAL_MS &&
         (elapsed % STOP_PENDING_LOG_INTERVAL_MS) < STOP_RETRY_INTERVAL_MS)) {
        DBG.printf_P(PSTR("[ChargeStop] Stop not confirmed reason=%d attempts=%lu\n"),
                     static_cast<int>(reason), static_cast<unsigned long>(stop_attempt_count_));
    }

    if (gs_ref_ != nullptr && gs_ref_->power.fault_type == POWER_FAULT_NONE) {
        gs_ref_->power.fault_type = POWER_FAULT_I2C_COMMUNICATION;
        stop_set_i2c_fault_ = true;
    }
}

void PowerManagement::handlePendingStop(unsigned long now) {
    if (stop_attempt_count_ > 0 &&
        static_cast<long>(now - stop_next_attempt_time_) < 0) {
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
    
    // 限制电流范围
    if (current_mA > config_.max_discharge_current) {
        current_mA = config_.max_discharge_current;
    }
    
    bool result = bq24780s_.setDischargeCurrentLimit(current_mA);
    if (result) {
        DBG.printf_P(PSTR("PowerManagement: Discharge current limit set to %d mA\n"), current_mA);
    }
    return result;
}


/**
 * @brief 应用新的电源管理配置（热更新）- 异步模式
 * @param config 新的电源管理配置
 * @param globalState 系统全局状态引用（用于访问充电状态等）
 * @return true 更新成功，false 更新失败
 * @note 此函数在 EVT_CONFIG_POWER_CHANGED 事件触发时被 SystemManagement 调用
 *       采用异步模式：仅保存配置并标记待更新，在下一个 update 循环中执行硬件操作
 */
bool PowerManagement::applyNewConfig(const Power_Config_t& config) {
    DBG.println(F("[PowerMgr] Config update received"));
    
    // 1. 验证新配置
    if (config.max_charge_current == 0 || config.max_discharge_current == 0) {
        DBG.println(F("[PowerMgr] Invalid config: zero current limits"));
        return false;
    }
    
    // 2. 保存待更新的配置并标记需要更新
    pending_config_ = config;
    config_update_pending_ = true;
    
    DBG.println(F("[PowerMgr] Configuration update marked, will apply in next update cycle"));
    return true;
}

/**
 * @brief 应用待更新的配置到硬件（在update循环中调用）
 * @param globalState 系统全局状态引用
 * @note 此函数在 update() 中检测到 config_update_pending_ 时自动调用
 */
void PowerManagement::applyPendingConfig(System_Global_State& globalState) {
    DBG.println(F("[PowerMgr] Applying pending configuration..."));
    
    // 1. 检查 BQ24780S 硬件配置是否发生变化
    // 注意：over_current_threshold / max_discharge_current 也会写入硬件寄存器
    // (input_current_limit / discharge_current_max)，必须纳入变更检测，
    // 否则单独修改这两项时硬件寄存器不会更新，直到重启才生效
    bool hw_config_changed =
        (config_.iadp_gain_setting != pending_config_.iadp_gain_setting) ||
        (config_.idchg_gain_setting != pending_config_.idchg_gain_setting) ||
        (config_.enable_hybrid_boost != pending_config_.enable_hybrid_boost) ||
        (config_.over_current_threshold != pending_config_.over_current_threshold) ||
        (config_.max_discharge_current != pending_config_.max_discharge_current);
    
    if (hw_config_changed && available_) {
        DBG.println(F("[PowerMgr] BQ24780S hardware config changed, applying..."));
        
        BQ24780S::HardwareConfig hw_config;
        hw_config.iadp_gain = pending_config_.iadp_gain_setting;
        hw_config.idchg_gain = pending_config_.idchg_gain_setting;
        hw_config.enable_idchg_monitor = true;
        hw_config.enable_pmon_monitor = true;
        hw_config.enable_discharge_regulation = true;
        hw_config.enable_hybrid_boost = pending_config_.enable_hybrid_boost;
        hw_config.input_current_limit = pending_config_.over_current_threshold;
        hw_config.discharge_current_max = pending_config_.max_discharge_current;
        
        if (bq24780s_.applyHardwareConfig(hw_config)) {
            DBG.println(F("[PowerMgr] BQ24780S hardware config updated successfully"));
        } else {
            DBG.println(F("[PowerMgr] WARNING - Failed to update BQ24780S hardware config, will retry"));
            // 注意：不清除标记，下次循环继续尝试
            return;
        }
    }
    
    // 2. 硬件配置更新成功（或无需更新），更新内部配置
    uint16_t prev_charge_voltage_limit = config_.charge_voltage_limit;
    config_ = pending_config_;
    config_update_pending_ = false;

    // 化学硬上限钳位：防止错误 charge_voltage_limit 落到寄存器
    {
        uint16_t hard = effectiveChargeVoltage_mV();
        if (hard != config_.charge_voltage_limit) {
            config_.charge_voltage_limit = hard;
        }
    }

    // BQ24800: VsysMin 变更时应用
    if (available_ && bq24780s_.getChipVariant() == BQ24780SConst::ChipVariant::BQ24800) {
        if (!bq24780s_.setVsysMin(config_.vsys_min_mV)) {
            DBG.println(F("[PowerMgr] WARNING - Failed to set VsysMin"));
        }
    }

    DBG.println(F("[PowerMgr] Configuration applied successfully"));
    
    // 3. 如果当前处于充电激活状态，并且新的限制比当前低，立即应用
    if (globalState.power.charger_enabled && available_) {
        // 充电电压限制变更时立即重写充电电压寄存器
        if (prev_charge_voltage_limit != config_.charge_voltage_limit) {
            if (bq24780s_.setChargeVoltage(config_.charge_voltage_limit)) {
                DBG.printf_P(PSTR("[PowerMgr] Charge voltage updated to %d mV while charging\n"),
                               config_.charge_voltage_limit);
            } else {
                DBG.println(F("[PowerMgr] WARNING - Failed to update charge voltage"));
            }
        }
        if (!stop_pending_ &&
            !isBatteryTemperatureSafeForCharging(globalState.bms.temperature)) {
            temp_stop_latched_ = true;
            requestStopCharging(CHARGE_STOP_BATTERY_TEMP);
        } else if (!stop_pending_ && last_charge_current_mA_ > config_.max_charge_current) {
            last_charge_current_mA_ = config_.max_charge_current;
            adaptive_charge_current_ = config_.max_charge_current;
            
            DBG.printf_P(PSTR("[PowerMgr] Adjusting charge current from %d to %d mA\n"),
                           last_charge_current_mA_, config_.max_charge_current);
            
            if (!setChargingCurrent(last_charge_current_mA_)) {
                DBG.println(F("[PowerMgr] WARNING - Failed to lower charge current on config update"));
            }
        }
    }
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

/**
 * @brief 智能充电规则评估并自动执行（带状态机）
 * @param globalState 系统全局状态引用
 * @note 状态机逻辑：IDLE → ACTIVE → COOLDOWN → IDLE（防止震荡）
 *       SUSPENDED_LOW_INPUT → IDLE（自动重试）
 */
void PowerManagement::evaluateChargingRulesAndApply(System_Global_State& globalState) {
    // 检查系统启动延迟（startup_time_ > 0 表示延迟中）
    if (startup_time_ > 0) {
        if (millis() - startup_time_ < STARTUP_DELAY_MS) {
            return;
        }
        startup_time_ = 0;
        DBG.println(F("[ChargeRule] System startup delay completed"));
    }

    unsigned long current_time = millis();

    if (stop_pending_) {
        handlePendingStop(current_time);
        return;
    }

    // 仅在 AC 存在时评估充电规则
    if (!ac_present_) {
        if (isChargingSessionActive()) {
            DBG.println(F("[ChargeRule] AC disconnected, stopping charging"));
            requestStopCharging(CHARGE_STOP_AC_LOST);
        }
        return;
    }

    // 检查 AC 电源稳定延迟
    if (config_.ac_stable_delay_ms > 0 && ac_connect_time_ > 0) {
        if (current_time - ac_connect_time_ < config_.ac_stable_delay_ms) {
            return;
        }
    }

    // 检查 BMS 数据有效性
    if (!globalState.bms.is_connected) {
        if (isChargingSessionActive()) {
            DBG.println(F("[ChargeRule] BMS disconnected while charging, stopping"));
            requestStopCharging(CHARGE_STOP_BMS_LOST);
        }
        return;
    }

    // 检查 SOC 有效性
    float current_soc = globalState.bms.soc;
    if (current_soc < 0 || current_soc > 100) {
        return;
    }

    float battery_temp = globalState.bms.temperature;
    bool temp_safe = isBatteryTemperatureSafeForCharging(battery_temp);

    // ==================== 状态机处理（优先于SOC检查，防止COOLDOWN被SOC卡死）====================
    if (charge_mgmt_state_ == CHARGE_STATE_COOLDOWN) {
        unsigned long elapsed = current_time - last_stop_time_;
        if (elapsed < COOLDOWN_TIME_MS) {
            return;
        }
        DBG.println(F("[ChargeRule] Cooldown completed, transitioning to IDLE"));
        charge_mgmt_state_ = CHARGE_STATE_IDLE;
    }

    if (charge_mgmt_state_ == CHARGE_STATE_SUSPENDED_FAULT) {
        // SOC 已达标时，从故障状态恢复到 COOLDOWN，避免永远卡死
        if (current_soc >= config_.charge_soc_stop) {
            charge_mgmt_state_ = CHARGE_STATE_COOLDOWN;
            last_stop_time_ = current_time;
            return;
        }
        // 挂起超过 60 秒后重新评估：此前唯一出口是 SOC>=停止阈值，
        // 若挂起时 SOC 低于停止阈值（如 I2C 看门狗失败挂起），状态将永久卡死
        // 重新评估时会经过温度/时间窗口等门控，安全
        if (suspend_fault_time_ > 0 && current_time - suspend_fault_time_ >= 60000UL) {
            DBG.println(F("[ChargeRule] Fault suspend timeout, re-evaluating charging"));
            charge_mgmt_state_ = CHARGE_STATE_IDLE;
            suspend_fault_time_ = 0;  // 清零：避免陈旧时间戳让下次挂起立即重评估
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

    // ==================== SOC 强制停止区（优先级最高）====================
    if (current_soc >= config_.charge_soc_stop) {
        if (isChargingSessionActive()) {
            DBG.printf_P(PSTR("[CR] SOC STOP: %.1f%% >= %.1f%%\n"),
                           current_soc, config_.charge_soc_stop);
            requestStopCharging(CHARGE_STOP_SOC);
        }
        return;
    }

    if (!temp_safe && isChargingSessionActive()) {
        temp_stop_latched_ = true;
        DBG.printf_P(PSTR("[ChargeRule] Battery temp %.1f C outside charging range, stopping\n"),
                     battery_temp);
        requestStopCharging(CHARGE_STOP_BATTERY_TEMP);
        return;
    }

    // RTC 时间安全校验与应急充电逻辑
    if (config_.charging_window_count > 0) {
        bool rtc_valid = isTimeValid();

        if (!rtc_valid) {
            if (current_soc < RTC_INVALID_SOC_START) {
                if (charge_mgmt_state_ == CHARGE_STATE_IDLE &&
                    temperatureAllowsChargeStart(battery_temp)) {
                    DBG.println(F("[ChargeRule] RTC invalid & SOC low, emergency charging started"));
                    uint16_t emergency_current = config_.max_charge_current / 2;
                    bool success = setChargingCurrent(emergency_current);
                    if (success) {
                        charge_mgmt_state_ = CHARGE_STATE_ACTIVE;
                        adaptive_charge_current_ = emergency_current;
                    } else {
                        DBG.println(F("[ChargeRule] Emergency charge start failed"));
                    }
                }
                return;
            } else if (current_soc >= RTC_INVALID_SOC_STOP) {
                if (isChargingSessionActive()) {
                    DBG.println(F("[ChargeRule] RTC invalid & SOC reached limit, emergency charging stopped"));
                    requestStopCharging(CHARGE_STOP_RTC_LIMIT);
                }
                return;
            } else {
                return;
            }
        }

        // RTC 有效时的正常时间窗口判断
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

    // ==================== 强制启动区 ====================
    if (current_soc <= config_.charge_soc_start && charge_mgmt_state_ == CHARGE_STATE_IDLE) {

        if (!temperatureAllowsChargeStart(battery_temp)) {
            return;
        }

        DBG.printf_P(PSTR("[ChargeRule] All conditions met (SOC=%.1f%%, Temp=%.1f°C), starting charging\n"),
                       current_soc, battery_temp);

        uint16_t charge_current = adaptive_charge_current_;
        if (charge_current == 0) {
            charge_current = config_.max_charge_current;
        }

        bool success = setChargingCurrent(charge_current);

        if (success) {
            DBG.printf_P(PSTR("[ChargeRule] Charging started with %d mA\n"), charge_current);
            charge_mgmt_state_ = CHARGE_STATE_ACTIVE;
            adaptive_charge_current_ = charge_current;
        } else {
            DBG.println(F("[ChargeRule] Failed to start charging"));
        }

        return;
    }

    // ==================== 3. 保持区（死区）====================
    // config_.charge_soc_start < current_soc < config_.charge_soc_stop
    // 不执行任何操作，维持当前状态，防止边界震荡
}

/**
 * @brief 检查当前时间是否在配置的时间窗口内
 * @param current_day 当前星期几 (0=周日，1=周一，... 6=周六)
 * @param current_hour 当前小时 (0-23)
 * @return true 在时间窗口内，false 不在
 */
bool PowerManagement::isWithinTimeWindow(uint8_t current_day, uint8_t current_hour) {
    // 如果时间无效（RTC 未同步），默认允许充电
    if (current_day > 6 || current_hour > 23) {
        return true;
    }

    // 未配置时间窗口，允许所有时间充电
    if (config_.charging_window_count == 0) {
        return true;
    }

    // 遍历所有配置的时间窗口
    for (uint8_t i = 0; i < config_.charging_window_count; i++) {
        const ChargingTimeWindow_t& window = config_.charging_windows[i];
        
        bool today_enabled = (window.day_mask & (1 << current_day)) != 0;

        if (window.start_hour < window.end_hour) {
            // 同日窗口: [start, end)，仅由今天的星期决定
            if (today_enabled && current_hour >= window.start_hour && current_hour < window.end_hour) {
                return true;
            }
        } else if (window.start_hour > window.end_hour) {
            // 跨午夜窗口: 由窗口开始日的星期决定整个窗口
            // [start, 24) 属于今天，[0, end) 属于窗口开始日（昨天）的延伸段
            uint8_t previous_day = (current_day + 6) % 7;
            bool previous_day_enabled = (window.day_mask & (1 << previous_day)) != 0;
            if ((today_enabled && current_hour >= window.start_hour) ||
                (previous_day_enabled && current_hour < window.end_hour)) {
                return true;
            }
        } else {
            // start==end 视为全天窗口（如 22:00-22:00），按当前星期判断
            if (today_enabled) {
                return true;
            }
        }
    }
    
    // 没有任何窗口匹配
    return false;
}

void PowerManagement::onAcokChangedStatic(EventType type, void* param) {
    // 安全检查：确保全局指针有效且 param 有效
    if (powerManagement && param) {
        bool state = *static_cast<bool*>(param);
        // 调用成员函数处理逻辑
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
    // ==================== PROCHOT 故障处理 ====================
    // 只有当 prochot_pending_clear_ 为 true 时才查询芯片状态
    // 这表示 PROCHOT# 引脚被拉低（有故障），避免浪费带宽
    if (prochot_pending_clear_) {
        // 使用 BQ24780S 类暴露的 readProchotStatus 函数读取状态
        uint16_t status_reg = 0;
        bool read_success = bq24780s_.readProchotStatus(&status_reg);
        globalState.power.bq24780s_status = status_reg & 0xFF;  // 保存低 8 位
        
        // 检查芯片通信是否成功
        if (!read_success) {
            // 通信失败仅标记异常，不触发系统关机
            globalState.power.fault_type = POWER_FAULT_I2C_COMMUNICATION;
            return;
        }
        
        // 通信恢复，清除 I2C 故障
        if (globalState.power.fault_type == POWER_FAULT_I2C_COMMUNICATION) {
            globalState.power.fault_type = POWER_FAULT_NONE;
            available_ = true;
        }
        
        // 读取 PROCHOT_STATUS 寄存器获取详细故障源
        // 注意：芯片的 PROCHOT_STATUS 寄存器在读取后会自动清零
        uint8_t prochot_bits = status_reg & 0xFF;
        
        // 解析具体故障类型（根据 BQ24780S 数据手册）
        // Bit 0: ACOK 事件触发
        // Bit 1: BATPRES 事件触发
        // Bit 2: VSYS 欠压事件触发
        // Bit 3: IDCHG 过流事件触发
        // Bit 4: INOM 过流事件触发
        // Bit 5: ICRIT 严重过流事件触发
        // Bit 6: 独立比较器事件触发
        
        String fault_details = F("[PROCHOT] Fault detected: ");
        bool has_real_fault = false;
        
        if (prochot_bits & 0x01) {  // Bit 0: ACOK
            has_real_fault = true;
        }
        if (prochot_bits & 0x02) {  // Bit 1: BATPRES
            has_real_fault = true;
        }
        if (prochot_bits & 0x04) {  // Bit 2: VSYS
            has_real_fault = true;
        }
        if (prochot_bits & 0x08) {  // Bit 3: IDCHG
            has_real_fault = true;
        }
        if (prochot_bits & 0x10) {  // Bit 4: INOM
            has_real_fault = true;
        }
        if (prochot_bits & 0x20) {  // Bit 5: ICRIT
            has_real_fault = true;
        }
        if (prochot_bits & 0x40) {  // Bit 6: Comparator
            has_real_fault = true;
        }
        
        if (has_real_fault) {
            // 存在真实故障，根据具体故障位设置对应的故障类型
            if (prochot_bits & 0x20) {  // Bit 5: ICRIT 严重过流
                globalState.power.fault_type = POWER_FAULT_SHORT_CIRCUIT;
            } else if (prochot_bits & 0x08) {  // Bit 3: IDCHG 过流
                globalState.power.fault_type = POWER_FAULT_OVER_CURRENT;
            } else if (prochot_bits & 0x10) {  // Bit 4: INOM 过流
                globalState.power.fault_type = POWER_FAULT_OVER_CURRENT;
            } else if (prochot_bits & 0x04) {  // Bit 2: VSYS 欠压
                globalState.power.fault_type = POWER_FAULT_INPUT_UNDERVOLTAGE;
            } else {
                // 其他故障（ACOK/BATPRES/Comparator）使用通用芯片错误
                globalState.power.fault_type = POWER_FAULT_CHIP_ERROR;
            }
            DBG.println(F("[PROCHOT] Status register read (auto-cleared by chip). Fault recorded, will auto-clear after 60s."));
            
            // 记录清除时间戳，用于 60 秒后自动清除
            last_prochot_clear_time_ = millis();
        } else {
            // 没有真实故障位，仅为瞬态干扰
            DBG.println(F("[PROCHOT] No real fault bits set, likely transient noise."));
            // 清除 pending 标志，不记录故障
            prochot_pending_clear_ = false;
        }
    }
    
    // ==================== 60 秒自动清除 ====================
    // 检查 60 秒超时，自动清除 globalState 中的故障
    if (prochot_pending_clear_ && (millis() - last_prochot_clear_time_ >= 60000UL)) {
        DBG.println(F("[PROCHOT] 60s timeout reached, clearing fault from globalState."));
        prochot_pending_clear_ = false;
        // 清除全部 PROCHOT 派生故障：此前只清 CHIP_ERROR，
        // OVER_CURRENT/SHORT_CIRCUIT/INPUT_UNDERVOLTAGE 会一直保留，
        // 而 over_current_protection 每拍按 fault_type!=NONE 重算 →
        // 一次 PROCHOT 事件即永久锁死故障态直至重启
        if (globalState.power.fault_type == POWER_FAULT_CHIP_ERROR ||
            globalState.power.fault_type == POWER_FAULT_OVER_CURRENT ||
            globalState.power.fault_type == POWER_FAULT_SHORT_CIRCUIT ||
            globalState.power.fault_type == POWER_FAULT_INPUT_UNDERVOLTAGE) {
            globalState.power.fault_type = POWER_FAULT_NONE;
        }
    }
}

/**
 * @brief 充电维持逻辑 - 自适应降流 + 动态喂狗 + 终止条件检测
 * @param globalState 系统全局状态引用
 * @note 每 5 秒调用一次（在 updateStatisticalData 中）
 *       实现"能充则充，不能充则降流，实在不行再挂起"的策略
 */
void PowerManagement::maintainCharging(System_Global_State& globalState) {
    if (stop_pending_ || charge_mgmt_state_ != CHARGE_STATE_ACTIVE || !ac_present_) {
        zero_current_detect_count_ = 0;
        return;
    }

    unsigned long current_time = millis();

    // SOC 已超过停止阈值时，不执行喂狗，避免干扰停充
    // 但需要保持charger_enabled状态，让evaluateChargingRulesAndApply处理停充
    if (globalState.bms.soc >= config_.charge_soc_stop) {
        // 即使SOC超标，只要charger还在enabled，保持喂狗防止BQ24780S超时
        // 停充逻辑由evaluateChargingRulesAndApply的SOC STOP区处理
        if (last_charge_current_mA_ > 0 && available_) {
            if (!bq24780s_.setChargeCurrent(last_charge_current_mA_)) {
                i2c_error_count_++;
            }
        }
        return;
    }

    // 【终止条件 1】总时长限制检查
    if (charge_start_time_ > 0 && current_time - charge_start_time_ > config_.charge_timeout_ms) {
        DBG.println(F("[ChargeMaint] Timeout reached, stopping charging"));
        requestStopCharging(CHARGE_STOP_TIMEOUT);
        return;
    }

    // 【终止条件 3】电流为零检测（无法充入）
    if (last_charge_current_mA_ > 0) {
        int16_t actual_current_mA = globalState.bms.current;

        if (actual_current_mA < MIN_CHARGE_CURRENT_MA) {
            zero_current_detect_count_++;

            if (zero_current_detect_count_ >= 3) {
                DBG.printf_P(PSTR("[ChargeMaint] Zero current detected %d times (actual=%dmA, set=%dmA), suspending charging\n"),
                               zero_current_detect_count_, actual_current_mA, last_charge_current_mA_);
                requestStopCharging(CHARGE_STOP_ZERO_CURRENT);
                zero_current_detect_count_ = 0;
                return;
            }
        } else {
            zero_current_detect_count_ = 0;
        }
    }

    // 【SOC 降流】按期望曲线下调设定电流（只降不升，阶梯逼近线性）
    // 设定高于期望（且差 > 步进）才下调
    float taper_soc = globalState.bms.soc;
    if (taper_soc >= 0.0f && taper_soc <= 100.0f && last_charge_current_mA_ > 0) {
        const uint16_t target_mA = taperChargeCurrent_mA(taper_soc);
        if (target_mA < last_charge_current_mA_ &&
            (uint16_t)(last_charge_current_mA_ - target_mA) > CURRENT_TAPER_STEP_MA) {
            DBG.printf_P(PSTR("[ChargeMaint] SOC %.1f%%: taper charge current %d -> %d mA\n"),
                           taper_soc, last_charge_current_mA_, target_mA);
            last_charge_current_mA_ = target_mA;
            adaptive_charge_current_ = target_mA;
        }
    }
    
    // 【喂狗安全增强】重新写入最后一次设定的电流值到 BQ24780S
    if (last_charge_current_mA_ > 0 && available_) {
        // 【安全校验】喂狗前必须校验电流不超过最大限制
        if (last_charge_current_mA_ > config_.max_charge_current) {
            DBG.printf_P(PSTR("[ChargeMaint] ERROR: Charge current %d mA exceeds max %d mA, stopping charging\n"),
                            last_charge_current_mA_, config_.max_charge_current);
            requestStopCharging(CHARGE_STOP_CURRENT_EXCEEDED);
            return;
        }
        
        bool success = bq24780s_.setChargeCurrent(last_charge_current_mA_);
        if (success) {
            // 喂狗成功，重置 I2C 错误计数
            i2c_error_count_ = 0;
        } else {
            // 喂狗失败，累加错误计数
            i2c_error_count_++;
            
            // 连续 10 次喂狗失败，触发故障保护
            if (i2c_error_count_ >= MAX_I2C_ERRORS) {
                DBG.println(F("[ChargeMaint] I2C watchdog failed, stopping charging"));
                requestStopCharging(CHARGE_STOP_I2C_WATCHDOG);
                return;
            }
        }
    } else {
        // 电流为 0 或芯片不可用，停止充电
        DBG.println(F("[ChargeMaint] Charge current is 0 or chip unavailable, stopping charging"));
        requestStopCharging(CHARGE_STOP_NO_CURRENT);
    }
}

/**
 * @brief 按 SOC 计算降流期望电流（以用户设置的最大充电电流为基准）
 * @param soc 当前 SOC (%)
 * @return 期望充电电流 (mA)
 * @note 单一规则：SOC<=80% 维持基准；80%→100% 从基准线性下降到下限 100mA。
 *       结果钳到 [下限, 基准]，故基准本身低于下限时自然退化为维持基准（不升流）。
 *       只计算期望值，是否下调（实际>期望）由调用方判定。
 */
uint16_t PowerManagement::taperChargeCurrent_mA(float soc) const {
    const uint16_t base = config_.max_charge_current;

    // 起点 SOC 之前：维持基准满流
    if (soc <= SOC_TAPER_START_PCT) {
        return base;
    }

    float t = (soc - SOC_TAPER_START_PCT) / (SOC_TAPER_END_PCT - SOC_TAPER_START_PCT);
    if (t > 1.0f) t = 1.0f;

    // 线性：基准(80%) → 下限(100%)，再钳到 [下限, 基准]
    float target = (float)base + ((float)CURRENT_TAPER_FLOOR_MA - (float)base) * t;
    if (target < (float)CURRENT_TAPER_FLOOR_MA) target = (float)CURRENT_TAPER_FLOOR_MA;
    if (target > (float)base) target = (float)base;
    return (uint16_t)(target + 0.5f);
}

/**
 * @brief 过温保护检查
 * @param globalState 系统全局状态引用
 * @note 每 5 秒调用一次（在 updateStatisticalData 中，温度数据读取后）
 *       检查板载温度和环境温度，只要有一个超过阈值即触发保护
 *       恢复条件：温度需低于阈值 10°C 以上才解除保护（迟滞防震荡）
 */
void PowerManagement::checkOverTemperatureProtection(System_Global_State& globalState) {
    float board_temp = globalState.system.board_temperature;
    float env_temp = globalState.system.environment_temperature;
    float temp_threshold = config_.over_temp_threshold;
    float temp_hysteresis = 10.0f;  // 10°C 迟滞，防止边界震荡
    
    // 温度有效性检查（排除传感器异常值；NAN = NTC 开路/短路）
    bool board_temp_valid = !isnan(board_temp) && (board_temp >= -50.0f && board_temp <= 150.0f);
    bool env_temp_valid = !isnan(env_temp) && (env_temp >= -50.0f && env_temp <= 150.0f);

    // 失效保护：任一 NTC 无效时视为危险，禁止继续充电
    // （此前无效温度被跳过，传感器故障时过温保护完全失效）
    bool sensor_fault = !board_temp_valid || !env_temp_valid;

    // 只要有一个温度超过阈值即触发保护
    bool over_temp = sensor_fault ||
                     (board_temp_valid && board_temp > temp_threshold) ||
                     (env_temp_valid && env_temp > temp_threshold);

    // 恢复条件：两个温度都需要低于（阈值 - 10°C）才解除保护；传感器故障期间不可恢复
    float recover_threshold = temp_threshold - temp_hysteresis;
    bool temp_recovered = !sensor_fault;
    if (board_temp_valid && board_temp > recover_threshold) {
        temp_recovered = false;
    }
    if (env_temp_valid && env_temp > recover_threshold) {
        temp_recovered = false;
    }

    if (over_temp) {
        // 过温保护触发
        if (globalState.power.fault_type != POWER_FAULT_OVER_TEMPERATURE) {
            // 首次触发时记录日志
            DBG.printf_P(PSTR("[OverTemp] Protection triggered! Board: %.1f°C, Env: %.1f°C, Threshold: %.1f°C sensor_fault=%d\n"),
                           board_temp, env_temp, temp_threshold, sensor_fault ? 1 : 0);
        }
        
        // 设置故障类型和过温保护标志
        globalState.power.fault_type = POWER_FAULT_OVER_TEMPERATURE;
        globalState.over_temp_protection = true;
        
        // 如果正在充电，立即停止充电
        if (charge_mgmt_state_ == CHARGE_STATE_ACTIVE) {
            DBG.println(F("[OverTemp] Stopping charging due to over-temperature"));
            requestStopCharging(CHARGE_STOP_OVER_TEMP);
        }
        //@todo限制功率等
        
    } else if (temp_recovered) {
        // 温度恢复到安全范围（低于阈值 10°C 以上）
        if (globalState.over_temp_protection) {
            DBG.printf_P(PSTR("[OverTemp] Temperature recovered. Board: %.1f°C, Env: %.1f°C, Recover threshold: %.1f°C\n"),
                           board_temp, env_temp, recover_threshold);
            globalState.over_temp_protection = false;
        }
        
        // 如果故障类型是过温且温度已恢复，清除故障
        if (globalState.power.fault_type == POWER_FAULT_OVER_TEMPERATURE) {
            globalState.power.fault_type = POWER_FAULT_NONE;
        }
        
        // 如果因过温挂起且温度已恢复，转为冷却状态（允许后续重试充电）
        if (charge_mgmt_state_ == CHARGE_STATE_SUSPENDED_FAULT && 
            globalState.power.fault_type == POWER_FAULT_NONE) {
            charge_mgmt_state_ = CHARGE_STATE_COOLDOWN;
            last_stop_time_ = millis();
            DBG.println(F("[OverTemp] Entering cooldown before retry after temperature recovered"));
        }
    }
    // 注意：温度在 recover_threshold 和 temp_threshold 之间时保持当前状态不变（迟滞区）
}

/**
 * @brief 检查 RTC 时间是否有效
 * @return true 时间有效（>= 2021 年），false 时间无效
 * @note 用于安全校验，防止 RTC 未同步时错误允许充电
 */
bool PowerManagement::isTimeValid() {
    uint32_t timestamp = getTimestamp();
    
    if (timestamp < 1773666766)
    {
        return false;
    }
    // 时间有效
    return true;
}