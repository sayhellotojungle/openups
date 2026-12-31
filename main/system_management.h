#ifndef SYSTEM_MANAGEMENT_H
#define SYSTEM_MANAGEMENT_H

#include "runtime.h"
#include "system_protection.h"
#include "bms.h"
#include "power_management.h"
#include "data_structures.h"
#include "event_bus.h"
#include "i18n.h"
#include <mutex>
#include <atomic>

struct SCAnalysisResult {
    float self_consumption_mA;
    uint8_t segment_count;
    uint8_t total_segments;
    bool valid;
};

struct QuiescentSegment {
    uint32_t start_ts;
    uint32_t end_ts;
    int16_t  temp_min;
    int16_t  temp_max;
    float    soc_start;
    float    soc_end;
    uint16_t block_mins;
};

struct RawScanResult {
    QuiescentSegment segments[14];
    int seg_count;
};

class HardwareInterface;
class BMS;
class PowerManagement;
class ConfigManager;
class UPS_HID_Service;
class MQTTService;
class XiaomiSensorBridge;
class XiaomiBeaconBridge;
class SHTC3;

class SystemManagement {
public:

    enum SystemState {
        SYS_STATE_INIT = 0,
        SYS_STATE_NORMAL = 1,
        SYS_STATE_WARNING = 2,
        SYS_STATE_CRITICAL = 3
    };

    explicit SystemManagement(
        HardwareInterface& hw,
        BMS* battery,
        PowerManagement* pm,
        ConfigManager& cm,
        UPS_HID_Service* upsHid = nullptr,
        MQTTService* mqtt = nullptr,
        XiaomiSensorBridge* xiaomi = nullptr,
        SHTC3* shtc = nullptr,
        XiaomiBeaconBridge* miotBeacon = nullptr
    );

    ~SystemManagement();

    bool initialize();

    void update();

    bool isSystemReady() const;
    SystemState getState() const;
    const char* getStateString() const;

    System_Global_State getGlobalState() const {
        std::lock_guard guard(snapshotLock);
        return snapshot;
    }

    BMS* getBMS() { return bms; }
    PowerManagement* getPowerManagement() { return powerManagement; }

    const uint8_t* getADCCalibration();
    void setADCCalibration(uint8_t pin, uint8_t coefficient);

    void saveAllData();

    void clearTips();

    void addTip(StrId fmtId, ...);
    void addTipRaw(const char* fmt, ...);

private:

    HardwareInterface* hardware;
    BMS* bms;
    PowerManagement* powerManagement;
    ConfigManager* configManager;
    UPS_HID_Service* upsHidService;
    MQTTService* mqttService;
    XiaomiSensorBridge* xiaomiBridge;
    XiaomiBeaconBridge* miotBeacon;
    SHTC3* shtc3;

    System_Global_State globalState;
    mutable std::mutex snapshotLock;
    System_Global_State snapshot{};
    std::atomic<bool> shipRequest{false}, resetRequest{false}, clearRequest{false};
    mutable std::recursive_mutex controlLock;
    SystemState currentState;
    SystemState previousState;
    protection::Recovery recovery;
    std::atomic<uint32_t> pendingConfig{0};
    Configuration activeSystem{};
    BMS_Config_t activeBms{};
    Power_Config_t activePower{};
    bool hidEnabled=false;
    bool systemInitialized;
    bool isShutdownRequested;

    unsigned long lastStatusUpdateTime;
    unsigned long lastIndicatorUpdateTime;
    unsigned long lastStateChangeTime;

    unsigned long lastSlowDataUpdate;
    unsigned long lastPowerModeChangeTime;

    unsigned long lastRegisterCheckTime;
    uint8_t regMismatchCountBQ24780s;
    uint8_t regMismatchCountBQ76920;
    bool bq24780sRegWarning;
    bool bq76920RegWarning;

    bool emergency_discharge_disabled_;
    bool discharge_buzzer_active_;

    unsigned long delayedStartTime_;
    unsigned long delayedStartDelay_;
    bool delayedStartExecuted_;

    TaskHandle_t sc_analysis_task_handle_;
    uint32_t last_sc_analysis_time_;

    static constexpr float SOC_LOW_THRESHOLD = 20.0f;
    static constexpr float SOC_CRITICAL_THRESHOLD = 10.0f;
    static constexpr int16_t DISCHARGE_CURRENT_THRESHOLD = -10;
    static constexpr uint16_t POWER_MODE_DEBOUNCE_TIME = 2000;
    static constexpr int16_t CHARGING_CURRENT_THRESHOLD = 10;

    void collectData();

    void executeStateActions();

    void onStateEnter(SystemState newState);
    void onStateExit(SystemState oldState);
    void applyIndicatorNormal();

    void applyIndicatorWarning();

    void applyIndicatorCritical();

    void checkEmergencyShutdown();

    void updateDischargeIndicator();

    void syncOverallStatus();

    void updatePowerMode();

    void syncChargeVoltageHardMax();

    static void onBmsAlarmInterrupt(EventType type, void* param);
    static void onAcokChanged(EventType type, void* param);
    static void onProchotAlert(EventType type, void* param);

    static void onConfigChanged(EventType type,void *param);
    void applyConfig();
    static void onBtnLongPress(EventType type, void* param);

    static void onBmsFaultDetected(EventType type, void* param);

    void handleBmsFault(BMS_Fault_t fault_type);

    static void onBmsShipModeRequest(EventType type, void* param);

    void handleBmsShipModeRequest();

    static void onBmsResetBatteryData(EventType type, void* param);

    void handleBmsResetBatteryData();

    static void scAnalysisTask(void* param);
    void runSelfConsumptionAnalysis(const RawScanResult& scan_result);
    void analyzeBurstIR();
    bool findQuiescentSegments(uint32_t now_ts, const RawScanResult& scan_result, SCAnalysisResult& result);
    bool scanRawSamples(uint32_t cutoff_ts, RawScanResult& result);

    static void onChargeStarted(EventType type, void* param);
    static void onChargeComplete(EventType type, void* param);

    static void onBalancingStarted(EventType type, void* param);
    static void onBalancingStopped(EventType type, void* param);

    void transitionToState(SystemState newState);

    void checkAndExecuteDelayedStart();

    void onDelayedStart();

    void checkBQ24780sRegisters();

    void checkBQ76920Registers();
};

extern SystemManagement* systemManager;

#endif
