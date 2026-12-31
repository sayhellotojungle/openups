#ifndef XIAOMI_BEACON_BRIDGE_H
#define XIAOMI_BEACON_BRIDGE_H

#include "data_structures.h"
#include "miot_auth.h"
#include "miot_device.h"
#include "miot_port.h"
#include <atomic>

class XiaomiBeaconBridge {
public:
    XiaomiBeaconBridge();
    ~XiaomiBeaconBridge();
    XiaomiBeaconBridge(const XiaomiBeaconBridge&) = delete;
    XiaomiBeaconBridge& operator=(const XiaomiBeaconBridge&) = delete;

    static void erasePersisted();

    bool begin();
    void update(const System_Global_State& state);

    void requestPairWindow(uint32_t duration_ms = 0);
    void unbindLive();

    bool active() const { return started_; }
    bool bound() const { return bound_; }
    bool loggedIn() const { return logged_in_; }
    bool stackUp() const { return stack_up_; }
    uint8_t windowMode() const { return stackUp() ? static_cast<uint8_t>(window_mode_.load()) : 0; }
    uint32_t windowLeftS() const;

    uint32_t advRebuildCount() const { return adv_rebuild_count_; }
    uint32_t advStartFailCount() const { return adv_fail_count_; }
    int lastAdvRc() const { return last_adv_rc_; }
    int32_t diagIntPre() const { return diag_int_pre_; }
    int32_t diagIntPostRel() const { return diag_int_post_rel_; }
    int32_t diagIntPostBle() const { return diag_int_post_ble_; }
    int32_t diagRelRc() const { return diag_rel_rc_; }
    int32_t diagIntPostDown() const { return diag_int_post_down_; }
    uint32_t bleCycles() const { return ble_cycles_; }
    uint32_t lastFcnt() const { return next_fcnt_ ? next_fcnt_ - 1 : 0; }
    uint32_t fcntReservedUntil() const { return fcnt_reserved_until_; }

    uint16_t authTraceJson(char* buf, uint16_t cap) const;

    uint16_t authLogDump(char* buf, uint16_t cap) const;

private:

    enum StackMode : uint8_t {
        kModeNone = 0, kModePair = 1, kModeTelemetry = 2, kModeEvent = 3
    };
    static const uint16_t kPid = 0x520B;
    static const char kName[];
    static const char kNvsNs[];
    // 绑定态空口帧更新周期。原项目同为 7s，但底层是 Arduino BLE 库；本移植
    // 走 NimBLE，其 eventq_remove 在临界区整队重排，连续常驻使该操作量放大
    // 千倍后出现 eventq 断言/WDT 崩溃（NimBLE 实现薄弱点）。降为 15s：
    // 网关本就分钟级上报，米家曲线无损，队列冲击再降一半。
    static const uint32_t kAdvGapMs = 15000;
    static const uint32_t kReportIntervalMs = 15000;
    static const uint32_t kBattPushMs = 21600000;
    static const uint32_t kEventRepeatMs = 2500;
    static const uint32_t kEventRetryMs = 2500;
    static const uint32_t kIdleCloseMs = 30000;
    static const uint32_t kAuthIdleCloseMs = 60000;

    static const uint32_t kPairWindowMs = 120000;
    static const uint32_t kTelemetryWindowMs = 45000;
    static const uint32_t kTelemetryPeriodMs = 135000;
    static const uint32_t kBootTelemetryDelayMs = 15000;
    static const uint32_t kBoundPairGraceMs = 120000;
    static const uint32_t kConnHoldCapMs = 60000;
    static const uint32_t kFcntBlockSize = 256;
    static const uint8_t kRxSlots = 32;
    static const uint16_t kRxDatumMax = 244;

    struct Snapshot {
        float temperature, soc, soh;
        bool ac, warn;
    };
    static constexpr uint8_t kSamples = 8;
    Snapshot samples_[kSamples]{};
    uint8_t sample_head_ = 0;
    uint8_t sample_count_ = 0;
    std::atomic<bool> worker_running_{false};
    bool port_ready_ = false;
    bool host_started_ = false;
    bool stopping_ = false;
    bool deinit_failed_ = false;
    static void workerTask_(void* arg);
    void runOnce_(const Snapshot& state);
    bool stopPort_();

    struct RxEvent {
        uint32_t session;
        uint16_t chr;
        uint16_t len;
        uint8_t data[kRxDatumMax];
    };

    int buildFrame_(uint8_t slot);
    bool buildGatt_();
    bool stackUp_(StackMode mode, uint32_t duration_ms);
    void closeWindow_();
    void hardStackDown_();
    void applyAdv_();
    void startAdv_();
    int pickAdvSlot_(uint32_t now);
    bool advSlotValid_(int i) const;
    void pushAllProps_(uint32_t now);
    int notifyChar_(uint16_t c, const uint8_t* d, size_t len);

    struct LinkState {
        uint32_t session = 0;
        uint16_t handle = 0xffff;
        uint16_t mtu = 23;
        uint32_t subscriptions = 0;
    };
    LinkState linkSnapshot_() const;
    uint16_t pickSpecChar_() const;
    void onGattWrite_(uint16_t chr, const uint8_t* data, size_t len);
    bool isAuthCmd_(const uint8_t* d, size_t len) const;
    void handleConnEvent_();
    void fireEvent_(uint16_t obj, const char* name);
    void checkEventEdges_(const Snapshot& state, uint32_t now);
    void drainRxRing_();
    void resetConnectionState_();
    void processUnbind_();
    void trace_(char ev, uint16_t chr, const uint8_t* data, uint8_t len);
    static void portLog_(void* user, const char* line);
    bool reserveFcnt_();
    static bool clearIdentityKey();

    static void portLog_(void* user, int level, const char* tag, const char* fmt, ...);
    static uint32_t portTimeNow_(void* user);
    static int portRandom_(void* user, uint8_t* out, size_t len);
    static int notifySpec_(void* user, const uint8_t* d, size_t len);
    static int notify0010_(void* user, const uint8_t* d, size_t len);
    static int notify0019_(void* user, const uint8_t* d, size_t len);
    static bool idSave_(void* user, const miot_auth_identity_t* id);
    static bool idLoad_(void* user, miot_auth_identity_t* id);
    static bool specGet_(void* user, uint8_t siid, uint16_t piid, miot_spec_value_t* out);
    static int gapEventCb_(struct ble_gap_event* event, void* arg);

    miot_auth_t auth_;
    miot_device_t dev_;
    miot_port_t port_;
    miot_auth_port_t auth_port_;

    uint8_t mac_air_[6];
    uint8_t frame_[32];
    uint8_t frame_len_;
    uint8_t adv_idx_;
    uint8_t hello_fcnt_;
    std::atomic<uint32_t> next_fcnt_{0};
    std::atomic<uint32_t> fcnt_reserved_until_{0};

    float v_temp_;
    uint8_t v_hum_;
    uint8_t v_batt_;
    bool has_humidity_;

    static int access_(uint16_t, uint16_t, struct ble_gatt_access_ctxt*, void*);
    void publishIdentity_();
    uint8_t did_[20];
    uint16_t spec_rx_char_ = 0;
    LinkState link_;
    uint32_t session_ = 0;

    uint8_t adv_payload_[31];
    uint8_t rsp_payload_[31];
    uint8_t adv_len_;
    uint8_t rsp_len_;
    bool adv_on_;

    std::atomic<bool> started_;
    std::atomic<bool> bound_{false};
    std::atomic<bool> logged_in_{false};
    bool connected_;
    uint16_t conn_handle_;
    uint32_t last_inbound_ms_;
    uint32_t last_adv_ms_;
    uint32_t adv_retry_ms_;
    uint32_t adv_last_ms_[3];
    uint32_t last_props_ms_;
    uint32_t batt_push_ms_;
    uint32_t login_ms_;
    uint32_t last_val_ms_;
    uint32_t last_heap_ms_ = 0;
    uint32_t last_heap_log_ms_ = 0;
    uint32_t last_heap_fint_ = 0;
    bool was_bound_;
    bool was_logged_in_;
    bool version_sent_;
    uint8_t login_push_count_;

    uint16_t event_obj_;
    bool event_pending_ = false;
    uint32_t event_retry_until_ = 0;
    uint32_t event_until_ms_;
    uint32_t last_event_ms_;
    uint32_t last_warn_event_ms_;
    bool prev_ac_present_;
    bool prev_warned_;
    bool edges_inited_;
    std::atomic<uint32_t> adv_rebuild_count_{0};
    std::atomic<uint32_t> adv_fail_count_{0};
    std::atomic<int> last_adv_rc_{-1};
    std::atomic<int32_t> diag_int_pre_{-1};
    std::atomic<int32_t> diag_int_post_rel_{-1};
    std::atomic<int32_t> diag_int_post_ble_{-1};
    std::atomic<int32_t> diag_rel_rc_{-999};
    std::atomic<int32_t> diag_int_post_down_{-1};
    std::atomic<uint32_t> ble_cycles_{0};

    std::atomic<bool> stack_up_{false};
    std::atomic<StackMode> window_mode_{kModeNone};
    std::atomic<uint32_t> window_until_ms_{0};
    uint32_t conn_hold_cap_ms_ = 0;
    uint8_t conn_force_tries_ = 0;
    uint32_t next_telemetry_ms_ = 0;
    uint32_t pair_req_dur_ms_ = 0;
    uint32_t unbind_req_ = 0;
    uint32_t pair_retry_duration_ = 0;
    uint32_t pair_retry_until_ = 0;
    uint32_t pair_retry_at_ = 0;
    uint32_t event_retry_at_ = 0;
    bool pair_saw_conn_ = false;

    RxEvent* rx_ring_ = nullptr;
    volatile uint8_t rx_head_;
    volatile uint8_t rx_tail_;

    struct TraceEvent {
        uint32_t t;
        uint16_t chr;
        char ev;
        uint8_t len;
        uint8_t b[10];
    };
    static const uint8_t kTraceSlots = 48;
    uint8_t trace_head_ = 0;
    TraceEvent trace_ring_[kTraceSlots];
    miot_auth_state_t trace_last_state_ = MIOT_AUTH_ST_IDLE;

    static const uint16_t kAlogCap = 640;
    char alog_ring_[kAlogCap];
    uint16_t alog_w_ = 0;
    bool alog_wrapped_ = false;
};

extern XiaomiBeaconBridge* g_xiaomi_beacon;

#endif
