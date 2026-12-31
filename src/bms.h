#ifndef BMS_H
#define BMS_H

#include <stdint.h>
#include <stdbool.h>
#include <Preferences.h>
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
#define PREFS_KEY_DATA_CHEM     "bms_chem"    // 学习数据所属化学类型
#define PREFS_KEY_CC_OFFSET     "bms_cc_ofs"  // 库仑计零点偏置 (LSB)
#define PREFS_KEY_SOC_ERR_EST   "bms_soc_err" // SOC 估计误差预算 (%)

// 自消耗计算 NVS keys
#define PREFS_KEY_SELF_CONSUMP  "sc_mA"
#define PREFS_KEY_SC_SEG_COUNT  "sc_seg_cnt"
#define PREFS_KEY_SC_TOTAL_SEG  "sc_total_seg"
#define PREFS_KEY_SC_LAST_UPD   "sc_last_up"
#define PREFS_KEY_SC_LAST_CHK   "sc_last_chk"

#define PREFS_KEY_IR_RESULT     "ir_result"    // float[5] 共20字节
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

// SOH Learning Context for capacity-based SOH estimation
typedef struct {
    bool is_learning;
    float soc_start;            // 学习开始时的 SOC (%)
    double ah_start;
} SOH_Learning_Context_t;

#define BMS_CONFIG_VERSION 2

typedef struct {
    uint16_t config_version;          // = BMS_CONFIG_VERSION，v1 结构无此字段
    uint8_t cell_count;
    uint8_t chemistry;                // BatteryChemistry_t，v1 结构无此字段，默认 CHEM_NCM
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

// FET操作队列（解决I2C电源关闭时外部调用的竞态问题）
enum PendingFETAction {
    FET_ACTION_NONE = 0,
    FET_ACTION_DISABLE_DISCHARGE,
    FET_ACTION_ENABLE_DISCHARGE,
    FET_ACTION_DISABLE_CHARGE,
    FET_ACTION_ENABLE_CHARGE,
    FET_ACTION_DISABLE_BOTH,        // 同时关 CFET+DFET（单槽下 disableCharge+disableDischarge 会互相覆盖）
    FET_ACTION_ENTER_SHIP_MODE,
    FET_ACTION_EMERGENCY_SHUTDOWN,
};

class BMS {
public:
    // 工厂：按化学类型实例化子类（替代直接 new BMS）
    static BMS* create(BatteryChemistry_t chemistry,
                       I2CInterface& i2c_interface, const BMS_Config_t& config);
    virtual ~BMS() {}

    // 当前实例的化学类型（子类实现）
    virtual BatteryChemistry_t chemistry() const = 0;
    // 本化学的常量边界（有效窗口/推荐值等）
    const ChemistryLimits& limits() const { return getChemistryLimits(chemistry()); }

    bool begin();
    void update(System_Global_State& globalState);
    
    // 声明静态指针，用于存储当前实例
    static BMS* instancePtr;
    
private:
    void processAlertStatus(uint8_t fault_reg);

    // ==================== 化学差异 hook（子类实现/覆写） ====================
protected:
    explicit BMS(I2CInterface& i2c_interface, const BMS_Config_t& config);

    // OCV 查表：单体电压(mV) -> SOC%；返回 -1 表示该电压区间不可信
    // （LFP 平台区返回 -1，调用方自动回退库仑计，无需任何化学特判）
    virtual float ocvToSoc(uint16_t cell_mv) const = 0;
    // 满充锚点判定（cutoff_mA = C/20）
    virtual bool isFullChargeAnchor(const BMS_State& s, float cutoff_mA) const = 0;
    // 放空锚点判定
    virtual bool isEmptyAnchor(const BMS_State& s, float cutoff_mA) const = 0;
    // 放空锚点锚定到的 SOC（NCM 恒 0；LFP 大电流 IR 补偿路径锚 5%）
    virtual float emptyAnchorSoc(const BMS_State& s) const { return 0.0f; }
    // SOC 融合策略：锚定/OCV 收敛/库仑计 的合成（差异最大的算法点）
    // 职责：更新 current_remaining_capacity 与 last_stable_soc_
    virtual void fuseSoc(BMS_State& s, float soc_coulomb, float q_max) = 0;
    // SOC 初始化 OCV 不可用回退 50% 后，是否保持等待锚点校准
    virtual bool fallbackWaitsForAnchor() const { return false; }
    // 临时 SOH（压差折算可用容量）：NCM 用 OCV 斜率法，LFP 禁用
    virtual void updateTemporarySOH(BMS_State& bmsState) = 0;
    // 静置 ΔSOC 法 SOH 学习是否启用（LFP 禁用：循环论证）
    virtual bool restSohLearningEnabled() const { return true; }
    virtual void resetAnchorTracking(bool reset_timing) {}
    void invalidateLearning();
    void recordSohPoint(BMS_State& s, float soc);
    // 锚点事件回调（基类在重置 cc_accumulated_raw_mAh_ 之前调用，
    // 子类在此结算化学相关的 SOH 学习）
    virtual void onFullChargeAnchor(BMS_State& s) {}
    virtual void onEmptyDischargeAnchor(BMS_State& s) {}
    // 均衡准入（NCM 恒 true；LFP 仅充电末端上升区）
    virtual bool balancingPermitted(const BMS_State& s) const { return true; }

public:

    // DFET Control
    bool disableDischarge();
    bool enableDischarge();

    // CFET Control
    bool disableCharge();
    bool enableCharge();

    // 同时关断充放电 FET（过温/过流等保护用；单槽队列下不可连调 disableCharge+disableDischarge）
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

    // 自消耗计算结果 getter
    float getSelfConsumption_mA() const { return self_consumption_mA_; }
    uint8_t getSCSegmentCount() const { return sc_segment_count_; }
    uint8_t getSCTotalSegments() const { return sc_total_segments_; }
    uint32_t getSCLastUpdate() const { return sc_last_update_; }
    uint32_t getSCLastCheck() const { return sc_last_check_; }

    // 内阻估算结果 getter
    const float* getInternalResistance() const { return ir_result_mΩ_; }
    uint8_t getIRSampleCount() const { return ir_sample_count_; }


    // 内阻估算结果 setter（由 SystemManager 分析任务调用）
    void updateInternalResistance(const float* ir_data, uint8_t sample_count) {
        for (uint8_t i = 0; i < 5; i++) ir_result_mΩ_[i] = ir_data[i];
        ir_sample_count_ = sample_count;
        saveIRData();
    }

    // 自消耗计算结果 setter（由 SystemManager 分析任务调用）
    void updateSelfConsumption(float mA, uint8_t seg_count, uint8_t total_segments, uint32_t update_time, uint32_t check_time) {
        self_consumption_mA_ = mA;
        sc_segment_count_ = seg_count;
        sc_total_segments_ = total_segments;
        sc_last_update_ = update_time;
        sc_last_check_ = check_time;
        saveSelfConsumption();
    }

    // 仅更新检查时间和总段数（分析未成功时调用）
    void updateSCLastCheck(uint32_t check_time, uint8_t total_segments = 0) {
        sc_last_check_ = check_time;
        if (total_segments > 0) sc_total_segments_ = total_segments;
    }
    bool applyNewConfig(const BMS_Config_t& config);
    void applyPendingConfig();

    BQ76920 bq76920_;
    BMS_Config_t config_;
    BMS_Statistics_t stats_;
    Preferences preferences_;
    
    bool initialized_;
    bool available_;
    bool discharge_enabled_;
    bool charge_enabled_;
    uint8_t i2c_failure_count_;
    bool i2c_power_enabled_;

    // OV/UV 故障迟滞锁存：触发用阈值，恢复用 recover 阈值，
    // 防止 ADC 1-2mV 波动在阈值处反复翻转故障状态
    bool ov_fault_latched_;
    bool uv_fault_latched_;

    // 芯片初始化降级后的定期重试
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

    // SOH Learning context
    SOH_Learning_Context_t soh_learning_ctx_;
    unsigned long soc_stable_start_time_;
    bool soc_waiting_for_stable_;

    BMS_Fault_t hardware_fault_wait_;
    
    // 静置/活跃状态检测
    bool is_quiescent_;                      // 当前是否处于静置状态
    unsigned long quiescent_start_time_;     // 进入静置状态的开始时间

    // 临时SOH压差阈值迟滞状态
    bool temporary_soh_active_;              // 当前是否启用了临时SOH校正
    static const int QUIESCENT_CURRENT_THRESHOLD = 5;  // 静置电流阈值(mA)
    static const unsigned long QUIESCENT_TIME_THRESHOLD = 10000; // 静置时间阈值(ms)
    void updateQuiescentState(const BMS_State& bmsState);

    // 满充/放空校准锚点
    bool full_charge_calibrated_;
    bool empty_discharge_calibrated_;
    bool provisional_empty_ = false;
    unsigned long last_full_charge_time_;
    unsigned long last_empty_discharge_time_;
    
    // SOH学习专用的原始库仑计累积(不受SOH缩放影响)
    double cc_accumulated_raw_mAh_;

    // ==================== 库仑计精度：零点偏置/丢窗补偿/误差预算 ====================
    // 零点偏置是板级属性（检流电阻+AFE失调），不随电池组重置。
    // 1 LSB = 8.44uV/5mΩ ≈ 1.69mA，偏置1LSB即漂移约40mAh/天
    float cc_offset_lsb_ = 0.0f;          // 学习到的零点偏置 (LSB)，积分前逐样本扣除
    bool cc_zero_window_ = false;         // 真零电流窗口：AC在位+充电器关闭+静置
    float cc_zero_sum_lsb_ = 0.0f;        // 零窗口内原始LSB累加
    uint16_t cc_zero_cnt_ = 0;            // 零窗口样本数
    static const uint16_t CC_ZERO_BLOCK_SAMPLES = 1200;  // 块平均样本数（250ms/样 ≈ 5分钟）

    unsigned long last_cc_read_ms_ = 0;   // 上次成功读CC的时刻（丢窗补偿基准）
    bool ccFresh() const { return last_cc_read_ms_ && millis() - last_cc_read_ms_ <= 5000; }
    int16_t latest_current_mA_ = 0;       // 最近一次电流读数（丢窗补偿用）

    // SOC 估计误差预算 (%)：时间×残余偏置上界 + 吞吐×增益不确定度累积，
    // 锚点校准时清小。>5% 时发布校准建议事件（建议充到满充锚点一次）
    float soc_error_est_pct_ = 5.0f;
    unsigned long last_calib_recommend_ms_ = 0;   // 校准建议事件限频（24h）
    float getSocErrorEstimate() const { return soc_error_est_pct_; }
    float getCCOffsetLsb() const { return cc_offset_lsb_; }
    
    bool rest_sampled_ = false;
    
    // 循环计数-分数累积
    float partial_cycles_;
    
    // 异步配置更新标记
    bool config_update_pending_;
    BMS_Config_t pending_config_;

    // FET操作队列
    volatile PendingFETAction pending_fet_action_;
    void processPendingFETAction();
    // 安全动作（紧急关机/Ship Mode）在未执行前不可被后续 enable/disable 覆盖
    bool queueFETAction(PendingFETAction action);
    
    void updateSOC(BMS_State& bmsState);
    void updateFaultLogic(BMS_State& bmsState);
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
    
    // I2C隔离芯片电源控制
    inline void i2cPowerOn() {
        if (!i2c_power_enabled_) {
            digitalWrite(BQ76920_I2CVCC_PIN, HIGH);
            delayMicroseconds(900);
            i2c_power_enabled_ = true;
        }
    }
    inline void i2cPowerOff() {
        if (i2c_power_enabled_) {
            digitalWrite(BQ76920_I2CVCC_PIN, LOW);
            i2c_power_enabled_ = false;
        }
    }

    unsigned long last_balancing_stop_time_ = 0;  // 上次停止均衡的时间，0表示不在冷却期
    static const unsigned long BALANCE_COUNT_INTERVAL = 600000;

    // 自消耗计算 - 原始采样缓冲区
    RawSample raw_buffer_[RAW_BUFFER_SIZE];
    uint8_t raw_buffer_idx_ = 0;
    uint32_t last_raw_sample_time_ = 0;

    // 电流突变快照 - 缓冲区
    static const uint8_t BURST_BUFFER_SIZE = 5;
    BurstSample burst_buffer_[BURST_BUFFER_SIZE];
    uint8_t burst_buffer_idx_ = 0;

    // 采集统计
    uint32_t raw_call_count_ = 0;
    uint32_t raw_skip_ntp_ = 0;
    uint32_t raw_skip_interval_ = 0;
    uint32_t raw_flush_count_ = 0;
    uint32_t raw_flush_fail_ = 0;
    float self_consumption_mA_ = 0.0f;       // 当前自消耗值 (0=未计算)
    uint8_t sc_segment_count_ = 0;            // 合格段数
    uint8_t sc_total_segments_ = 0;           // 总候选段数
    uint32_t sc_last_update_ = 0;             // 最后计算时间
    uint32_t sc_last_check_ = 0;              // 最后检查时间

    void collectRawSample(const BMS_State& bmsState);
    void flushRawBuffer();
    void flushBurstBuffer();
    void cleanupOldRawFiles();
    void loadSelfConsumption();
    void saveSelfConsumption();
    void loadIRData();
    void saveIRData();

    // 内阻估算结果（由 SystemManager 分析任务写入）
    float ir_result_mΩ_[5] = {};                // 每节电池内阻 (mΩ), 0=未测量
    uint8_t ir_sample_count_ = 0;               // 有效突变采样数
};

#endif
