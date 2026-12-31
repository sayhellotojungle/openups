#include "XiaomiBeaconBridge.h"
#include "debug.h"
#include "runtime.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <atomic>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <esp_mac.h>
#include <esp_random.h>

#include <esp_bt.h>
#include <esp_heap_caps.h>
#include "service_memory.h"

#include <nvs.h>
#include <nvs_flash.h>
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs_mbuf.h"

#include "miot_beacon.h"
#include "miot_spec.h"

extern "C" void miot_port_esp32_crypto_init(void);

XiaomiBeaconBridge* g_xiaomi_beacon = nullptr;
static portMUX_TYPE traceMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE linkMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE sampleMux = portMUX_INITIALIZER_UNLOCKED;

namespace {
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr size_t kWorkerStack = 8192;
// 开窗闸门演变：原固件历史值约 123.7 KiB、后降到 96 KiB（BLEDevice 栈+GATT
// 实测钉死约 86 KiB 内部 RAM，夜间空闲常在 96~120 KiB 徘徊，整段拒窗数小时）。
// 本移植 NimBLE 直用 + 精简 GATT，实测整栈驻留 36~42 KiB（diag int_pre 与
// 起栈后 heap_int 之差 35.3 KiB，采样点在 GATT 表与 host 任务建立之前，
// 终态占用略高），58 KiB ≈ 实测 + 45% 余量。栈常驻制下该占用在首个开窗后
// 永久存在，闸门只需覆盖起栈瞬态；服务侧余量按实机 BLE+HTTP 叠加低点
// heap_int_min≈48 KiB 核算：24 KiB 级闸门 2 倍，MQTT 连接 36 KiB 为 1.3 倍。
constexpr size_t kReserve = 12 * 1024;   // 危机强拆线：真临界级（低点实测 48 KiB，距线 4 倍）
constexpr size_t kReserveBlock = 4096;
constexpr size_t kHostBudget = CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE + 1024;
#ifdef CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL
constexpr size_t kInitBudget = 24 * 1024;
#else
constexpr size_t kInitBudget = 40 * 1024;
#endif
constexpr size_t kStartup = kInitBudget + kHostBudget + kReserve;
bool hasRoom(size_t extra = 0, size_t block = kReserveBlock) {
    return heap_caps_get_free_size(kInternal) >= kReserve + extra &&
           heap_caps_get_largest_free_block(kInternal) >= block;
}
std::atomic<int> hostSync{0};
std::atomic<bool> hostExited{true};
uint16_t handles[0x1c]{};
void hostTask(void*) {
    nimble_port_run();
    hostExited.store(true);
    vTaskDelete(nullptr);
}
void onSync() {
    hostSync.store(ble_hs_util_ensure_addr(0) == 0 ? 1 : -1);
}
}

bool miotBeaconStatusActive() { return g_xiaomi_beacon != nullptr && g_xiaomi_beacon->active(); }
uint32_t miotBeaconDiagRebuild() { return g_xiaomi_beacon ? g_xiaomi_beacon->advRebuildCount() : 0; }
uint32_t miotBeaconDiagFail() { return g_xiaomi_beacon ? g_xiaomi_beacon->advStartFailCount() : 0; }
int miotBeaconDiagLastRc() { return g_xiaomi_beacon ? g_xiaomi_beacon->lastAdvRc() : -999; }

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
uint32_t miotBeaconDiagFcnt() { return g_xiaomi_beacon ? g_xiaomi_beacon->lastFcnt() : 0; }
uint32_t miotBeaconDiagFcntLimit() { return g_xiaomi_beacon ? g_xiaomi_beacon->fcntReservedUntil() : 0; }
int32_t miotBeaconDiagIntPostDown() { return g_xiaomi_beacon ? g_xiaomi_beacon->diagIntPostDown() : -1; }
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

static const uint16_t kObjTemp   = 0x4801;
static const uint16_t kObjHum    = 0x4802;
static const uint16_t kObjBatt   = 0x5003;
static const uint16_t kObjClick  = 0x560C;
static const uint16_t kObjDouble = 0x560D;
static const uint16_t kObjHold   = 0x560E;

XiaomiBeaconBridge::XiaomiBeaconBridge()
    : v_temp_(NAN), v_hum_(0), v_batt_(100), has_humidity_(false),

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
    started_.store(false);
    while (worker_running_.load()) vTaskDelay(1);
    heap_caps_free(rx_ring_);
}

void XiaomiBeaconBridge::erasePersisted() {
    nvs_flash_init();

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
    DBG.printf("MiBeacon: identity saved rc=%d\n", (int)err);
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

        DBG.printf("MiBeacon: identity pid=%04X != %04X, ignored\n", id->pid, kPid);
        return false;
    }
    {

        bool has_did = false;
        for (size_t i = 0; i < sizeof(id->did); i++) {
            if (id->did[i] != 0) {
                has_did = true;
                break;
            }
        }
        if (!has_did) {
            DBG.println("MiBeacon: identity without did (half-done bind), ignored");
            return false;
        }
    }
    DBG.printf("MiBeacon: identity loaded did=%02X%02X%02X%02X\n",
                 id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}

bool XiaomiBeaconBridge::reserveFcnt_() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(kNvsNs, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        DBG.println("MiBeacon: fcnt storage unavailable");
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
    } else if (err != ESP_OK && fcnt_reserved_until_ != 0) {
        // 读失败自愈：键存在但读取出错（瞬态/条目重排）时以内存水位为基准，
        // 否则一次失败会让广播永久停发直到重启
        start = fcnt_reserved_until_;
        err = ESP_OK;
    }
    if (err == ESP_OK && start < fcnt_reserved_until_) {
        start = fcnt_reserved_until_;   // 盘上水位低于内存水位：以更保守者为准
    }
    if (err == ESP_OK && (start < kFcntBlockSize || start > UINT32_MAX - kFcntBlockSize)) {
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
        DBG.printf("MiBeacon: fcnt reserve failed rc=%d\n", (int)err);
        return false;
    }

    next_fcnt_ = start;
    fcnt_reserved_until_ = start + kFcntBlockSize;
    return true;
}

bool XiaomiBeaconBridge::begin() {
    if (started_) return true;
    DBG.println("MiBeacon: Initializing (KS2BB spoof)...");

    uint8_t mac[6] = {0};
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK) return false;
    constexpr size_t bytes = kRxSlots * sizeof(RxEvent);
    if (!hasRoom(kWorkerStack + 1024, kWorkerStack)) return false;
    rx_ring_ = static_cast<RxEvent*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rx_ring_ && heap_caps_get_free_size(kInternal) >= bytes + kStartup + kWorkerStack + 1024) {
        rx_ring_ = static_cast<RxEvent*>(heap_caps_malloc(bytes, kInternal));
    }
    if (!rx_ring_) return false;
    for (int i = 0; i < 6; i++) {
        mac_air_[i] = mac[5 - i];
    }
    DBG.printf("MiBeacon: BLE MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
                 mac_air_[0], mac_air_[1], mac_air_[2], mac_air_[3], mac_air_[4], mac_air_[5]);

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

    uint32_t t0 = millis();
    miot_auth_prepare(&auth_);
    DBG.printf("MiBeacon: ECDH prepared in %lu ms\n", (unsigned long)(millis() - t0));

    was_bound_ = miot_auth_is_bound(&auth_) != 0;
    publishIdentity_();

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
    if (was_bound_) {
        next_telemetry_ms_ = now + kBootTelemetryDelayMs;
    }
    worker_running_ = true;
    TaskHandle_t worker = nullptr;
    if (xTaskCreate(workerTask_, "ks2-worker", kWorkerStack, this, tskIDLE_PRIORITY + 1, &worker) != pdPASS) {
        worker_running_ = false;
        heap_caps_free(rx_ring_);
        rx_ring_ = nullptr;
        DBG.println("MiBeacon: worker creation failed");
        return false;
    }
    if (was_bound_) {
        DBG.println("MiBeacon: init complete (bound; stack dormant, telemetry scheduled)");
    } else {
        DBG.println("MiBeacon: init complete (unbound; press Pair button to advertise)");
    }
    started_ = true;
    xTaskNotifyGive(worker);
    return true;
}

bool XiaomiBeaconBridge::stackUp_(StackMode mode, uint32_t duration_ms) {
    uint32_t now = millis();
    uint32_t until = now + duration_ms;
    if (stack_up_) {
        const bool reopen = mode == kModePair || window_mode_.load() == kModeNone;
        if ((int32_t)(until - window_until_ms_.load()) > 0) {
            window_until_ms_ = until;
        }
        if (mode == kModePair) {
            window_mode_ = kModePair;
        } else if (window_mode_.load() == kModeNone) {
            window_mode_ = mode;
        }
        if (reopen) {
            if (ble_gap_adv_active()) ble_gap_adv_stop();
            adv_on_ = false;
            if (buildFrame_(adv_idx_) >= 0) {
                applyAdv_();
            }
        }
        return true;
    }
    if (port_ready_ || deinit_failed_ || !started_) return false;
    service_memory::Lease lease;
    if (!lease.acquire(false, (kStartup + 1023) / 1024, 8)) return false;
    if (diag_int_pre_ < 0) {
        diag_int_pre_ = heap_caps_get_free_size(kInternal);
        diag_rel_rc_ = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
        diag_int_post_rel_ = heap_caps_get_free_size(kInternal);
    }
    const size_t available = heap_caps_get_free_size(kInternal);
    const size_t largest = heap_caps_get_largest_free_block(kInternal);
    if (available < kStartup || largest < 8192 || largest < kHostBudget) {
        DBG.printf("MiBeacon: stack deferred int=%u big=%u\n",
                     (unsigned)available, (unsigned)largest);
        return false;
    }
#ifdef CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL
    constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(external) < 64 * 1024 || heap_caps_get_largest_free_block(external) < 8192) return false;
#endif

    publishIdentity_();
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (nimble_port_init() != ESP_OK) return false;
    port_ready_ = true;
    if (ble_cycles_ == 0) diag_int_post_ble_ = heap_caps_get_free_size(kInternal);
    hostSync.store(0);
    ble_hs_cfg.sync_cb = onSync;
    if (!hasRoom(kHostBudget + 4096, kHostBudget) || !buildGatt_() || !hasRoom(kHostBudget, kHostBudget)) {
        stopPort_();
        return false;
    }
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    link_ = LinkState{};
    session_ = 0;
    adv_on_ = false;
    hostExited.store(false);
    if (xTaskCreatePinnedToCore(hostTask, "ks2-host", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE,
            nullptr, configMAX_PRIORITIES - 4, nullptr, CONFIG_BT_NIMBLE_PINNED_TO_CORE) != pdPASS) {
        hostExited.store(true);
        stopPort_();
        return false;
    }
    host_started_ = true;
    now = millis();
    while (started_ && !hostSync.load() && millis() - now < 3000) vTaskDelay(1);
    if (!started_ || hostSync.load() != 1 || !hasRoom()) {
        stopPort_();
        return false;
    }
    window_mode_ = mode;
    window_until_ms_ = millis() + duration_ms;
    stack_up_ = true;
    conn_hold_cap_ms_ = 0;
    conn_force_tries_ = 0;
    pair_saw_conn_ = false;
    ble_cycles_++;
    last_heap_ms_ = millis();
    last_heap_fint_ = (uint32_t)heap_caps_get_free_size(kInternal);
    DBG.printf("MiBeacon: stack up mode=%u dur=%lus int_free=%u\n",
                 (unsigned)mode, (unsigned long)(duration_ms / 1000),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (buildFrame_(adv_idx_) >= 0) {
        applyAdv_();
    }
    return true;
}

bool XiaomiBeaconBridge::stopPort_() {
    if (!port_ready_) return true;
    stopping_ = true;
    if (host_started_ && !hostExited.load() && nimble_port_stop() != 0) {
        stopping_ = false;   // 失败滞留会让桥半瘫（只 stop 不 stackUp），由下轮重试节奏控制
        DBG.println("MiBeacon: host stop failed");
        return false;
    }
    while (!hostExited.load()) vTaskDelay(1);
    host_started_ = false;
    deinit_failed_ = nimble_port_deinit() != ESP_OK;
    if (deinit_failed_) DBG.println("MiBeacon: BLE deinit failed");
    port_ready_ = false;
    stopping_ = false;
    return true;
}

void XiaomiBeaconBridge::closeWindow_() {
    if (!stack_up_) {
        return;
    }
    uint16_t kill = 0xFFFF;
    portENTER_CRITICAL(&linkMux);
    kill = link_.handle;
    link_ = LinkState{};
    session_ = 0;
    portEXIT_CRITICAL(&linkMux);
    if (kill != 0xFFFF) {
        ble_gap_terminate(kill, BLE_ERR_REM_USER_CONN_TERM);
    }
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_on_ = false;
    adv_len_ = 0;
    window_mode_ = kModeNone;
    window_until_ms_ = 0;
    conn_hold_cap_ms_ = 0;
    conn_force_tries_ = 0;
    pair_saw_conn_ = false;
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    miot_auth_on_disconnect(&auth_);
    miot_device_session_reset(&dev_);
    if (auth_.bound != 0) {
        next_telemetry_ms_ = millis() + kTelemetryPeriodMs;
    }
    last_adv_ms_ = 0;
}

void XiaomiBeaconBridge::hardStackDown_() {
    const bool was_conn = connected_;
    if (stack_up_ && !stopping_ && ble_gap_adv_active()) ble_gap_adv_stop();
    if (!stopPort_() || !stack_up_) return;

    stack_up_ = false;
    window_mode_ = kModeNone;
    window_until_ms_ = 0;
    conn_hold_cap_ms_ = 0;

    adv_on_ = false;
    adv_len_ = 0;
    resetConnectionState_();
    rx_head_ = 0;
    rx_tail_ = 0;
    link_ = LinkState{};
    session_ = 0;
    diag_int_post_down_ = (int32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (auth_.bound != 0) {
        next_telemetry_ms_ = millis() + kTelemetryPeriodMs;
    }

    miot_auth_on_disconnect(&auth_);
    miot_device_session_reset(&dev_);
    publishIdentity_();
    DBG.printf("MiBeacon: stack down (was_conn=%d cycles=%lu int_free=%u)\n",
                 was_conn, (unsigned long)ble_cycles_, (unsigned)diag_int_post_down_);
}

bool XiaomiBeaconBridge::buildGatt_() {
    // 每轮开窗都重建 GATT：依赖 CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC=y，拆栈时
    // ble_att_svr_deinit 清空属性表，这里的 add_svcs 永远注册在干净表上。
    // 原固件(BLEDevice deinit(false) 半拆栈)静态表残留导致再开栈 GATT 构建
    // 连败、栈内损坏后 panic；这里构建失败即 stopPort_ 整轮放弃，deinit 失败
    // 则 deinit_failed_ 熔断后续开窗，宁可不亦不可带伤运行。
    static const ble_uuid16_t service = BLE_UUID16_INIT(0xfe95);
    static constexpr uint16_t ids[] = {1, 2, 4, 0x10, 0x13, 0x14, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b};
    constexpr size_t count = sizeof(ids) / sizeof(ids[0]);
    static ble_uuid16_t uuids[count]{};
    static ble_gatt_chr_def chars[count + 1]{};
    static ble_gatt_svc_def services[2]{};
    constexpr uint16_t read = BLE_GATT_CHR_F_READ;
    constexpr uint16_t write = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP;
    constexpr uint16_t notify = BLE_GATT_CHR_F_NOTIFY;
    memset(handles, 0, sizeof(handles));
    for (size_t i = 0; i < count; ++i) {
        const auto id = ids[i];
        uuids[i] = BLE_UUID16_INIT(id);
        auto& c = chars[i];
        c.uuid = &uuids[i].u;
        c.arg = this;
        c.access_cb = access_;
        c.val_handle = &handles[id];
        if (id == 2 || id == 4 || id == 0x14) c.flags = read;
        else if (id == 0x13) c.flags = read | write;
        else if (id == 0x10 || id >= 0x19) c.flags = write | notify;
        else c.flags = read | write | notify;
    }
    services[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    services[0].uuid = &service.u;
    services[0].characteristics = chars;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    return ble_svc_gap_device_name_set(kName) == 0 && ble_gatts_count_cfg(services) == 0 &&
           ble_gatts_add_svcs(services) == 0;
}

void XiaomiBeaconBridge::publishIdentity_() {
    bound_ = auth_.bound != 0;
    logged_in_ = auth_.logged_in != 0;
    portENTER_CRITICAL(&linkMux);
    memcpy(did_, auth_.id.did, sizeof(did_));
    portEXIT_CRITICAL(&linkMux);
}

int XiaomiBeaconBridge::access_(uint16_t conn, uint16_t, ble_gatt_access_ctxt* ctx, void* arg) {
    auto& self = *static_cast<XiaomiBeaconBridge*>(arg);
    const uint16_t id = ble_uuid_u16(ctx->chr->uuid);
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t buf[20]{};
        size_t start = 0, end = 1;
        portENTER_CRITICAL(&linkMux);
        switch (id) {
            case 1: end = 12; memset(buf, 0xff, end); break;
            case 2: end = 2; buf[0] = kPid & 255; buf[1] = kPid >> 8; break;
            case 4: end = sizeof("9.9.9_9999") - 1; memcpy(buf, "9.9.9_9999", end); break;
            case 0x13:
                end = sizeof(self.did_);
                memcpy(buf, self.did_, end);
                while (start < end && !buf[start]) ++start;
                if (start == end) start = 0;
                else while (!buf[end - 1]) --end;
                break;
            case 0x14: end = 16; break;
        }
        portEXIT_CRITICAL(&linkMux);
        return os_mbuf_append(ctx->om, buf + start, end - start) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    if (id == 1 || (id >= 0x16 && id <= 0x18)) return 0;
    const auto link = self.linkSnapshot_();
    if (conn != link.handle || conn == 0xffff) return BLE_ATT_ERR_UNLIKELY;
    const auto len = OS_MBUF_PKTLEN(ctx->om);
    if (!len || len > kRxDatumMax) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    const auto head = __atomic_load_n(&self.rx_head_, __ATOMIC_RELAXED);
    const uint8_t next = (head + 1) % kRxSlots;
    if (next == __atomic_load_n(&self.rx_tail_, __ATOMIC_ACQUIRE)) {
        self.trace_('Q', id, nullptr, 0);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    auto& ev = self.rx_ring_[head];
    if (os_mbuf_copydata(ctx->om, 0, len, ev.data)) return BLE_ATT_ERR_UNLIKELY;
    ev.session = link.session;
    ev.chr = id;
    ev.len = len;
    __atomic_store_n(&self.last_inbound_ms_, millis(), __ATOMIC_RELAXED);
    self.trace_('W', id, ev.data, len);
    __atomic_store_n(&self.rx_head_, next, __ATOMIC_RELEASE);
    return 0;
}

int XiaomiBeaconBridge::gapEventCb_(ble_gap_event* event, void* arg) {
    auto& self = *static_cast<XiaomiBeaconBridge*>(arg);
    auto& link = self.link_;
    uint16_t sub = 0, id = 0;
    portENTER_CRITICAL(&linkMux);
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            link = LinkState{link.session + 1};
            if (!event->connect.status) link.handle = event->connect.conn_handle;
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            if (link.handle == event->disconnect.conn.conn_handle) link = LinkState{link.session + 1};
            break;
        case BLE_GAP_EVENT_MTU:
            if (link.handle == event->mtu.conn_handle) link.mtu = event->mtu.value;
            break;
        case BLE_GAP_EVENT_SUBSCRIBE:
            if (link.handle != event->subscribe.conn_handle) break;
            for (uint16_t i = 1; i < 0x1c; ++i) {
                if (!handles[i] || handles[i] != event->subscribe.attr_handle) continue;
                id = i;
                sub = event->subscribe.cur_notify;
                if (sub) link.subscriptions |= 1u << id;
                else link.subscriptions &= ~(1u << id);
                break;
            }
            break;
    }
    portEXIT_CRITICAL(&linkMux);
    if (id) self.trace_('S', id, reinterpret_cast<uint8_t*>(&sub), 2);
    if (event->type == BLE_GAP_EVENT_MTU) self.trace_('M', event->mtu.value, nullptr, 0);
    if (event->type == BLE_GAP_EVENT_DISCONNECT) {
        uint8_t reason = event->disconnect.reason;
        self.trace_('X', event->disconnect.conn.conn_handle, &reason, 1);
    }
    return 0;
}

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
        DBG.printf("MiBeacon: frame build failed rc=%d\n", fl);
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
    adv_payload_[adv_len_++] = 0x03;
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
        DBG.printf("MiBeacon: adv data setup rc=%d\n", rc);
        return;
    }

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    const bool hasConnection = linkSnapshot_().handle != 0xffff;
    params.conn_mode = hasConnection ? BLE_GAP_CONN_MODE_NON : BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    if (hasConnection) {

        params.itvl_min = 160;
        params.itvl_max = 320;
        params.channel_map = 0x07;
    } else if (event_obj_ != 0) {
        params.itvl_min = 48;
        params.itvl_max = 80;
        params.channel_map = 0x02;
    } else if (auth_.bound) {
        params.itvl_min = 1600;
        params.itvl_max = 1600;
        params.channel_map = 0x07;
    } else {

        params.itvl_min = 320;
        params.itvl_max = 560;
        params.channel_map = 0x02;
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
        DBG.printf("MiBeacon: adv start rc=%d\n", rc);
    }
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
            tail = (tail + 1) % kRxSlots;
            __atomic_store_n(&rx_tail_, tail, __ATOMIC_RELEASE);
        }
        if (auth_.reg_waiting && auth_.state == MIOT_AUTH_ST_REG_CERT && !auth_.ag_expect) {
            miot_auth_poll(&auth_, millis());
            if (auth_.reg_waiting) return;
        }
    }
    session_ = link.session;
    if (connected_ || link.handle == 0xffff) {
        DBG.println("MiBeacon: phone disconnected");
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
        DBG.println("MiBeacon: phone connected");
        conn_handle_ = link.handle;
        connected_ = true;
        conn_hold_cap_ms_ = 0;
        conn_force_tries_ = 0;
        pair_saw_conn_ = true;
        trace_('C', conn_handle_, nullptr, 0);
        __atomic_store_n(&last_inbound_ms_, (uint32_t)millis(), __ATOMIC_RELAXED);

        startAdv_();
    }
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
    TraceEvent snapshot[kTraceSlots];
    portENTER_CRITICAL(&traceMux);
    const uint8_t oldest = trace_head_;
    memcpy(snapshot, trace_ring_, sizeof(snapshot));
    portEXIT_CRITICAL(&traceMux);
    n += (uint16_t)snprintf(buf + n, (size_t)(cap - n), "[");
    for (uint8_t i = 0; i < kTraceSlots; i++) {
        const TraceEvent& e = snapshot[(oldest + i) % kTraceSlots];
        if (e.ev == 0) {
            continue;
        }
        if (n + 68 > cap) {
            break;
        }
        n += (uint16_t)snprintf(buf + n, (size_t)(cap - n),
                                  "%s{\"t\":%lu,\"e\":\"%c\",\"c\":\"%04X\",\"d\":\"",
                                  (n > 1) ? "," : "", (unsigned long)e.t, e.ev, (unsigned)e.chr);
        for (uint8_t k = 0; k < e.len; k++) {
            n += (uint16_t)snprintf(buf + n, (size_t)(cap - n), "%02X", e.b[k]);
        }
        n += (uint16_t)snprintf(buf + n, (size_t)(cap - n), "\"}");
    }
    n += (uint16_t)snprintf(buf + n, (size_t)(cap - n), "]");
    return n;
}

void XiaomiBeaconBridge::portLog_(void* user, const char* line) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);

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
    spec_rx_char_ = 0;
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

bool XiaomiBeaconBridge::isAuthCmd_(const uint8_t* d, size_t len) const {
    if (len == 1 && d[0] == 0xA4) return true;
    if (len != 4) return false;
    if (d[1] || d[2] || d[3]) return false;

    return d[0] == 0x24 || d[0] == 0x13 || d[0] == 0x15 || (d[0] & 0x7F) == 0x22;
}

void XiaomiBeaconBridge::onGattWrite_(uint16_t chr, const uint8_t* data, size_t len) {
    DBG.printf("MiBeacon: RX chr=%04X len=%u state=%d\n", chr, (unsigned)len, auth_.state);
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
                spec_rx_char_ = chr;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x0019:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = chr;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x001A:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = chr;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        case 0x001B:
            if (!auth_.logged_in) {
                miot_auth_on_0019(&auth_, data, len);
            } else {
                spec_rx_char_ = chr;
                miot_device_on_rx(&dev_, data, len);
            }
            break;
        default:
            break;
    }
}

void XiaomiBeaconBridge::update(const System_Global_State& state) {
    if (!started_) return;
    const Snapshot sample{state.bms.temperature, state.bms.soc, state.bms.soh,
                          state.power.ac_present, state.overall_status != 0};
    portENTER_CRITICAL(&sampleMux);
    const uint8_t last = (sample_head_ + sample_count_ + kSamples - 1) % kSamples;
    if (sample_count_ && samples_[last].ac == sample.ac && samples_[last].warn == sample.warn) {
        samples_[last] = sample;
    } else {
        samples_[(sample_head_ + sample_count_) % kSamples] = sample;
        if (sample_count_ == kSamples) sample_head_ = (sample_head_ + 1) % kSamples;
        else ++sample_count_;
    }
    portEXIT_CRITICAL(&sampleMux);
}

void XiaomiBeaconBridge::workerTask_(void* arg) {
    auto& self = *static_cast<XiaomiBeaconBridge*>(arg);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    Snapshot sample{};
    bool valid = false;
    while (self.started_) {
        portENTER_CRITICAL(&sampleMux);
        if (self.sample_count_) {
            sample = self.samples_[self.sample_head_];
            self.sample_head_ = (self.sample_head_ + 1) % kSamples;
            --self.sample_count_;
            valid = true;
        }
        portEXIT_CRITICAL(&sampleMux);
        if (valid) self.runOnce_(sample);
        vTaskDelay(self.stopping_ ? pdMS_TO_TICKS(250) + 1 : pdMS_TO_TICKS(10) + 1);
    }
    while (self.port_ready_) {
        self.hardStackDown_();
        if (self.port_ready_) vTaskDelay(pdMS_TO_TICKS(250) + 1);
    }
    self.worker_running_.store(false);
    vTaskDelete(nullptr);
}

void XiaomiBeaconBridge::runOnce_(const Snapshot& state) {
    if (stopping_) {
        hardStackDown_();
        return;
    }
    uint32_t now = millis();

    if (now - last_val_ms_ >= 3000) {
        last_val_ms_ = now;
        float temp = state.temperature;
        if (std::isfinite(temp)) {
            v_temp_ = temp;
        }
        float soc = state.soc;
        if (std::isfinite(soc)) {
            uint8_t hum = (uint8_t)(soc < 0 ? 0 : (soc > 100 ? 100 : soc));
            v_hum_ = hum;
            has_humidity_ = true;
        }
        float soh = state.soh;
        if (std::isfinite(soh)) {
            v_batt_ = (uint8_t)(soh < 0 ? 0 : (soh > 100 ? 100 : soh));
        }
    }

    if (__atomic_exchange_n(&unbind_req_, 0u, __ATOMIC_ACQUIRE)) processUnbind_();
    if (stopping_) return;
    now = millis();
    if (event_obj_ && (int32_t)(now - (event_pending_ ? event_retry_until_ : event_until_ms_)) >= 0) {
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
    const uint32_t requested = __atomic_exchange_n(&pair_req_dur_ms_, 0u, __ATOMIC_ACQUIRE);
    if (requested) {
        pair_retry_duration_ = requested;
        pair_retry_until_ = now + 15000;
        pair_retry_at_ = now;
    }
    if (pair_retry_duration_ && (int32_t)(now - pair_retry_at_) >= 0) {
        if ((int32_t)(now - pair_retry_until_) >= 0 || stackUp_(kModePair, pair_retry_duration_)) {
            pair_retry_duration_ = 0;
        } else {
            pair_retry_at_ = millis() + 3000;
        }
    }
    now = millis();
    checkEventEdges_(state, now);

    if (!stack_up_) {
        if (event_obj_) {
            if ((int32_t)(now - event_retry_at_) >= 0) {
                event_retry_at_ = now + 1000;
                stackUp_(kModeEvent, kEventRepeatMs + 5000);
            }
        } else if (!pair_retry_duration_ && auth_.bound != 0 && (int32_t)(now - next_telemetry_ms_) >= 0) {
            if (!stackUp_(kModeTelemetry, kTelemetryWindowMs)) {
                next_telemetry_ms_ = now + 60000;
            }
        }
        return;
    }

    if (window_mode_.load() == kModeNone && !pair_retry_duration_ && event_obj_ == 0 &&
        auth_.bound != 0 && (int32_t)(now - next_telemetry_ms_) >= 0) {
        stackUp_(kModeTelemetry, kTelemetryWindowMs);
    }

    handleConnEvent_();
    drainRxRing_();
    if (linkSnapshot_().session != session_) return;

    now = millis();
    if (window_mode_.load() != kModeNone && (!adv_on_ || !adv_len_) &&
        (uint32_t)(now - adv_retry_ms_) >= 1000) {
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
        if ((uint32_t)(now - last_heap_log_ms_) >= 30000 || fint < kReserve || fbig < kReserveBlock ||
            fint + 2000 <= last_heap_fint_) {
            last_heap_log_ms_ = now;
            char hb[64];
            snprintf(hb, sizeof(hb), "heap int=%u big=%u", (unsigned)fint, (unsigned)fbig);
            portLog_(this, hb);
        }
        last_heap_fint_ = fint;
        if (fint < kReserve || fbig < kReserveBlock) {
            hardStackDown_();
            event_retry_at_ = millis() + 1000;
            return;
        }
    }
    now = millis();
    miot_auth_poll(&auth_, now);
    publishIdentity_();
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
        DBG.println("MiBeacon: closing idle connection");
        ble_gap_terminate(conn_handle_, BLE_ERR_REM_USER_CONN_TERM);
    }

    if ((auth_.bound != 0) != was_bound_) {
        was_bound_ = auth_.bound != 0;
        DBG.println(was_bound_ ? "MiBeacon: *** binding succeeded, encrypted advertising ***"
                               : "MiBeacon: *** binding cleared ***");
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
        DBG.println("MiBeacon: spec session established");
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

    if (window_mode_.load() != kModeNone && (int32_t)(now - window_until_ms_) >= 0) {
        if (!connected_) {
            if (auth_.bound == 0 && pair_saw_conn_) {

                pair_saw_conn_ = false;
                window_until_ms_ = now + 60000;
                DBG.println("MiBeacon: pairing window extended 60s (bind attempt)");
                return;
            }
            // 常驻只属于绑定态：未绑定窗满（配对窗超时未绑成）真拆栈回到休眠，
            // 与旧固件一致；绑定态软关窗保留栈，靠窗间续播维持连续广播。
            if (auth_.bound != 0) {
                closeWindow_();
            } else {
                hardStackDown_();
            }
            return;
        }
        if (conn_hold_cap_ms_ == 0) {
            conn_hold_cap_ms_ = now + kConnHoldCapMs;
            DBG.println("MiBeacon: window expired, connected: holding");
        } else if ((int32_t)(now - conn_hold_cap_ms_) >= 0) {
            if (++conn_force_tries_ >= 3) {

                DBG.println("MiBeacon: hold cap, disconnect event lost -> stack down");
                hardStackDown_();
                return;
            }
            DBG.println("MiBeacon: force disconnect at hold cap");
            ble_gap_terminate(conn_handle_, BLE_ERR_REM_USER_CONN_TERM);
            conn_hold_cap_ms_ = now + 5000;
        }
    }

    if (!connected_ && auth_.bound == 0 && window_mode_.load() != kModeNone) {
        if (now - last_adv_ms_ >= 15000) {
            last_adv_ms_ = now;
            if (buildFrame_(0) >= 0) {
                applyAdv_();
            }
        }
    } else if (!connected_ && auth_.bound != 0 && event_obj_ == 0 &&
               now - last_adv_ms_ >= kAdvGapMs) {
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

bool XiaomiBeaconBridge::specGet_(void* user, uint8_t siid, uint16_t piid, miot_spec_value_t* out) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    if (siid == 2 && piid == 1001) {
        if (std::isnan(self->v_temp_)) {
            return false;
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
    int rc = miot_device_send_props_changed(&dev_, pc, cnt);
    DBG.printf("MiBeacon: spec report %u props rc=%d\n", (unsigned)cnt, rc);
}

int XiaomiBeaconBridge::notifyChar_(uint16_t cid, const uint8_t* d, size_t len) {
    if (!cid || cid >= 0x1c || !handles[cid] || !d || !len) return -1;
    const LinkState link = linkSnapshot_();
    if (!connected_ || link.session != session_ || link.handle != conn_handle_ ||
        !(link.subscriptions & (1u << cid))) {
        trace_('F', cid, nullptr, 0);
        return -1;
    }
    if (link.mtu < 3 || len > (size_t)(link.mtu - 3)) {
        DBG.printf("MiBeacon: notify len %u exceeds MTU %u\n", (unsigned)len, link.mtu);
        trace_('N', 0xFFFF, d, (uint8_t)len);
        return -1;
    }
    auto* packet = ble_hs_mbuf_from_flat(d, (uint16_t)len);
    const int rc = packet ? ble_gatts_notify_custom(link.handle, handles[cid], packet) : BLE_HS_ENOMEM;
    if (rc) trace_('F', cid, reinterpret_cast<const uint8_t*>(&rc), sizeof(rc));
    else trace_('R', cid, d, (uint8_t)len);
    if (!auth_.logged_in) {
        delay(15);
    }
    return rc == 0 ? 0 : -1;
}

uint16_t XiaomiBeaconBridge::pickSpecChar_() const {
    const LinkState link = linkSnapshot_();
    auto subscribed = [&link](uint16_t c) {
        return (link.subscriptions & (1u << c)) != 0;
    };
    if (subscribed(spec_rx_char_)) return spec_rx_char_;
    if (subscribed(0x1a)) return 0x1a;
    if (subscribed(0x10)) return 0x10;
    return 0x1a;
}

int XiaomiBeaconBridge::notifySpec_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    return self->notifyChar_(self->pickSpecChar_(), d, len);
}

int XiaomiBeaconBridge::notify0010_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    self->publishIdentity_();
    return self->notifyChar_(0x10, d, len);
}

int XiaomiBeaconBridge::notify0019_(void* user, const uint8_t* d, size_t len) {
    XiaomiBeaconBridge* self = static_cast<XiaomiBeaconBridge*>(user);
    return self->notifyChar_(0x19, d, len);
}

void XiaomiBeaconBridge::fireEvent_(uint16_t obj, const char* name) {
    if (auth_.bound == 0) {
        DBG.printf("MiBeacon: event %s skipped (unbound)\n", name);
        return;
    }
    event_obj_ = obj;
    event_pending_ = true;
    event_retry_until_ = millis() + kEventRetryMs;
    adv_len_ = 0;
    DBG.printf("MiBeacon: *** event %s obj=%04X ***\n", name, obj);

    const bool already_up = stack_up_;
    event_retry_at_ = millis() + 1000;
    if (!stackUp_(kModeEvent, kEventRepeatMs + 5000)) return;
    if (already_up) {

        if (buildFrame_(adv_idx_) >= 0) {
            applyAdv_();
        }
    }
}

void XiaomiBeaconBridge::checkEventEdges_(const Snapshot& state, uint32_t now) {
    bool ac = state.ac;
    bool warn = state.warn;
    if (!edges_inited_) {

        edges_inited_ = true;
        prev_ac_present_ = ac;
        prev_warned_ = warn;
        return;
    }
    bool storm = (now - last_event_ms_ < 5000);
    if (prev_ac_present_ != ac) {
        if (!storm) {
            last_event_ms_ = now;
            fireEvent_(ac ? kObjDouble : kObjClick, ac ? "POWER_RESTORE" : "POWER_LOSS");
        }
    }

    if (warn && !prev_warned_ && event_obj_ == 0) {
        if (now - last_warn_event_ms_ >= 5000) {
            last_warn_event_ms_ = now;
            fireEvent_(kObjHold, "WARNING");
        }
        prev_warned_ = true;
    }
    prev_ac_present_ = ac;
    if (!warn) {
        prev_warned_ = false;
    }
}

void XiaomiBeaconBridge::requestPairWindow(uint32_t duration_ms) {
    __atomic_store_n(&pair_req_dur_ms_, duration_ms ? duration_ms : kPairWindowMs, __ATOMIC_RELEASE);
}

uint32_t XiaomiBeaconBridge::windowLeftS() const {
    if (!stack_up_) {
        return 0;
    }
    const uint32_t until = window_until_ms_.load();
    int32_t left = (int32_t)(until - millis());
    return stack_up_ && left > 0 ? (uint32_t)(left / 1000) : 0;
}

void XiaomiBeaconBridge::unbindLive() {
    __atomic_store_n(&unbind_req_, 1u, __ATOMIC_RELEASE);
}

void XiaomiBeaconBridge::processUnbind_() {
    DBG.println("MiBeacon: unbind requested");
    const bool was_up = stack_up_;
    if (was_up) {
        closeWindow_();
        if (stopping_) {
            unbindLive();
            return;
        }
    }
    if (!clearIdentityKey()) {
        DBG.println("MiBeacon: could not clear binding identity, unbind aborted");
        return;
    }
    if (!was_up) {
        miot_auth_on_disconnect(&auth_);
        miot_device_session_reset(&dev_);
    }
    memset(&auth_.id, 0, sizeof(auth_.id));
    auth_.id.pid = kPid;
    memcpy(auth_.id.mac, mac_air_, 6);
    auth_.bound = 0;
    auth_.logged_in = 0;
    publishIdentity_();
    resetConnectionState_();
    was_bound_ = false;
    event_obj_ = 0;
    event_pending_ = false;
    hello_fcnt_ = 1;
    last_adv_ms_ = 0;

    requestPairWindow(kPairWindowMs);
}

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
    (void)user;
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    char buf[192];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    DBG.printf("MiBeacon[%s]: %s\n", tag, buf);
}
