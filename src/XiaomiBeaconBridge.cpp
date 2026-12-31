#include "XiaomiBeaconBridge.h"
#include "work_schedule.h"
#include "debug.h"
#include "crash_ring.h"

#include <BLEDevice.h>
#include <BLE2902.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>

#include <esp_mac.h>
#include <esp_random.h>
#include <esp_coexist.h>
#include <esp_bt.h>
#include <esp_heap_caps.h>
#include <WiFi.h>
#include <nvs.h>
#include <nvs_flash.h>
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs_mbuf.h"

#include "miot/miot_beacon.h"
#include "miot/miot_spec.h"

extern "C" void miot_port_esp32_crypto_init(void);

XiaomiBeaconBridge* g_xiaomi_beacon = nullptr;
static portMUX_TYPE traceMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE linkMux = portMUX_INITIALIZER_UNLOCKED;

bool miotBeaconStatusActive() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->active(); }
uint32_t miotBeaconDiagRebuild() { return g_xiaomi_beacon ? g_xiaomi_beacon->advRebuildCount() : 0; }
uint32_t miotBeaconDiagFail() { return g_xiaomi_beacon ? g_xiaomi_beacon->advStartFailCount() : 0; }
int miotBeaconDiagLastRc() { return g_xiaomi_beacon ? g_xiaomi_beacon->lastAdvRc() : -999; }
/* BLE 初始化内部 RAM 归因（-1 = begin 未执行） */
int32_t miotBeaconDiagIntPre() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagIntPre() : -1; }
int32_t miotBeaconDiagIntPostRel() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagIntPostRel() : -1; }
int32_t miotBeaconDiagIntPostBle() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagIntPostBle() : -1; }
int32_t miotBeaconDiagRelRc() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagRelRc() : -999; }
bool miotBeaconStatusBound() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->bound(); }
bool miotBeaconStatusLoggedIn() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->loggedIn(); }
bool miotBeaconDiagStackUp() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->stackUp(); }
uint8_t miotBeaconDiagWindowMode() { return g_xiaomi_beacon ? g_xiaomi_beacon->windowMode() : 0; }
uint32_t miotBeaconDiagWindowLeftS() { return g_xiaomi_beacon ? g_xiaomi_beacon->windowLeftS() : 0; }
uint32_t miotBeaconDiagCycles() { return g_xiaomi_beacon ? g_xiaomi_beacon->bleCycles() : 0; }
int32_t miotBeaconDiagIntPostDown() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagIntPostDown() : -1; }
bool miotBeaconDiagResident() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->stackResident(); }
void miotBeaconForceStackDown() { if (g_xiaomi_beacon != nullptr) g_xiaomi_beacon->forceStackDown(); }
void miotBeaconOtaHaltRelease() { if (g_xiaomi_beacon != nullptr) g_xiaomi_beacon->otaHaltRelease(); }
bool miotBeaconPairWindow(uint32_t dur_ms) {
    if (g_xiaomi_beacon == nullptr || !g_xiaomi_beacon->active()) {
        return false;
    }
    g_xiaomi_beacon->requestPairWindow(dur_ms);
    return true;
}
uint16_t miotBeaconAuthTrace(char* buf, uint16_t cap) {
    if (g_xiaomi_beacon == nullptr) {
        return 0;
    }
    return g_xiaomi_beacon->authTraceJson(buf, cap);
}
uint16_t miotBeaconAuthLog(char* buf, uint16_t cap) {
    if (g_xiaomi_beacon == nullptr) {
        return 0;
    }
    return g_xiaomi_beacon->authLogDump(buf, cap);
}
bool miotBeaconUnbind() {
    if (g_xiaomi_beacon == nullptr || !g_xiaomi_beacon->active()) {
        return false;
    }
    g_xiaomi_beacon->unbindLive();
    return true;
}

const char XiaomiBeaconBridge::kName[] = "KS2BB";
const char XiaomiBeaconBridge::kNvsNs[] = "ks2bb";

/* 领普 KS2（linp.sensor_ht.ks2bb）MiBeacon 对象号。
 * 公式（上游 ks2_adv 实机验证）：属性 eid = 0x4000|(siid<<10)|(piid-1000)，
 * 事件再或上 0x0200。 */
static const uint16_t kObjTemp   = 0x4801;  /* 2.p.1001 温度 float */
static const uint16_t kObjHum    = 0x4802;  /* 2.p.1002 湿度 uint8 */
static const uint16_t kObjBatt   = 0x5003;  /* 4.p.1003 电量 uint8 */
static const uint16_t kObjClick  = 0x560C;  /* 5.e.1012 单击 ← 断电 */
static const uint16_t kObjDouble = 0x560D;  /* 5.e.1013 双击 ← 市电恢复 */
static const uint16_t kObjHold   = 0x560E;  /* 5.e.1014 长按 ← 警告/故障 */

XiaomiBeaconBridge::XiaomiBeaconBridge()
    : v_temp_(NAN), v_hum_(0), v_batt_(100), has_humidity_(false),
      pServer_(nullptr), c0010_(nullptr), c0019_(nullptr), c001a_(nullptr), c001b_(nullptr),
      c0013_(nullptr), c0014_(nullptr), spec_rx_char_(nullptr),
      adv_len_(0), rsp_len_(0), adv_on_(false),
      started_(false), connected_(false), conn_handle_(0xFFFF),
      last_inbound_ms_(0), last_adv_ms_(0), adv_retry_ms_(0), last_props_ms_(0), batt_push_ms_(0),
      login_ms_(0), last_val_ms_(0),
      was_bound_(false), was_logged_in_(false),
      version_sent_(false), login_push_count_(0),
      event_obj_(0), event_until_ms_(0), last_event_ms_(0), last_warn_event_ms_(0),
      prev_ac_present_(false), prev_warned_(false), edges_inited_(false),
      rx_head_(0), rx_tail_(0) {
    memset(&auth_, 0, sizeof(auth_));
    memset(&dev_, 0, sizeof(dev_));
    memset(&port_, 0, sizeof(port_));
    memset(&auth_port_, 0, sizeof(auth_port_));
    memset(mac_air_, 0, sizeof(mac_air_));
    memset(frame_, 0, sizeof(frame_));
    memset(adv_last_ms_, 0, sizeof(adv_last_ms_));
    memset(trace_ring_, 0, sizeof(trace_ring_));
    frame_len_ = 0;
    adv_idx_ = 0;
    hello_fcnt_ = 1;
    next_fcnt_ = 0;
    fcnt_reserved_until_ = 0;
}

XiaomiBeaconBridge::~XiaomiBeaconBridge() {
    hardStackDown_();
    free(rx_ring_);
}

// ---------------------------------------------------------------------------
// NVS 持久化
// ---------------------------------------------------------------------------

void XiaomiBeaconBridge::erasePersisted() {
    nvs_flash_init();
    /* 顺带清掉历史型号（3 Pro 时期的 "t3pro"）的孤儿命名空间 */
    static const char* const kNamespaces[2] = { kNvsNs, "t3pro" };
    for (const char* ns : kNamespaces) {
        nvs_handle_t h;
        if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) {
            continue;
        }
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool XiaomiBeaconBridge::clearIdentityKey() {
    nvs_flash_init();
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_erase_key(h, "ident");
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}

bool XiaomiBeaconBridge::idSave_(void* user, const miot_auth_identity_t* id) {
    (void)user;
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(h, "ident", id, sizeof(*id));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    DBG.printf_P(PSTR("MiBeacon: identity saved rc=%d\n"), (int)err);
    return err == ESP_OK;
}

bool XiaomiBeaconBridge::idLoad_(void* user, miot_auth_identity_t* id) {
    (void)user;
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(*id);
    esp_err_t err = nvs_get_blob(h, "ident", id, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*id)) {
        return false;
    }
    if (id->pid != kPid) {
        /* 型号已切换（如 3 Pro → KS2）：旧绑定身份的 did 不属于本型号，云端会查档失败 */
        DBG.printf_P(PSTR("MiBeacon: identity pid=%04X != %04X, ignored\n"), id->pid, kPid);
        return false;
    }
    {
        /* did 全零 = 上次绑定只走到"绑定成功回执"就中断（云端 did 从未下发）。
         * 若照单认领，设备永发加密注册帧、永不再发 hello，App 既看不见也重绑不了，
         * 卡死在"本地已绑定、云端查无此机"。丢弃半截身份，自愈回未绑定态。 */
        bool has_did = false;
        for (size_t i = 0; i < sizeof(id->did); i++) {
            if (id->did[i] != 0) {
                has_did = true;
                break;
            }
        }
        if (!has_did) {
            DBG.println(F("MiBeacon: identity without did (half-done bind), ignored"));
            return false;
        }
    }
    DBG.printf_P(PSTR("MiBeacon: identity loaded did=%02X%02X%02X%02X\n"),
                 id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}

bool XiaomiBeaconBridge::reserveFcnt_() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(kNvsNs, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        DBG.println(F("MiBeacon: fcnt storage unavailable"));
        return false;
    }

    uint32_t start = 0;
    err = nvs_get_u32(h, "fcnt_limit", &start);
    if (err == ESP_ERR_NVS_NOT_FOUND && fcnt_reserved_until_ == 0) {
        err = nvs_get_u32(h, "fcnt", &start);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        if (err == ESP_OK) {
            start = start < kFcntBlockSize ? kFcntBlockSize : start + 10;
        }
    }
    if (err == ESP_OK && (start < kFcntBlockSize || start < fcnt_reserved_until_ ||
                          start > UINT32_MAX - kFcntBlockSize)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        err = nvs_set_u32(h, "fcnt_limit", start + kFcntBlockSize);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        DBG.printf_P(PSTR("MiBeacon: fcnt reserve failed rc=%d\n"), (int)err);
        return false;
    }

    next_fcnt_ = start;
    fcnt_reserved_until_ = start + kFcntBlockSize;
    return true;
}

// ---------------------------------------------------------------------------
// 开窗拒开诊断：累计计数 + episode 级现场（NVS "dfr" 持久化，重启后 /api/diag 可读）
// ---------------------------------------------------------------------------

static uint32_t deferredCount, deferredFree, deferredLargest;
uint32_t miotBeaconDeferred() { return __atomic_load_n(&deferredCount, __ATOMIC_RELAXED); }
uint32_t miotBeaconDeferredFree() { return __atomic_load_n(&deferredFree, __ATOMIC_RELAXED); }
uint32_t miotBeaconDeferredLargest() { return __atomic_load_n(&deferredLargest, __ATOMIC_RELAXED); }

/* episode = 一段连续拒开。结束（成功开窗）且时长 ≥30s、次数 ≥2 才落 NVS 一条，
 * blob 5×u32：{时长s, 拒开次数, 最低内部空闲, 最低连续块, 结束uptime_ms}。
 * 夜间"数小时图表无点"事后无法蹲守，重启后也能从 /api/diag 拿到现场。 */
static uint32_t epStart, epCnt, epMinFree, epMinBig;
static uint32_t g_defer_ep[5];
uint32_t miotBeaconDeferEpDur() { return g_defer_ep[0]; }
uint32_t miotBeaconDeferEpCnt() { return g_defer_ep[1]; }
uint32_t miotBeaconDeferEpMin() { return g_defer_ep[2]; }
uint32_t miotBeaconDeferEpBig() { return g_defer_ep[3]; }
uint32_t miotBeaconDeferLiveS() {
    const uint32_t s = __atomic_load_n(&epStart, __ATOMIC_RELAXED);
    return s ? (uint32_t)(millis() - s) / 1000u : 0;
}

void XiaomiBeaconBridge::deferNote_(uint32_t now, uint32_t freeB, uint32_t bigB) {
    if (!__atomic_load_n(&epStart, __ATOMIC_RELAXED)) {
        __atomic_store_n(&epMinFree, freeB, __ATOMIC_RELAXED);
        __atomic_store_n(&epMinBig, bigB, __ATOMIC_RELAXED);
        __atomic_store_n(&epCnt, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&epStart, now, __ATOMIC_RELAXED);
        return;
    }
    if (freeB < __atomic_load_n(&epMinFree, __ATOMIC_RELAXED)) {
        __atomic_store_n(&epMinFree, freeB, __ATOMIC_RELAXED);
    }
    if (bigB < __atomic_load_n(&epMinBig, __ATOMIC_RELAXED)) {
        __atomic_store_n(&epMinBig, bigB, __ATOMIC_RELAXED);
    }
    __atomic_fetch_add(&epCnt, 1u, __ATOMIC_RELAXED);
}

void XiaomiBeaconBridge::deferClose_() {
    const uint32_t start = __atomic_exchange_n(&epStart, 0u, __ATOMIC_RELAXED);
    if (!start) return;
    const uint32_t dur_s = (uint32_t)(millis() - start) / 1000u;
    const uint32_t cnt = __atomic_load_n(&epCnt, __ATOMIC_RELAXED);
    if (dur_s < 30 || cnt < 2) return;
    uint32_t rec[5] = { dur_s, cnt,
                       __atomic_load_n(&epMinFree, __ATOMIC_RELAXED),
                       __atomic_load_n(&epMinBig, __ATOMIC_RELAXED),
                       (uint32_t)millis() };
    memcpy(g_defer_ep, rec, sizeof(rec));
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_blob(h, "dfr", rec, sizeof(rec)) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }
}

// ---------------------------------------------------------------------------
// GATT 服务
// ---------------------------------------------------------------------------

bool XiaomiBeaconBridge::begin() {
    if (started_) return true;
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr size_t bytes = kRxSlots * sizeof(RxEvent);
    rx_ring_ = static_cast<RxEvent*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rx_ring_ && heap_caps_get_free_size(caps) >= bytes + kStackGateFree) {
        rx_ring_ = static_cast<RxEvent*>(heap_caps_malloc(bytes, caps));
    }
    if (!rx_ring_) {
        DBG.println(F("MiBeacon: no RX buffer, disabled"));
        return false;
    }

    /* v1.5.11 回退为出厂 efuse MAC。v1.5.9 换派生基址 CE:5A:01"破幽灵残档"
     * 实测是自断生路：历史最深一轮（App 完成云端注册、写入 did 并写 0x13）
     * 正是靠出厂 MAC 下的既有云端档案过的建档关；换派生 MAC 后两轮全部死在
     * 建档门口——App 收齐公钥/devConfirm、回 ACK 后 90ms 内退订断开（trace
     * 全程录像，设备侧零缺帧）。云端能否为 custom_esp32 新品建档存疑，但
     * 「出厂 MAC+复用档案」是实证走通过的路：先回已验证路线，若停回 -28
     * （云端层报错）也比死在云端门外更深、更可诊断。 */

    /* 共存偏置 WiFi（表意保留）：本工具链 IDF 5.5.5 中 esp_coex_preference_set
     * 已实为弃用空壳（反汇编证实函数体直接 return ESP_OK），保留调用以防日后
     * SDK 兑现语义；本轮实际降载全部来自 startAdv_ 的单信道 + 放宽间隔。 */
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);

    /* 关 WiFi 轻睡眠（STA 常醒）：BLE 广播在场时 modem sleep 的"空闲→首包"
     * 路径严重劣化（实测静置 60s 后 GET / = 11.2s；BLE 禁用版同场景 0.6s）：
     * STA 休眠期间 AP 缓冲数据，DTIM 唤醒窗口又被 BLE 广播事件干扰，退避重听。
     * UPS 主板无电池续航压力，用几十 mA 换交互延迟是划算的。 */
    WiFi.setSleep(false);

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) {
        mac_air_[i] = mac[5 - i];
    }

    port_.send_notify = &XiaomiBeaconBridge::notifySpec_;
    port_.time_now = &XiaomiBeaconBridge::portTimeNow_;
    port_.random = &XiaomiBeaconBridge::portRandom_;
    port_.log = &XiaomiBeaconBridge::portLog_;
    port_.user = this;

    auth_port_.notify_0010 = &XiaomiBeaconBridge::notify0010_;
    auth_port_.notify_0019 = &XiaomiBeaconBridge::notify0019_;
    auth_port_.save = &XiaomiBeaconBridge::idSave_;
    auth_port_.load = &XiaomiBeaconBridge::idLoad_;
    auth_port_.random = &XiaomiBeaconBridge::portRandom_;
    auth_port_.log = &XiaomiBeaconBridge::portLog_;
    auth_port_.user = this;

    miot_device_init(&dev_, &port_);
    miot_device_attach(&dev_, nullptr, 0, &XiaomiBeaconBridge::specGet_, nullptr, this);

    miot_port_esp32_crypto_init();
    miot_auth_init(&auth_, &auth_port_);
    miot_auth_set_mode(&auth_, MIOT_AUTH_MODE_STANDARD);
    if (!auth_.bound) memset(&auth_.id, 0, sizeof(auth_.id));
    auth_.id.pid = kPid;
    memcpy(auth_.id.mac, mac_air_, 6);

    miot_auth_prepare(&auth_);

    was_bound_ = miot_auth_is_bound(&auth_) != 0;
    /* 首帧按槽位有效性选槽：温度未就绪时退回电量槽，避免广播 NaN 载荷 */
    adv_idx_ = advSlotValid_(0) ? 0 : 2;
    uint32_t now = millis();
    for (int i = 0; i < 3; i++) {
        adv_last_ms_[i] = now;
    }
    __atomic_store_n(&last_inbound_ms_, now, __ATOMIC_RELAXED);
    last_props_ms_ = now;
    batt_push_ms_ = now;
    last_adv_ms_ = now;
    last_val_ms_ = now - 3000;
    {   /* 载入上次拒开 episode 现场：夜间静默无法实时蹲守，重启后 /api/diag 仍可取证 */
        nvs_handle_t h;
        if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
            size_t len = sizeof(g_defer_ep);
            if (nvs_get_blob(h, "dfr", g_defer_ep, &len) != ESP_OK ||
                len != sizeof(g_defer_ep)) {
                memset(g_defer_ep, 0, sizeof(g_defer_ep));
            }
            nvs_close(h);
        }
    }
    started_ = true;
    if (was_bound_) {
        next_telemetry_ms_ = now + kBootTelemetryDelayMs;
        DBG.println(F("MiBeacon: init complete (bound; stack dormant, telemetry scheduled)"));
    } else {
        DBG.println(F("MiBeacon: init complete (unbound; press Pair button to advertise)"));
    }
    return true;
}

// ---------------------------------------------------------------------------
// 栈潮汐：stackUp_ / stackDown_ / buildGatt_
//   BLE 栈+GATT 实测约 86KB 钉死内部 RAM，常驻会饿死 lwIP 发送路径（实测大响应中途卡死
//   + 崩溃重启），因此默认拆栈、按需开窗。BLEDevice::deinit(false)：完整拆栈
//   并归还栈/控制器堆内存，但保留 BT 内存池标记以允许再次 init；deinit(true)
//   会 btMemRelease(BLE) 永久禁止重初（core 源码注释明示），故用 false。
// ---------------------------------------------------------------------------

bool XiaomiBeaconBridge::stackUp_(StackMode mode, uint32_t duration_ms) {
    if (ota_halt_) {
        return false;  /* OTA 上传窗口内禁止起栈：事件/配对窗不得把 86K 重新钉住 */
    }
    uint32_t now = millis();
    uint32_t until = now + duration_ms;
    if (stack_up_) {
        /* 常驻态重开窗：只延长窗口/切换形态，按新状态重挂广播（不重建 GATT） */
        const bool reopen = (mode == kModePair) || (window_mode_ == kModeNone);
        if ((int32_t)(until - window_until_ms_) > 0) {
            window_until_ms_ = until;
        }
        if (mode == kModePair) {
            window_mode_ = kModePair;
        } else if (window_mode_ == kModeNone) {
            window_mode_ = mode;
        }
        if (reopen) {
            if (ble_gap_adv_active()) ble_gap_adv_stop();
            adv_on_ = false;
            if (buildFrame_(adv_idx_) >= 0) applyAdv_();
        }
        return true;
    }
    if (!WorkSchedule::canStartBle(mode == kModeTelemetry)) return false;
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t available = heap_caps_get_free_size(caps);
    const size_t largest = heap_caps_get_largest_free_block(caps);
    if (available < kStackGateFree || largest < kStackGateBig) {
        __atomic_store_n(&deferredFree, available, __ATOMIC_RELAXED);
        __atomic_store_n(&deferredLargest, largest, __ATOMIC_RELAXED);
        __atomic_fetch_add(&deferredCount, 1u, __ATOMIC_RELAXED);
        deferNote_(now, (uint32_t)available, (uint32_t)largest);
        return false;
    }
    if (ble_cycles_ == 0) {
        /* 首次上栈：内部 RAM 归因采样（S3 上经典 BT 释放为空操作，仅表意保留） */
        diag_int_pre_ = (int32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        diag_rel_rc_ = (int32_t)esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
        diag_int_post_rel_ = (int32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!BLEDevice::init(kName)) {
        ++up_fail_streak_;  /* 计入连败退避；半失败若置了 initialized 标志由 deinit 回收，否则空操作 */
        DBG.println(F("MiBeacon: BLE stack init failed"));
        CrashRing::push(CrashRing::TAG_BLE_FAIL, 1);
        BLEDevice::deinit(false);
        return false;
    }
    if (ble_cycles_ == 0) {
        diag_int_post_ble_ = (int32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    /* 起栈失败分型取证：历次 panic 前均见 "GATT build failed"，但当时 heap 明明充足，
     * 复合条件分不清是哪步烂（NimBLE 重入腐蚀嫌疑），需 rc/free/big 级证据。 */
    uint8_t why = 0;
    const size_t post_free = heap_caps_get_free_size(caps);
    const size_t post_big = heap_caps_get_largest_free_block(caps);
    if (post_free < 8000 || post_big < 3000) {
        why = 2;
    } else if (!buildGatt_()) {
        why = 3;
    }
    if (why) {
        ++up_fail_streak_;
        DBG.printf_P(PSTR("MiBeacon: stack up failed why=%u free=%u big=%u streak=%u\n"),
                     (unsigned)why, (unsigned)post_free, (unsigned)post_big,
                     (unsigned)up_fail_streak_);
        CrashRing::push(CrashRing::TAG_BLE_FAIL, why);
        BLEDevice::deinit(false);
        stack_up_ = false;
        pServer_ = nullptr;
        c0001_ = nullptr;
        c0010_ = nullptr;
        c0019_ = nullptr;
        c001a_ = nullptr;
        c001b_ = nullptr;
        c0013_ = nullptr;
        c0014_ = nullptr;
        return false;
    }
    up_fail_streak_ = 0;
    resident_ = true;  /* 本次开机唯一一次 init：此后所有"拆栈"只关窗（见 stackDown_ 注释） */
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    link_ = LinkState{};
    session_ = 0;
    adv_on_ = false;
    stack_up_ = true;
    window_mode_ = mode;
    window_until_ms_ = until;
    conn_hold_cap_ms_ = 0;
    conn_force_tries_ = 0;
    pair_saw_conn_ = false;
    ble_cycles_++;
    CrashRing::push(CrashRing::TAG_BLE_UP, (uint8_t)mode);
    deferClose_();
    /* 巡检基准复位：起栈瞬间正是内存低点，若不重置 last_heap_ms_，开窗后第一次
     * update() 就走拆窗判定（旧版缺陷：窗刚开即被掐，图表只剩孤立点） */
    last_heap_ms_ = now;
    last_heap_fint_ = (uint32_t)heap_caps_get_free_size(caps);
    if (buildFrame_(adv_idx_) >= 0) {
        applyAdv_();
    }
    return true;
}

void XiaomiBeaconBridge::stackDown_() {
    if (!stack_up_) {
        resident_ = false;
        return;
    }
    if (!resident_) {
        hardStackDown_();
        return;
    }
    if (auth_.bound == 0) {
        hardStackDown_();
        return;
    }
    /* 常驻态"拆栈"= 只关窗、不 deinit。常驻只对已绑定态生效：未绑定
     * （配对失败/解绑后）一律 hardStackDown_ 真拆，86KB 不白占。
     * 实测依据（黑匣子+分型日志）：NimBLE 拆栈
     * 重开后 FE95 服务表腐蚀（svc start 成功但 handle=0xffff；半腐蚀态窗内 panic），
     * 历次 panic 全部发生在"拆栈重开"之后。会话内只 init 一次，彻底绕开该路径；
     * 内存危机（拆窗线）、OTA、僵尸栈兜底走 hardStackDown_() 真拆。 */
    /* 关窗三件事：踢掉现存连接（旧 deinit 顺带兜底，常驻态必须自己踢）、
     * 停广播（窗间空口静默，共存让位恢复有效）、link_/session_ 在 host
     * 回调仍活跃的情况下经 linkMux 互斥整体重置 */
    if (connected_ && pServer_ && conn_handle_ != 0xFFFF) {
        pServer_->disconnect(conn_handle_);
    }
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_on_ = false;
    window_mode_ = kModeNone;
    window_until_ms_ = 0;
    conn_hold_cap_ms_ = 0;
    conn_force_tries_ = 0;
    pair_saw_conn_ = false;
    adv_len_ = 0;  /* 下窗重开时按当前 auth 态重建广播帧 */
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    portENTER_CRITICAL(&linkMux);
    link_ = LinkState{};
    session_ = 0;
    portEXIT_CRITICAL(&linkMux);
    /* 同旧拆栈路径：清登录残留，防下窗重连被 was_logged_in_ 抑制卡死 */
    miot_auth_on_disconnect(&auth_);
    miot_device_session_reset(&dev_);
    if (auth_.bound != 0) {
        next_telemetry_ms_ = millis() + kTelemetryPeriodMs;
    }
}

void XiaomiBeaconBridge::forceStackDown() {
    /* deinit 在 async_tcp 上下文执行与 loop 的 pServer_/adv 触碰是跨任务竞态
     * （50ms 盲等不是同步点）：这里只立牌+请求，真拆由 update() 顶部在 loop
     * 任务里执行——所有 BLE 对象触碰点归同一任务串行 */
    ota_halt_ms_ = millis();
    ota_halt_ = true;
    teardown_req_ = true;
}

void XiaomiBeaconBridge::otaHaltRelease() {
    ota_halt_ = false;
    teardown_req_ = false;
    ota_halt_ms_ = 0;
}

void XiaomiBeaconBridge::hardStackDown_() {
    resident_ = false;
    if (!stack_up_ || teardown_.exchange(true)) {
        return;
    }
    /* 先清 stack_up_/window_mode_ 再执行拆栈：loop 的窗满裁决、空闲断开、广播
     * 兜底与 windowActive() 调度闸立即看到栈已下，不会在 50ms 排空与 deinit 级联
     * 删除期间并发触碰 pServer_/adv 对象（OTA 从 async_tcp 任务进来时尤其关键）；
     * exchange 挡住内存危机线经 loop 的重入，杜绝双 deinit */
    stack_up_ = false;
    window_mode_ = kModeNone;
    window_until_ms_ = 0;
    conn_hold_cap_ms_ = 0;
    CrashRing::push(CrashRing::TAG_BLE_DOWN);  /* 拆栈发起：与 BLE_DOWN_OK 夹出的区间 = deinit 执行中 */
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    /* 排空在途 host 事件再释放对象：两次 panic 现场都在窗满拆栈时刻，怀疑
     * adv/host 事件与 deinit 竞态（deinit 后会等 nimble_port_stop，但 stop 之前
     * 的窗口期事件仍可能引用即将级联删除的 GATT 对象） */
    vTaskDelay(pdMS_TO_TICKS(50));
    BLEDevice::deinit(false);
    pServer_ = nullptr;
    c0001_ = nullptr;
    c0010_ = nullptr;
    c0019_ = nullptr;
    c001a_ = nullptr;
    c001b_ = nullptr;
    c0013_ = nullptr;
    c0014_ = nullptr;
    spec_rx_char_ = nullptr;
    adv_on_ = false;
    adv_len_ = 0;
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    link_ = LinkState{};
    session_ = 0;
    diag_int_post_down_ = (int32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    CrashRing::push(CrashRing::TAG_BLE_DOWN_OK);
    if (auth_.bound != 0) {
        next_telemetry_ms_ = millis() + kTelemetryPeriodMs;
    }
    /* 拆栈后 auth 可能残留登录态而连接已强制回收：复位会话，
     * 防下窗 GATT 重连被 was_logged_in_ 抑制逻辑卡死（审查重要-1） */
    miot_auth_on_disconnect(&auth_);
    miot_device_session_reset(&dev_);
    teardown_ = false;
}

bool XiaomiBeaconBridge::buildGatt_() {
    pServer_ = BLEDevice::createServer();
    if (pServer_ == nullptr) {
        DBG.println(F("MiBeacon: BLE server create failed"));
        return false;
    }
    pServer_->setCallbacks(this);
    pServer_->advertiseOnDisconnect(false);

    BLEService* svc = pServer_->createService(BLEUUID((uint16_t)0xFE95), 0);
    if (svc == nullptr) {
        DBG.println(F("MiBeacon: FE95 service create failed"));
        return false;
    }
    const uint32_t rwNotify = BLECharacteristic::PROPERTY_WRITE |
                              BLECharacteristic::PROPERTY_WRITE_NR |
                              BLECharacteristic::PROPERTY_NOTIFY;
    const uint32_t rwn = BLECharacteristic::PROPERTY_READ |
                         BLECharacteristic::PROPERTY_WRITE |
                         BLECharacteristic::PROPERTY_WRITE_NR |
                         BLECharacteristic::PROPERTY_NOTIFY;

    auto add = [svc](uint16_t uuid, uint32_t properties) -> BLECharacteristic* {
        auto* chr = new (std::nothrow) BLECharacteristic(BLEUUID(uuid), properties);
        if (!chr) return nullptr;
        svc->addCharacteristic(chr);
        if (properties & BLECharacteristic::PROPERTY_NOTIFY) {
            auto* descriptor = new (std::nothrow) BLE2902();
            if (!descriptor) return nullptr;
            chr->addDescriptor(descriptor);
        }
        return chr;
    };
    auto bind = [this, &add](BLECharacteristic*& chr, uint16_t uuid, uint32_t properties) {
        chr = add(uuid, properties);
        if (!chr) return false;
        chr->setCallbacks(this);
        return true;
    };

    if (!bind(c0001_, 0x0001, rwn)) { DBG.println(F("MiBeacon: gatt chr build fail")); return false; }
    BLECharacteristic* c0002 = add(0x0002, BLECharacteristic::PROPERTY_READ);
    if (!c0002) { DBG.println(F("MiBeacon: gatt chr build fail")); return false; }
    const uint8_t pid_le[2] = { (uint8_t)(kPid & 0xFF), (uint8_t)(kPid >> 8) };
    c0002->setValue(pid_le, 2);

    BLECharacteristic* c0004 = add(0x0004, BLECharacteristic::PROPERTY_READ);
    if (!c0004) return false;
    c0004->setValue(String("9.9.9_9999"));

    if (!bind(c0010_, 0x0010, rwNotify) ||
        !bind(c0013_, 0x0013, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE |
                              BLECharacteristic::PROPERTY_WRITE_NR) ||
        !bind(c0014_, 0x0014, BLECharacteristic::PROPERTY_READ)) {
        DBG.println(F("MiBeacon: gatt chr build fail"));
        return false;
    }

    const uint8_t zero = 0;
    for (uint16_t uuid = 0x0016; uuid <= 0x0018; ++uuid) {
        auto* chr = add(uuid, rwn);
        if (!chr) { DBG.println(F("MiBeacon: gatt chr build fail")); return false; }
        chr->setValue(&zero, 1);
    }
    if (!bind(c0019_, 0x0019, rwNotify) || !bind(c001a_, 0x001A, rwNotify) ||
        !bind(c001b_, 0x001B, rwNotify)) {
        DBG.println(F("MiBeacon: gatt chr build fail"));
        return false;
    }

    if (!svc->start()) {
        DBG.println(F("MiBeacon: gatt svc start fail"));
        return false;
    }
    pServer_->start();
    /* 不校验 svc handle：NimBLE 路径 BLEService::m_handle 无人回填（setHandle 仅
     * Bluedroid 事件回调调用），动态服务注册的句柄查回存在时序抖动（实测首次
     * init 会误报 0xffff 而服务实际可用）。svc->start() 返回 false 才是真失败；
     * 重入腐蚀场景已由常驻栈整体绕开 */
    if (!pServer_->isStarted()) {
        DBG.println(F("MiBeacon: gatt server start check fail"));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 广播帧与广播包
// ---------------------------------------------------------------------------

int XiaomiBeaconBridge::buildFrame_(uint8_t slot) {
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = kPid;
    memcpy(cfg.mac_air, mac_air_, 6);

    if (auth_.bound == 0) {
        int fl = miot_beacon_frame_hello(&cfg, hello_fcnt_++, 2, frame_, sizeof(frame_));
        if (fl < 0) {
            frame_len_ = 0;
            return fl;
        }
        frame_[1] = 0x2A;
        frame_len_ = (uint8_t)fl;
        return fl;
    }

    memcpy(cfg.beacon_key, auth_.id.bind_key, 16);

    uint8_t objs[16];
    size_t n = 0;
    if (event_obj_ != 0) {
        /* 无参事件也带 1B=1 载荷（与上游 ks2_adv / MiBeacon 按键规范一致） */
        n = miot_beacon_obj_u8(objs, event_obj_, 1);
    } else {
        switch (slot) {
            case 0:
                n = miot_beacon_obj_f32(objs, kObjTemp, v_temp_);
                break;
            case 1:
                n = miot_beacon_obj_u8(objs, kObjHum, v_hum_);
                break;
            default:
                n = miot_beacon_obj_u8(objs, kObjBatt, v_batt_);
                break;
        }
    }

    if (next_fcnt_ == fcnt_reserved_until_ && !reserveFcnt_()) {
        frame_len_ = 0;
        return -1;
    }
    uint32_t counter = next_fcnt_++;
    int fl = miot_beacon_frame_v5_nomac(&cfg, counter, objs, n, frame_, sizeof(frame_));
    if (fl < 0) {
        DBG.printf_P(PSTR("MiBeacon: frame build failed rc=%d\n"), fl);
        frame_len_ = 0;
        return fl;
    }
    if (window_mode_ == kModePair) {
        frame_[1] = 0x5B;
    }
    frame_len_ = (uint8_t)fl;
    return fl;
}

bool XiaomiBeaconBridge::advSlotValid_(int i) const {
    switch (i) {
        case 0: return !std::isnan(v_temp_);
        case 1: return has_humidity_;
        default: return true;
    }
}

int XiaomiBeaconBridge::pickAdvSlot_(uint32_t now) {
    int slot = -1;
    uint32_t oldest = 0;
    for (int i = 0; i < 3; i++) {
        if (!advSlotValid_(i)) {
            continue;
        }
        uint32_t age = now - adv_last_ms_[i];
        if (slot < 0 || age > oldest) {
            slot = i;
            oldest = age;
        }
    }
    return slot;
}

void XiaomiBeaconBridge::applyAdv_() {
    if (frame_len_ < 5 || frame_len_ > sizeof(adv_payload_) - 11) {
        return;
    }

    adv_len_ = 0;
    adv_payload_[adv_len_++] = 0x02;
    adv_payload_[adv_len_++] = 0x01;
    adv_payload_[adv_len_++] = 0x06;
    adv_payload_[adv_len_++] = 0x03;   /* 完整 16bit UUID 列表（对齐上游 uuids16_is_complete） */
    adv_payload_[adv_len_++] = 0x03;
    adv_payload_[adv_len_++] = 0x95;
    adv_payload_[adv_len_++] = 0xFE;
    adv_payload_[adv_len_++] = frame_len_ + 3;
    adv_payload_[adv_len_++] = 0x16;
    adv_payload_[adv_len_++] = 0x95;
    adv_payload_[adv_len_++] = 0xFE;
    memcpy(adv_payload_ + adv_len_, frame_, frame_len_);
    adv_len_ += frame_len_;

    uint8_t mfr[14];
    size_t m = 0;
    mfr[m++] = 0x8F;
    mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t)(auth_.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t)(kPid & 0xFF);
    mfr[m++] = (uint8_t)(kPid >> 8);
    mfr[m++] = frame_[4];
    for (int i = 0; i < 6; i++) {
        mfr[m++] = mac_air_[i];
    }
    mfr[m++] = 0x08;

    constexpr size_t name_len = sizeof(kName) - 1;
    static_assert(name_len + sizeof(mfr) + 4 <= sizeof(rsp_payload_));
    rsp_len_ = 0;
    rsp_payload_[rsp_len_++] = (uint8_t)(name_len + 1);
    rsp_payload_[rsp_len_++] = 0x09;
    memcpy(rsp_payload_ + rsp_len_, kName, name_len);
    rsp_len_ += (uint8_t)name_len;
    rsp_payload_[rsp_len_++] = (uint8_t)(m + 1);
    rsp_payload_[rsp_len_++] = 0xFF;
    memcpy(rsp_payload_ + rsp_len_, mfr, m);
    rsp_len_ += (uint8_t)m;

    startAdv_();
}

void XiaomiBeaconBridge::startAdv_() {
    if (!stack_up_ || adv_len_ == 0) {
        return;
    }
    adv_retry_ms_ = millis();
    adv_on_ = false;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    int rc = ble_gap_adv_set_data(adv_payload_, adv_len_);
    if (rc == 0) rc = ble_gap_adv_rsp_set_data(rsp_payload_, rsp_len_);
    if (rc != 0) {
        last_adv_rc_ = rc;
        adv_fail_count_++;
        DBG.printf_P(PSTR("MiBeacon: adv data setup rc=%d\n"), rc);
        return;
    }

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    const bool hasConnection = linkSnapshot_().handle != 0xffff;
    params.conn_mode = hasConnection ? BLE_GAP_CONN_MODE_NON : BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* WiFi/BLE 共存实测（A/B 于本机）：广播事件抢占共存时隙，大 HTTP 响应吞吐
     * 从 370KB/s 崩到 0.58KB/s。上游是 BLE-only 设备，其参数不能直接搬到
     * WiFi+BLE 同屏场景。未连接态降载手段（共存偏置在本工具链是空壳，见 begin()）：
     *   1) 只在 38 信道广播（channel_map 0x02）：网关/手机三信道轮扫照样发现，
     *      BLE 空口占用降为 1/3；
     *   2) 稳态放宽：未绑定/唤醒窗 200-350ms、已绑定 1s；
     *   3) 快档 30-50ms 只留给 2.5s 事件窗。 */
    if (hasConnection) {
        /* 连接存续期（-28 主刀点）：App 直连后盯广播确认配对态，切 NON 续播。
         * 上游同款快档 100-200ms + 37/38/39 全信道；此形态只在配对会话数秒内
         * 存在，共存代价可接受，配对成功优先。 */
        params.itvl_min = 160;
        params.itvl_max = 320;
        params.channel_map = 0x07;
    } else if (event_obj_ != 0) {
        params.itvl_min = 48;
        params.itvl_max = 80;
        params.channel_map = 0x02;  /* 仅 38 信道 */
    } else if (auth_.bound) {
        params.itvl_min = 1600;
        params.itvl_max = 1600;
        params.channel_map = 0x07;
    } else {
        /* 配对窗（含未绑定）：手机要扫到并连上，用中档 */
        params.itvl_min = 320;
        params.itvl_max = 560;
        params.channel_map = 0x02;  /* 仅 38 信道 */
    }

    adv_rebuild_count_++;
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER,
                               &params, &XiaomiBeaconBridge::gapEventCb_, this);
    last_adv_rc_ = rc;
    if (rc != 0) {
        adv_fail_count_++;
    }
    adv_on_ = (rc == 0);
    if (adv_on_ && event_obj_ && event_pending_) {
        event_pending_ = false;
        event_until_ms_ = millis() + kEventRepeatMs;
        if ((int32_t)(event_until_ms_ - window_until_ms_) > 0) window_until_ms_ = event_until_ms_;
    }
    if (!adv_on_) {
        DBG.printf_P(PSTR("MiBeacon: adv start rc=%d\n"), rc);
    }
}

int XiaomiBeaconBridge::gapEventCb_(struct ble_gap_event* event, void* arg) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(arg);
    if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status != 0) {
        self->onDisconnect(self->pServer_, nullptr);
        return 0;
    }
    if (event->type == BLE_GAP_EVENT_DISCONNECT) {
        uint8_t r = (uint8_t)event->disconnect.reason;   /* 0x13=对端主动断 */
        self->trace_('X', event->disconnect.conn.conn_handle, &r, 1);
    }
    /* 用裸 ble_gap_adv_start 起广播时，GAP 事件只投递到本回调；必须转发 BLEServer，
     * 否则 onConnect/onSubscribe/onMtuChanged、peer 计数、subscribedVec 全部失效
     * （v1.4~1.5.1 米家认证 -55 根因：Notify 全被 core 以"无订阅者"丢弃）。 */
    if (self->pServer_ != nullptr) {
        BLEServer::handleGATTServerEvent(event, self->pServer_);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// GATT 回调（NimBLE host 任务上下文，只做入队/置标志）
// ---------------------------------------------------------------------------

void XiaomiBeaconBridge::onConnect(BLEServer* pServer, ble_gap_conn_desc* desc) {
    (void)pServer;
    if (!desc) return;
    portENTER_CRITICAL(&linkMux);
    link_ = LinkState{link_.session + 1, desc->conn_handle};
    portEXIT_CRITICAL(&linkMux);
}

void XiaomiBeaconBridge::onDisconnect(BLEServer* pServer, ble_gap_conn_desc* desc) {
    (void)pServer;
    portENTER_CRITICAL(&linkMux);
    if (link_.handle == (desc ? desc->conn_handle : 0xffff)) {
        link_ = LinkState{link_.session + 1};
    }
    portEXIT_CRITICAL(&linkMux);
}

XiaomiBeaconBridge::LinkState XiaomiBeaconBridge::linkSnapshot_() const {
    portENTER_CRITICAL(&linkMux);
    const LinkState snapshot = link_;
    portEXIT_CRITICAL(&linkMux);
    return snapshot;
}

void XiaomiBeaconBridge::handleConnEvent_() {
    const LinkState link = linkSnapshot_();
    if (session_ == link.session) return;
    if (connected_) {
        uint8_t tail = __atomic_load_n(&rx_tail_, __ATOMIC_RELAXED);
        const uint8_t head = __atomic_load_n(&rx_head_, __ATOMIC_ACQUIRE);
        while (tail != head && rx_ring_[tail].session == session_) {
            const RxEvent& ev = rx_ring_[tail];
            onGattWrite_(ev.chr, ev.data, ev.len);
            tail = (uint8_t)((tail + 1) % kRxSlots);
            __atomic_store_n(&rx_tail_, tail, __ATOMIC_RELEASE);
        }
        if (auth_.reg_waiting && auth_.state == MIOT_AUTH_ST_REG_CERT && !auth_.ag_expect) {
            miot_auth_poll(&auth_, millis());
            if (auth_.reg_waiting) return;
        }
    }
    session_ = link.session;
    if (connected_ || link.handle == 0xffff) {
        trace_('D', conn_handle_, nullptr, 0);
        miot_auth_on_disconnect(&auth_);
        miot_device_session_reset(&dev_);
        resetConnectionState_();
    }
    if (link.handle == 0xffff) {
        if (buildFrame_(adv_idx_) >= 0) {
            applyAdv_();
        }
    } else {
        conn_handle_ = link.handle;
        connected_ = true;
        conn_hold_cap_ms_ = 0;  /* 新连接重新计满 hold 宽限，避免强断抖动循环 */
        conn_force_tries_ = 0;
        pair_saw_conn_ = true;  /* 绑定尝试信号：窗满时一次性续命依据 */
        trace_('C', conn_handle_, nullptr, 0);
        __atomic_store_n(&last_inbound_ms_, (uint32_t)millis(), __ATOMIC_RELAXED);
        /* -28 修复主刀：可连接广播被控制器自动停掉，KS2BB"确认配对"档案要求
         * 直连后 1~2s 内广播仍在（形态可切 NON）。立刻以当前帧续播非连接广播，
         * 对齐上游 ks2_adv CONNECT→adv_refresh()。断开时 ev&2 分支换回可连接。 */
        startAdv_();
    }
}

void XiaomiBeaconBridge::onMtuChanged(BLEServer* pServer, ble_gap_conn_desc* desc, uint16_t mtu) {
    (void)pServer;
    if (!desc) return;
    portENTER_CRITICAL(&linkMux);
    const bool current = desc->conn_handle == link_.handle;
    if (current) link_.mtu = mtu;
    portEXIT_CRITICAL(&linkMux);
    if (current) {
        trace_('M', mtu, nullptr, 0);
    }
}

void XiaomiBeaconBridge::onWrite(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc) {
    const LinkState link = linkSnapshot_();
    if (!desc || link.handle == 0xffff || desc->conn_handle != link.handle) return;
    uint16_t chr = 0;
    if (pCharacteristic == c0010_) chr = 0x0010;
    else if (pCharacteristic == c0019_) chr = 0x0019;
    else if (pCharacteristic == c001a_) chr = 0x001A;
    else if (pCharacteristic == c001b_) chr = 0x001B;
    else if (pCharacteristic == c0013_) chr = 0x0013;
    else return;

    const size_t len = pCharacteristic->getLength();
    if (!len || len > kRxDatumMax) {
        trace_('Q', chr, nullptr, 0);
        return;
    }
    const uint8_t head = __atomic_load_n(&rx_head_, __ATOMIC_RELAXED);
    const uint8_t next = (uint8_t)((head + 1) % kRxSlots);
    if (next == __atomic_load_n(&rx_tail_, __ATOMIC_ACQUIRE)) {
        trace_('Q', chr, nullptr, 0);
        DBG.println(F("MiBeacon: RX ring full, event dropped"));
        return;
    }
    const uint8_t* value = pCharacteristic->getData();
    if (!value) {
        trace_('Q', chr, nullptr, 0);
        return;
    }
    __atomic_store_n(&last_inbound_ms_, (uint32_t)millis(), __ATOMIC_RELAXED);
    RxEvent& ev = rx_ring_[head];
    ev.session = link.session;
    ev.chr = chr;
    ev.len = len;
    memcpy(ev.data, value, len);
    trace_('W', chr, ev.data, (uint8_t)ev.len);
    __atomic_store_n(&rx_head_, next, __ATOMIC_RELEASE);
}

void XiaomiBeaconBridge::onRead(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc) {
    (void)desc;
    if (pCharacteristic == c0001_) {
        /* token(12B)：绑定后 App 重连核对身份（上游 gatt_miot READ 0x0001 同款） */
        if (auth_.bound) {
            pCharacteristic->setValue(auth_.id.token, sizeof(auth_.id.token));
        } else {
            static const uint8_t ff12[12] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
                                             0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
            pCharacteristic->setValue(ff12, sizeof(ff12));
        }
        return;
    }
    if (pCharacteristic == c0013_) {
        size_t off = 0;
        size_t end = sizeof(auth_.id.did);
        while (off < end && auth_.id.did[off] == 0x00) off++;
        while (end > off && auth_.id.did[end - 1] == 0x00) end--;
        if (end > off) {
            pCharacteristic->setValue(auth_.id.did + off, end - off);
        } else {
            static const uint8_t zero20[20] = {0};
            pCharacteristic->setValue(zero20, sizeof(zero20));
        }
    } else if (pCharacteristic == c0014_) {
        if (auth_.bound) {
            pCharacteristic->setValue(auth_.id.bind_key, sizeof(auth_.id.bind_key));
        } else {
            static const uint8_t zero16[16] = {0};
            pCharacteristic->setValue(zero16, sizeof(zero16));
        }
    }
}

uint16_t XiaomiBeaconBridge::channel_(BLECharacteristic* c) const {
    if (!c) return 0;
    return c == c0010_ ? 0x0010 : c == c0019_ ? 0x0019 :
           c == c001a_ ? 0x001A : c == c001b_ ? 0x001B : 0;
}

void XiaomiBeaconBridge::onSubscribe(BLECharacteristic* pCharacteristic, ble_gap_conn_desc* desc, uint16_t subValue) {
    const uint16_t cid = channel_(pCharacteristic);
    if (!desc || !cid) return;
    const bool en = (subValue & 1) != 0;
    const uint32_t bit = 1u << cid;
    portENTER_CRITICAL(&linkMux);
    const bool current = link_.handle == desc->conn_handle;
    if (current) {
        if (en) link_.subscriptions |= bit;
        else link_.subscriptions &= ~bit;
    }
    portEXIT_CRITICAL(&linkMux);
    if (current) {
        trace_('S', cid, (const uint8_t*)&subValue, 2);
    }
}

void XiaomiBeaconBridge::onStatus(BLECharacteristic* pCharacteristic,
                                  BLECharacteristicCallbacks::Status s, uint32_t code) {
    if (s == BLECharacteristicCallbacks::SUCCESS_NOTIFY ||
        s == BLECharacteristicCallbacks::SUCCESS_INDICATE) {
        return;
    }
    const uint16_t cid = channel_(pCharacteristic);
    uint8_t b[5];
    b[0] = (uint8_t)s;
    b[1] = (uint8_t)(code >> 24);
    b[2] = (uint8_t)(code >> 16);
    b[3] = (uint8_t)(code >> 8);
    b[4] = (uint8_t)code;
    trace_('F', cid, b, sizeof(b));
}

void XiaomiBeaconBridge::trace_(char ev, uint16_t chr, const uint8_t* data, uint8_t len) {
    TraceEvent e{};
    e.t = millis();
    e.chr = chr;
    e.ev = ev;
    if (data && len) {
        e.len = len > sizeof(e.b) ? sizeof(e.b) : len;
        memcpy(e.b, data, e.len);
    }
    portENTER_CRITICAL(&traceMux);
    trace_ring_[trace_head_] = e;
    trace_head_ = (uint8_t)((trace_head_ + 1) % kTraceSlots);
    portEXIT_CRITICAL(&traceMux);
}

uint16_t XiaomiBeaconBridge::authTraceJson(char* buf, uint16_t cap) const {
    if (buf == nullptr || cap < 16) {
        return 0;
    }
    uint16_t n = 0;
    portENTER_CRITICAL(&traceMux);
    const uint8_t oldest = trace_head_;
    portEXIT_CRITICAL(&traceMux);
    n += (uint16_t)snprintf_P(buf + n, (size_t)(cap - n), PSTR("["));
    for (uint8_t i = 0; i < kTraceSlots; i++) {
        portENTER_CRITICAL(&traceMux);
        const TraceEvent e = trace_ring_[(oldest + i) % kTraceSlots];
        portEXIT_CRITICAL(&traceMux);
        if (e.ev == 0) {
            continue;
        }
        if (n + 68 > cap) {
            break;
        }
        n += (uint16_t)snprintf_P(buf + n, (size_t)(cap - n),
                                  PSTR("%s{\"t\":%lu,\"e\":\"%c\",\"c\":\"%04X\",\"d\":\""),
                                  (n > 1) ? "," : "", (unsigned long)e.t, e.ev, (unsigned)e.chr);
        for (uint8_t k = 0; k < e.len; k++) {
            n += (uint16_t)snprintf_P(buf + n, (size_t)(cap - n), PSTR("%02X"), e.b[k]);
        }
        n += (uint16_t)snprintf_P(buf + n, (size_t)(cap - n), PSTR("\"}"));
    }
    n += (uint16_t)snprintf_P(buf + n, (size_t)(cap - n), PSTR("]"));
    return n;
}

/* miot_auth 协议日志：逐字节环形追加（loopTask 上下文，纯内存） */
void XiaomiBeaconBridge::portLog_(void* user, const char* line) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    /* R17：单行 ≥ 环容量会把环整体冲掉且 alog_w_ 错位（显示错乱且无痕迹），
     * 改为放弃原文、写固定短标记 */
    const char* p = (strlen(line) >= kAlogCap) ? "<log line too long, dropped>" : line;
    portENTER_CRITICAL(&traceMux);
    while (*p != '\0') {
        self->alog_ring_[self->alog_w_++] = *p++;
        if (self->alog_w_ >= kAlogCap) {
            self->alog_w_ = 0;
            self->alog_wrapped_ = true;
        }
    }
    self->alog_ring_[self->alog_w_++] = '\n';
    if (self->alog_w_ >= kAlogCap) {
        self->alog_w_ = 0;
        self->alog_wrapped_ = true;
    }
    portEXIT_CRITICAL(&traceMux);
}

uint16_t XiaomiBeaconBridge::authLogDump(char* buf, uint16_t cap) const {
    if (buf == nullptr || cap < 8) {
        return 0;
    }
    uint16_t n = 0;
    portENTER_CRITICAL(&traceMux);
    const uint16_t start = alog_wrapped_ ? alog_w_ : 0;
    const uint16_t len = alog_wrapped_ ? kAlogCap : alog_w_;
    for (uint16_t i = 0; i < len && n + 1 < cap; i++) {
        buf[n++] = alog_ring_[(start + i) % kAlogCap];
    }
    portEXIT_CRITICAL(&traceMux);
    buf[n] = '\0';
    return n;
}

void XiaomiBeaconBridge::resetConnectionState_() {
    connected_ = false;
    conn_handle_ = 0xFFFF;
    spec_rx_char_ = nullptr;
    was_logged_in_ = false;
    version_sent_ = false;
}

void XiaomiBeaconBridge::drainRxRing_() {
    uint8_t tail = __atomic_load_n(&rx_tail_, __ATOMIC_RELAXED);
    const uint8_t head = __atomic_load_n(&rx_head_, __ATOMIC_ACQUIRE);
    while (tail != head) {
        const RxEvent& ev = rx_ring_[tail];
        if (linkSnapshot_().session != session_) break;
        if (connected_ && ev.session == session_) onGattWrite_(ev.chr, ev.data, ev.len);
        tail = (uint8_t)((tail + 1) % kRxSlots);
        __atomic_store_n(&rx_tail_, tail, __ATOMIC_RELEASE);
        if ((auth_.logged_in != 0) != was_logged_in_) break;
    }
}

// ---------------------------------------------------------------------------
// 协议入口
// ---------------------------------------------------------------------------

bool XiaomiBeaconBridge::isAuthCmd_(const uint8_t* d, size_t len) const {
    if (len == 1 && d[0] == 0xA4) return true;
    if (len != 4) return false;
    if (d[1] || d[2] || d[3]) return false;
    /* 0x15 = App「索要公钥」命令（0x0010 上的 4B [15 00 00 00]）：必须进认证
     * 状态机，否则被当噪声喂给 miot_device_on_rx 丢弃（-32 现场正是丢弃后
     * App 等不到公钥、判定式放弃） */
    return d[0] == 0x24 || d[0] == 0x13 || d[0] == 0x15 || (d[0] & 0x7F) == 0x22;
}

void XiaomiBeaconBridge::onGattWrite_(uint16_t chr, const uint8_t* data, size_t len) {
    switch (chr) {
        case 0x0013:
            if (len >= 4 && len <= sizeof(auth_.id.did)) {
                miot_auth_set_did(&auth_, data, len);
            }
            break;
        case 0x0010:
            if (isAuthCmd_(data, len)) {
                miot_auth_on_0010(&auth_, data, len);
            } else {
                spec_rx_char_ = c0010_;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x0019:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = c0019_;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x001A:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = c001a_;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x001B:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = c001b_;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// 周期任务
// ---------------------------------------------------------------------------

void XiaomiBeaconBridge::update(const System_Global_State& state) {
    if (!started_) {
        return;
    }
    uint32_t now = millis();

    if (teardown_req_.exchange(false)) {
        hardStackDown_();  /* OTA 拆栈在此执行（见 forceStackDown 注释） */
    }
    if (ota_halt_.load(std::memory_order_relaxed) &&
        (uint32_t)(millis() - ota_halt_ms_) >= 120000u) {
        otaHaltRelease();  /* 成功 OTA 3s 内必重启；2 分钟仍在牌上=上传中止且无回调，恢复 BLE 功能 */
    }

    /* 数值采样与事件边沿监测与栈解耦：拆栈期间照跑 */
    if (now - last_val_ms_ >= 3000) {
        last_val_ms_ = now;
        float temp = state.bms.temperature;
        if (std::isfinite(temp)) {
            v_temp_ = temp;
        }
        float soc = state.bms.soc;
        if (std::isfinite(soc)) {
            uint8_t hum = (uint8_t)(soc < 0 ? 0 : (soc > 100 ? 100 : soc));
            v_hum_ = hum;
            has_humidity_ = true;
        }
        float soh = state.bms.soh;
        if (std::isfinite(soh)) {
            v_batt_ = (uint8_t)(soh < 0 ? 0 : (soh > 100 ? 100 : soh));
        }
    }

    /* 开窗请求先消费（web 任务置位）；随后边沿检测：fireEvent_ 可在拆栈态直接开事件窗 */
    if (__atomic_exchange_n(&unbind_req_, 0u, __ATOMIC_ACQUIRE)) processUnbind_();
    now = millis();
    if (event_obj_ && (int32_t)(now - (event_pending_ ? event_retry_until_ : event_until_ms_)) >= 0) {
        if (event_pending_ && !stack_up_ && (int32_t)(now - event_deadline_) < 0) {
            /* 起栈被拒且事件一帧未发：保留在队，由 !stack_up_ 分支 1s 一次的
             * 起栈重试顺延补发（对齐旧潮汐版跨窗语义）；deadline 防陈旧事件长占 */
            event_retry_until_ = now + 5000;
        } else {
            event_obj_ = 0;
            event_pending_ = false;
            adv_len_ = 0;
            if (stack_up_) {
                if (ble_gap_adv_active()) ble_gap_adv_stop();
                adv_on_ = false;
                last_adv_ms_ = now;
                if (buildFrame_(adv_idx_) >= 0) applyAdv_();
            }
        }
    }
    const uint32_t requested = __atomic_exchange_n(&pair_req_dur_ms_, 0u, __ATOMIC_ACQUIRE);
    if (requested) {
        pair_retry_duration_ = requested;
        pair_retry_until_ = now + 60000;
        pair_retry_at_ = now;
    }
    if (pair_retry_duration_ && (int32_t)(now - pair_retry_at_) >= 0) {
        if ((int32_t)(now - pair_retry_until_) >= 0) {
            DBG.println(F("MiBeacon: pair request abandoned after 60s (stack unavailable)"));
            pair_retry_duration_ = 0;
        } else if (stackUp_(kModePair, pair_retry_duration_)) {
            pair_retry_duration_ = 0;
        } else {
            pair_retry_at_ = millis() + 3000;
        }
    }
    now = millis();
    checkEventEdges_(state, now);
    WorkSchedule::bleRequested = !stack_up_ && (pair_retry_duration_ || event_obj_ || queuedCount_);

    if (!stack_up_) {
        if (event_obj_) {
            if ((int32_t)(now - event_retry_at_) >= 0) {
                event_retry_at_ = now + 1000;
                stackUp_(kModeEvent, kEventRepeatMs + 5000);
            }
        } else if (!pair_retry_duration_ && auth_.bound != 0 && WorkSchedule::canStartBle(true) && (int32_t)(now - next_telemetry_ms_) >= 0) {
            if (!stackUp_(kModeTelemetry, kTelemetryWindowMs)) {
                /* 拒开退避 30s；起栈失败（GATT 分型）连败 ≥2 次后加长到 120s：
                 * 每轮失败的 init/deinit 都可能加深 NimBLE 腐蚀，快循环重试只会加速迎上 panic */
                next_telemetry_ms_ = now + (up_fail_streak_ >= 2 ? 120000 : 30000);
            }
        }
        return;
    }
    /* 常驻态遥测重开窗：栈常在，到点只刷新窗口与广播载荷（waiting/busy 时不开窗） */
    if (resident_ && window_mode_ == kModeNone && !pair_retry_duration_ && event_obj_ == 0 &&
        auth_.bound != 0 && WorkSchedule::canStartBle(true) &&
        (int32_t)(now - next_telemetry_ms_) >= 0) {
        stackUp_(kModeTelemetry, kTelemetryWindowMs);
    }

    handleConnEvent_();
    drainRxRing_();
    if (linkSnapshot_().session != session_) return;
    /* 广播兜底（上游 Q3 处方）：任何一次 adv start 失败都不允许长期留在停播态；
     * 1s 节流重试，连接期同样适用（-28 防线双保险）。仅窗内生效：常驻空闲期
     * 停播是关窗的正常结果，不是故障，不许兜底路径把窗间静默复活 */
    now = millis();
    if (window_mode_ != kModeNone && (!adv_on_ || !adv_len_) && (uint32_t)(now - adv_retry_ms_) >= 1000) {
        adv_retry_ms_ = now;
        if (adv_len_) startAdv_();
        else if (buildFrame_(adv_idx_) >= 0) applyAdv_();
    }
    if ((uint32_t)(now - last_heap_ms_) >= 1000) {
        last_heap_ms_ = now;
        uint32_t fint =
            (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        uint32_t fbig =
            (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if ((uint32_t)(now - last_heap_log_ms_) >= 30000 || fint < 8000 || fbig < 3000 ||
            fint + 2000 <= last_heap_fint_) {  /* 单次采样掉 ≥2KB = 泄漏/风暴场景，必须留行 */
            last_heap_log_ms_ = now;
            char hb[64];
            snprintf_P(hb, sizeof(hb), PSTR("heap int=%u big=%u"), fint, fbig);
            portLog_(this, hb);
        }
        last_heap_fint_ = fint;
        if (fint < kWindowKillFree || fbig < kWindowKillBig) {
            hardStackDown_();  /* 内存危机必须真拆（常驻也不例外）；重启栈后靠 why 分型自愈 */
            event_retry_at_ = millis() + 1000;
            return;
        }
    }
    now = millis();
    miot_auth_poll(&auth_, now);
    if (linkSnapshot_().session != session_) return;
    if (auth_.state != trace_last_state_) {
        trace_('A', (uint16_t)auth_.state, nullptr, 0);
        trace_last_state_ = auth_.state;
    }

    uint32_t idleLimit = auth_.logged_in ? kIdleCloseMs : kAuthIdleCloseMs;
    uint32_t inbound = __atomic_load_n(&last_inbound_ms_, __ATOMIC_RELAXED);
    const uint32_t idleNow = millis();
    if (connected_ && conn_handle_ != 0xFFFF && (uint32_t)(idleNow - inbound) >= idleLimit &&
        __atomic_compare_exchange_n(&last_inbound_ms_, &inbound, idleNow, false,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        trace_('I', conn_handle_, nullptr, 0);
        pServer_->disconnect(conn_handle_);
    }

    if ((auth_.bound != 0) != was_bound_) {
        was_bound_ = auth_.bound != 0;
        DBG.println(was_bound_ ? F("MiBeacon: *** binding succeeded, encrypted advertising ***")
                               : F("MiBeacon: *** binding cleared ***"));
        if (was_bound_) {
            adv_idx_ = advSlotValid_(0) ? 0 : 2;
            if (window_mode_ == kModePair) {
                window_mode_ = kModeTelemetry;
                window_until_ms_ = now + kBoundPairGraceMs;
            }
        }
        if (buildFrame_(adv_idx_) >= 0 && !connected_) {
            applyAdv_();
        }
    }

    if (auth_.logged_in != 0 && !was_logged_in_) {
        was_logged_in_ = true;
        miot_device_set_session_keys(&dev_, miot_auth_session_keys(&auth_));
        login_ms_ = now;
        login_push_count_ = 0;
        version_sent_ = false;
        DBG.println(F("MiBeacon: spec session established"));
    } else if (auth_.logged_in == 0) {
        if (was_logged_in_) miot_device_session_reset(&dev_);
        was_logged_in_ = false;
        version_sent_ = false;
    }

    if (auth_.logged_in != 0 && connected_) {
        if (!version_sent_ && now - login_ms_ >= 150) {
            version_sent_ = true;
            miot_device_send_version_reply(&dev_, dev_.tid++);
        }
        if (login_push_count_ < 3) {
            uint32_t wait = login_push_count_ == 0 ? 400 : (login_push_count_ == 1 ? 1500 : 3000);
            if (now - login_ms_ >= wait) {
                pushAllProps_(now);
                login_push_count_++;
            }
        } else if (now - last_props_ms_ >= kReportIntervalMs) {
            last_props_ms_ = now;
            pushAllProps_(now);
        }
    }

    if (linkSnapshot_().session != session_) return;
    /* 窗满裁决：未连接立即拆栈；被连接挂起延长，硬顶后强制断开。
     * window_mode_ 判据为常驻态新增：常驻空闲（无窗）时 window_until=0 恒"过期"，
     * 不加此闸每轮循环都会走关窗路径、把 next_telemetry_ms_ 反复推后永远开不了窗 */
    if (window_mode_ != kModeNone && WorkSchedule::waiting && !connected_ && !event_obj_ && window_mode_ != kModePair &&
        linkSnapshot_().handle == 0xffff && !auth_.reg_waiting) {
        if (!ble_gap_adv_active() || ble_gap_adv_stop() == 0) {
            adv_on_ = false;
            if (linkSnapshot_().session == session_ && pServer_ && !pServer_->getConnectedCount()) {
                stackDown_();
                return;
            }
        }
    }
    if (window_mode_ != kModeNone && (int32_t)(now - window_until_ms_) >= 0) {
        if (!connected_ || pServer_ == nullptr) {
            if (auth_.bound == 0 && pair_saw_conn_) {
                /* 手机认证中途断开：一次性续 60s，给 App 重连补完绑定流程留整轮 */
                pair_saw_conn_ = false;
                window_until_ms_ = now + 60000;
                DBG.println(F("MiBeacon: pairing window extended 60s (bind attempt)"));
                return;
            }
            stackDown_();
            return;
        }
        if (conn_hold_cap_ms_ == 0) {
            conn_hold_cap_ms_ = now + kConnHoldCapMs;
        } else if ((int32_t)(now - conn_hold_cap_ms_) >= 0) {
            if (++conn_force_tries_ >= 3) {
                /* disconnect 事件丢失（对端链路已死/回调未达）：不再对死句柄空拨，硬拆栈兜底 */
                DBG.println(F("MiBeacon: hold cap, disconnect event lost -> stack down"));
                hardStackDown_();
                return;
            }
            pServer_->disconnect(conn_handle_);
            conn_hold_cap_ms_ = now + 5000;
        }
    }

    if (window_mode_ == kModeNone && auth_.bound == 0) {
        /* 未绑定且无活动窗：窗间静默，配对窗生命周期不被续播路径架空
         *（绑定态窗间续播是有意行为：空口帧保持 fcnt 新鲜，开销可忽略） */
    } else if (!connected_ && auth_.bound == 0) {
        if (now - last_adv_ms_ >= 15000) {
            last_adv_ms_ = now;
            if (buildFrame_(0) >= 0) {
                applyAdv_();
            }
        }
    } else if (!connected_ && event_obj_ == 0 && now - last_adv_ms_ >= kAdvGapMs) {
        int slot = pickAdvSlot_(now);
        if (slot < 0) {
            return;
        }
        last_adv_ms_ = now;
        if (buildFrame_((uint8_t)slot) >= 0) {
            adv_last_ms_[slot] = now;
            adv_idx_ = (uint8_t)slot;
            applyAdv_();
        }
    }
}

// ---------------------------------------------------------------------------
// 上报
// ---------------------------------------------------------------------------

bool XiaomiBeaconBridge::specGet_(void* user, uint8_t siid, uint16_t piid, miot_spec_value_t* out) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    if (siid == 2 && piid == 1001) {
        if (std::isnan(self->v_temp_)) {
            return false;  /* 值未就绪：按读错误应答（App 显示 --，后续上报自愈），避免用 u8=0 冒充 float */
        }
        out->type = MIOT_TYPE_FLOAT;
        out->val.f = self->v_temp_;
        return true;
    }
    if (siid == 2 && piid == 1002) {
        if (!self->has_humidity_) {
            return false;
        }
        out->type = MIOT_TYPE_U8;
        out->val.u8 = self->v_hum_;
        return true;
    }
    if (siid == 4 && piid == 1003) {
        out->type = MIOT_TYPE_U8;
        out->val.u8 = self->v_batt_;
        return true;
    }
    /* 未知查询（siid 1 设备信息、siid 6 厂商私有等）回 u8=0，
     * 避免 App 页面初始化中断（与上游 ks2_adv 行为一致） */
    out->type = MIOT_TYPE_U8;
    out->val.u8 = 0;
    return true;
}

void XiaomiBeaconBridge::pushAllProps_(uint32_t now) {
    miot_spec_value_t pc[3];
    memset(pc, 0, sizeof(pc));
    size_t cnt = 0;
    if (!std::isnan(v_temp_)) {
        pc[cnt].siid = 2;
        pc[cnt].piid = 1001;
        pc[cnt].type = MIOT_TYPE_FLOAT;
        pc[cnt].val.f = v_temp_;
        cnt++;
    }
    if (has_humidity_) {
        pc[cnt].siid = 2;
        pc[cnt].piid = 1002;
        pc[cnt].type = MIOT_TYPE_U8;
        pc[cnt].val.u8 = v_hum_;
        cnt++;
    }
    bool wantBatt = login_push_count_ < 3 || (now - batt_push_ms_ >= kBattPushMs);
    if (wantBatt) {
        batt_push_ms_ = now;
        pc[cnt].siid = 4;
        pc[cnt].piid = 1003;
        pc[cnt].type = MIOT_TYPE_U8;
        pc[cnt].val.u8 = v_batt_;
        cnt++;
    }
    if (cnt == 0) {
        return;
    }
    miot_device_send_props_changed(&dev_, pc, cnt);
}

int XiaomiBeaconBridge::notifyChar_(BLECharacteristic* c, const uint8_t* d, size_t len) {
    const uint16_t cid = channel_(c);
    if (!cid || !d || !len) return -1;
    const LinkState link = linkSnapshot_();
    if (!connected_ || link.session != session_ || link.handle != conn_handle_ ||
        !(link.subscriptions & (1u << cid))) {
        onStatus(c, BLECharacteristicCallbacks::ERROR_NO_SUBSCRIBER, 0);
        return -1;
    }
    if (link.mtu < 3 || len > (size_t)(link.mtu - 3)) {
        DBG.printf_P(PSTR("MiBeacon: notify len %u exceeds MTU %u\n"), (unsigned)len, link.mtu);
        trace_('N', 0xFFFF, d, (uint8_t)len);
        return -1;
    }
    auto* packet = ble_hs_mbuf_from_flat(d, (uint16_t)len);
    const int rc = packet ? ble_gatts_notify_custom(link.handle, c->getHandle(), packet) : BLE_HS_ENOMEM;
    if (rc) onStatus(c, BLECharacteristicCallbacks::ERROR_GATT, rc);
    else trace_('R', cid, d, (uint8_t)len);
    if (!auth_.logged_in) {
        delay(15);
    }
    return rc == 0 ? 0 : -1;
}

BLECharacteristic* XiaomiBeaconBridge::pickSpecChar_() const {
    const LinkState link = linkSnapshot_();
    auto subscribed = [this, &link](BLECharacteristic* c) {
        return (link.subscriptions & (1u << channel_(c))) != 0;
    };
    if (subscribed(spec_rx_char_)) return spec_rx_char_;
    if (subscribed(c001a_)) return c001a_;
    if (subscribed(c0010_)) return c0010_;
    return c001a_ != nullptr ? c001a_ : c0010_;
}

int XiaomiBeaconBridge::notifySpec_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    return self->notifyChar_(self->pickSpecChar_(), d, len);
}

int XiaomiBeaconBridge::notify0010_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    return self->notifyChar_(self->c0010_, d, len);
}

int XiaomiBeaconBridge::notify0019_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    return self->notifyChar_(self->c0019_, d, len);
}

// ---------------------------------------------------------------------------
// 事件：断电→单击、恢复→双击、警告→长按（KS2 按键事件帧，可触发米家自动化）
// ---------------------------------------------------------------------------

void XiaomiBeaconBridge::fireEvent_(uint16_t obj, const char* name) {
    if (auth_.bound == 0) {
        return;
    }
    event_obj_ = obj;
    event_pending_ = true;
    event_retry_until_ = millis() + kEventRetryMs;
    event_deadline_ = millis() + 60000;
    adv_len_ = 0;
    DBG.printf_P(PSTR("MiBeacon: *** event %s obj=%04X ***\n"), name, obj);
    /* 事件自开快播窗：拆栈态就地起栈（实测 ~100-300ms），窗时长覆盖事件窗
     * 加起栈开销；窗已在场则仅延长（快播间隔由 event_obj_ 驱动，与模式无关） */
    const bool already_up = stack_up_;
    event_retry_at_ = millis() + 1000;
    if (!stackUp_(kModeEvent, kEventRepeatMs + 5000)) return;
    if (already_up) {
        /* 连接中广播已被控制器停掉：这里以不可连接模式把事件帧发出去，
         * 否则手机 GATT 横跨事件窗时事件一帧都发不出 */
        if (buildFrame_(adv_idx_) >= 0) {
            applyAdv_();
        }
    }
}

void XiaomiBeaconBridge::checkEventEdges_(const System_Global_State& state, uint32_t now) {
    bool ac = state.power.ac_present;
    bool warn = (state.overall_status != 0);
    if (!edges_inited_) {
        /* 开机基线：首个采样只记录状态，不发事件 */
        edges_inited_ = true;
        prev_ac_present_ = ac;
        prev_warned_ = warn;
        return;
    }
    if (auth_.bound && prev_ac_present_ != ac && queuedCount_ < 8 &&
        (!last_event_ms_ || now - last_event_ms_ >= 500)) {
        last_event_ms_ = now;
        queuedEvents_[queuedCount_++] = ac ? kObjDouble : kObjClick;
        prev_ac_present_ = ac;
    }
    if (auth_.bound && warn && !prev_warned_ && queuedCount_ < 7 && now - last_warn_event_ms_ >= 5000) {
        last_warn_event_ms_ = now;
        queuedEvents_[queuedCount_++] = kObjHold;
        prev_warned_ = true;
    }
    if (!warn) prev_warned_ = false;
    if (!auth_.bound) {
        prev_ac_present_ = ac;
        prev_warned_ = warn;
    }
    if (!event_obj_ && queuedCount_ && !WorkSchedule::busy()) {
        const auto obj = queuedEvents_[0];
        --queuedCount_;
        memmove(queuedEvents_, queuedEvents_ + 1, queuedCount_ * sizeof(uint16_t));
        fireEvent_(obj, obj == kObjClick ? "POWER_LOSS" : obj == kObjDouble ? "POWER_RESTORE" : "WARNING");
    }
}

// ---------------------------------------------------------------------------
// 唤醒直连 / 重新配对
// ---------------------------------------------------------------------------

void XiaomiBeaconBridge::requestPairWindow(uint32_t duration_ms) {
    __atomic_store_n(&pair_req_dur_ms_, duration_ms ? duration_ms : kPairWindowMs, __ATOMIC_RELEASE);
}

uint32_t XiaomiBeaconBridge::windowLeftS() const {
    if (!stack_up_) {
        return 0;
    }
    int32_t left = (int32_t)(window_until_ms_ - millis());
    return left > 0 ? (uint32_t)(left / 1000) : 0;
}

void XiaomiBeaconBridge::unbindLive() {
    __atomic_store_n(&unbind_req_, 1u, __ATOMIC_RELEASE);
}

void XiaomiBeaconBridge::processUnbind_() {
    DBG.println(F("MiBeacon: unbind requested"));
    if (!clearIdentityKey()) {
        DBG.println(F("MiBeacon: could not clear binding identity, unbind aborted"));
        return;
    }
    memset(&auth_.id, 0, sizeof(auth_.id));
    auth_.id.pid = kPid;
    memcpy(auth_.id.mac, mac_air_, 6);
    auth_.bound = 0;
    auth_.logged_in = 0;
    if (stack_up_) {
        stackDown_();
    } else {
        miot_auth_on_disconnect(&auth_);
        miot_device_session_reset(&dev_);
    }
    resetConnectionState_();
    was_bound_ = false;
    queuedCount_ = 0;
    event_obj_ = 0;
    event_pending_ = false;
    hello_fcnt_ = 1;
    last_adv_ms_ = 0;  /* 让轮播路径即刻改发 hello 帧，不留旧绑定帧 */
    /* 解绑即刻重新可发现：loopTask 上下文里开配对窗并切 hello 帧 */
    requestPairWindow(kPairWindowMs);
}

// ---------------------------------------------------------------------------
// port 回调
// ---------------------------------------------------------------------------

uint32_t XiaomiBeaconBridge::portTimeNow_(void* user) {
    (void)user;
    return millis();
}

int XiaomiBeaconBridge::portRandom_(void* user, uint8_t* out, size_t len) {
    (void)user;
    esp_fill_random(out, len);
    return 0;
}

void XiaomiBeaconBridge::portLog_(void* user, int level, const char* tag, const char* fmt, ...) {
    (void)level;
    char line[224];
    int n = snprintf_P(line, sizeof(line), PSTR("%s: "), tag);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
    va_end(ap);
    static_cast<XiaomiBeaconBridge*>(user)->portLog_(user, line);
}
