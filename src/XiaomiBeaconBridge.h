#ifndef XIAOMI_BEACON_BRIDGE_H
#define XIAOMI_BEACON_BRIDGE_H

#include <Arduino.h>
#include <BLEServer.h>
#include <atomic>
#include "data_structures.h"
#include "miot/miot_auth.h"
#include "miot/miot_device.h"
#include "miot/miot_port.h"

class XiaomiBeaconBridge : public BLEServerCallbacks, public BLECharacteristicCallbacks {
public:
    XiaomiBeaconBridge();
    ~XiaomiBeaconBridge();

    static void erasePersisted();

    bool begin();
    void update(const System_Global_State& state);
    /* 跨线程安全：可在 async_tcp 任务调用，loopTask 消费后开/延长配对窗 */
    void requestPairWindow(uint32_t duration_ms = 0);
    void unbindLive();

    bool active() const { return started_; }
    bool bound() const { return auth_.bound != 0; }
    bool loggedIn() const { return auth_.logged_in != 0; }
    bool stackUp() const { return stack_up_; }
    bool stackResident() const { return resident_; }
    /* 常驻栈语义：stack_up_=当前已注册 GATT；windowActive()=当前有活动窗。
     * 调度闸门（sc_analysis 等）应看后者——常驻空闲栈不占新内存，不应阻塞。 */
    bool windowActive() const { return stack_up_ && window_mode_ != kModeNone; }
    void forceStackDown();
    void otaHaltRelease();  /* OTA 失败/中止对称解锁 */
    uint8_t windowMode() const { return (uint8_t)window_mode_; }
    uint32_t windowLeftS() const;

    void onConnect(BLEServer* pServer, ble_gap_conn_desc* desc) override;
    void onDisconnect(BLEServer* pServer, ble_gap_conn_desc* desc) override;
    void onMtuChanged(BLEServer* pServer, ble_gap_conn_desc* desc, uint16_t mtu) override;
    void onWrite(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc) override;
    void onRead(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc) override;
    void onSubscribe(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc, uint16_t subValue) override;
    void onStatus(BLECharacteristic* pCharacteristic, BLECharacteristicCallbacks::Status s, uint32_t code) override;

    // 诊断计数（/api/diag 消费，排查 BLE/WiFi 共存劣化）
    uint32_t advRebuildCount() const { return adv_rebuild_count_; }
    uint32_t advStartFailCount() const { return adv_fail_count_; }
    int lastAdvRc() const { return last_adv_rc_; }
    int32_t diagIntPre() const { return diag_int_pre_; }
    int32_t diagIntPostRel() const { return diag_int_post_rel_; }
    int32_t diagIntPostBle() const { return diag_int_post_ble_; }
    int32_t diagRelRc() const { return diag_rel_rc_; }
    int32_t diagIntPostDown() const { return diag_int_post_down_; }
    uint32_t bleCycles() const { return ble_cycles_; }
    /* 认证链路记录仪：渲染 JSON 数组到调用方缓冲，返回长度（0=无事件） */
    uint16_t authTraceJson(char* buf, uint16_t cap) const;
    /* 协议日志文本听诊器：线性化文字环到 buf，返回长度 */
    uint16_t authLogDump(char* buf, uint16_t cap) const;

private:
    // 领普智能温湿度计 KS2（linp.sensor_ht.ks2bb / KS2BB）
    enum StackMode : uint8_t {
        kModeNone = 0, kModePair = 1, kModeTelemetry = 2, kModeEvent = 3
    };
    static const uint16_t kPid = 0x520B;
    static const char kName[];
    static const char kNvsNs[];
    static const uint32_t kAdvGapMs = 7000;
    static const uint32_t kReportIntervalMs = 15000;
    static const uint32_t kBattPushMs = 21600000;
    static const uint32_t kEventRepeatMs = 2500;
    static const uint32_t kEventRetryMs = 2500;
    static const uint32_t kIdleCloseMs = 30000;
    static const uint32_t kAuthIdleCloseMs = 60000;
    /* 栈潮汐制：默认拆栈（BLE 栈+GATT 合计钉死内部 RAM 约 86KB，实测 136K→50K，
     * 常驻会饿死 lwIP 发送路径，大 HTTP 响应中途卡死+崩溃）。配对窗由 Web 按钮/
     * 开机触发，到期拆栈；绑定后定期开遥测窗保米家数据新鲜；事件短暂开窗快播。 */
    /* 开窗内存闸门：实测整窗生命周期耗内部 RAM 约 86KB，96KB = 实测 + 余量。
     * 旧经验值 113KB+8KB 高出约 50KB，夜间内存临界时会把遥测窗整段拒开数小时
     * （米家图表无点、清晨自愈）。被拒由 update() 30s 后重试。 */
    static const uint32_t kStackGateFree = 96u * 1024u;
    static const uint32_t kStackGateBig = 8192;
    /* 窗内强制拆窗只留真临界级：旧 8KB/3KB 在 WiFi 忙时误杀窗口（叠加
     * last_heap_ms_ 开窗不重置，开窗后首个主循环即判），图表表现为孤立点 */
    static const uint32_t kWindowKillFree = 4000;
    static const uint32_t kWindowKillBig = 2000;
    static const uint32_t kPairWindowMs = 120000;       /* 配对发现窗 2min */
    static const uint32_t kTelemetryWindowMs = 45000;   /* 遥测窗 45s */
    static const uint32_t kTelemetryPeriodMs = 135000;
    static const uint32_t kBootTelemetryDelayMs = 15000;
    static const uint32_t kBoundPairGraceMs = 120000;
    static const uint32_t kConnHoldCapMs = 60000;       /* 窗满仍被连接：延长硬顶 */
    static const uint32_t kFcntBlockSize = 256;
    static const uint8_t kRxSlots = 32;
    static const uint16_t kRxDatumMax = 244;

    struct RxEvent {
        uint32_t session;
        uint16_t chr;
        uint16_t len;
        uint8_t data[kRxDatumMax];
    };

    int buildFrame_(uint8_t slot);
    bool buildGatt_();
    bool stackUp_(StackMode mode, uint32_t duration_ms);
    void stackDown_();      /* 常驻态=只关窗不拆栈（见实现注释） */
    void hardStackDown_();  /* 真拆栈：内存危机/OTA/僵尸栈兜底/析构 */
    bool resident_ = false; /* 本次开机已起栈：NimBLE 拆栈重开服务表腐蚀（实测重开后 FE95
                             * 注册 handle=0xffff、半腐蚀态窗内 panic），故会话内只 init 一次 */
    std::atomic<bool> teardown_{false};  /* hardStackDown_ 执行中：防双 deinit */
    std::atomic<bool> ota_halt_{false};  /* OTA 已发起：拒绝一切再起栈，防上传中途 86K 被夺回 */
    std::atomic<bool> teardown_req_{false};  /* OTA 请求 loop 拆栈：deinit 归主任务执行 */
    uint32_t ota_halt_ms_ = 0;               /* 立牌时刻：上传中止无回调时超时解锁 */
    /* 拒开episode跟踪：连续拒开≥30s 收口时向 NVS "dfr" 写一条现场（节频防磨损） */
    static void deferNote_(uint32_t now, uint32_t freeB, uint32_t bigB);
    static void deferClose_();
    void applyAdv_();
    void startAdv_();
    int pickAdvSlot_(uint32_t now);
    bool advSlotValid_(int i) const;
    void pushAllProps_(uint32_t now);
    int notifyChar_(BLECharacteristic* c, const uint8_t* d, size_t len);
    uint16_t channel_(BLECharacteristic* c) const;
    struct LinkState {
        uint32_t session = 0;
        uint16_t handle = 0xffff;
        uint16_t mtu = 23;
        uint32_t subscriptions = 0;
    };
    LinkState linkSnapshot_() const;
    BLECharacteristic* pickSpecChar_() const;
    void onGattWrite_(uint16_t chr, const uint8_t* data, size_t len);
    bool isAuthCmd_(const uint8_t* d, size_t len) const;
    void handleConnEvent_();
    void fireEvent_(uint16_t obj, const char* name);
    void checkEventEdges_(const System_Global_State& state, uint32_t now);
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
    uint32_t next_fcnt_;
    uint32_t fcnt_reserved_until_;

    float v_temp_;
    uint8_t v_hum_;
    uint8_t v_batt_;
    bool has_humidity_;

    BLEServer* pServer_;
    BLECharacteristic* c0001_ = nullptr;   /* token 通道（绑定后 App 回读核对身份） */
    BLECharacteristic* c0010_;
    BLECharacteristic* c0019_;
    BLECharacteristic* c001a_;
    BLECharacteristic* c001b_;
    BLECharacteristic* c0013_;
    BLECharacteristic* c0014_;
    BLECharacteristic* spec_rx_char_;
    LinkState link_;
    uint32_t session_ = 0;

    uint8_t adv_payload_[31];
    uint8_t rsp_payload_[31];
    uint8_t adv_len_;
    uint8_t rsp_len_;
    bool adv_on_;

    bool started_;
    bool connected_;
    uint16_t conn_handle_;
    uint32_t last_inbound_ms_;
    uint32_t last_adv_ms_;
    uint32_t adv_retry_ms_;   /* 广播停播兜底重拉的 1s 节流时戳 */
    uint32_t adv_last_ms_[3];
    uint32_t last_props_ms_;
    uint32_t batt_push_ms_;
    uint32_t login_ms_;
    uint32_t last_val_ms_;
    uint32_t last_heap_ms_ = 0;   /* 窗内每 5s 采样内部 RAM */
    uint32_t last_heap_log_ms_ = 0;  /* 上次真正写入 authlog 的时刻（30s 节拍+低水位触发） */
    uint32_t last_heap_fint_ = 0;    /* 上次采样的内部堆，用于「掉≥2KB」突降触发 */
    bool was_bound_;
    bool was_logged_in_;
    bool version_sent_;
    uint8_t login_push_count_;

    // 事件上报：断电→单击、恢复→双击、警告→长按（KS2 按键事件，可触发米家自动化）
    uint16_t event_obj_;
    uint16_t queuedEvents_[8] = {};
    uint8_t queuedCount_ = 0;
    bool event_pending_ = false;
    uint32_t event_retry_until_ = 0;
    uint32_t event_deadline_ = 0;  /* 拆栈态事件顺延补发的最后期限（fireEvent_+60s） */
    uint32_t event_until_ms_;
    uint32_t last_event_ms_;
    uint32_t last_warn_event_ms_;
    bool prev_ac_present_;
    bool prev_warned_;
    bool edges_inited_;
    uint32_t adv_rebuild_count_ = 0;
    uint32_t adv_fail_count_ = 0;
    uint8_t up_fail_streak_ = 0;  /* 连续起栈失败次数（init/堆低/GATT），≥2 退避加长防重入腐蚀加剧 */
    int last_adv_rc_ = -1;  /* -1 = 从未尝试启动 */
    int32_t diag_int_pre_ = -1;
    int32_t diag_int_post_rel_ = -1;
    int32_t diag_int_post_ble_ = -1;
    int32_t diag_rel_rc_ = -999;
    int32_t diag_int_post_down_ = -1;
    uint32_t ble_cycles_ = 0;

    // 栈潮汐状态（仅 loopTask 读写；pair_req_ 例外：web 任务置位）
    bool stack_up_ = false;
    StackMode window_mode_ = kModeNone;
    uint32_t window_until_ms_ = 0;
    uint32_t conn_hold_cap_ms_ = 0;
    uint8_t conn_force_tries_ = 0;  /* 窗满后强断次数：对端事件丢失时对死句柄反复 disconnect 会永挂 */
    uint32_t next_telemetry_ms_ = 0;
    uint32_t pair_req_dur_ms_ = 0;
    uint32_t unbind_req_ = 0;
    uint32_t pair_retry_duration_ = 0;
    uint32_t pair_retry_until_ = 0;
    uint32_t pair_retry_at_ = 0;
    uint32_t event_retry_at_ = 0;
    bool pair_saw_conn_ = false;  /* 本配对窗内手机连过：窗满一次性续 60s（认证中断重试） */

    RxEvent* rx_ring_ = nullptr;
    volatile uint8_t rx_head_;
    volatile uint8_t rx_tail_;

    /* 认证链路记录仪（排查米家绑定卡点；环形覆盖，读自 web 任务） */
    struct TraceEvent {
        uint32_t t;
        uint16_t chr;
        char ev;            /* W=写 R=回包 N=通知失败 C/D=连接断开 S=订阅 M=MTU A=状态机 */
        uint8_t len;
        uint8_t b[10];
    };
    static const uint8_t kTraceSlots = 48;  /* 一次完整绑定尝试 ≈35 事件：32 槽会被上一次尝试挤掉开头 */
    uint8_t trace_head_ = 0;
    TraceEvent trace_ring_[kTraceSlots];
    miot_auth_state_t trace_last_state_ = MIOT_AUTH_ST_IDLE;

    /* miot_auth 协议日志的文字环形听诊器（loopTask 写 / async_tcp 读，快照语义） */
    static const uint16_t kAlogCap = 640;  /* R17：30s 节拍下窗内遥测~140B+协议~300B，不冲顶 */
    char alog_ring_[kAlogCap];
    uint16_t alog_w_ = 0;
    bool alog_wrapped_ = false;
};

extern XiaomiBeaconBridge* g_xiaomi_beacon;

#endif
