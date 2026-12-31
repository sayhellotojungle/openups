#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using std::string;
constexpr int MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4;
inline unsigned heapFree = 65536, heapBlock = 32768;
inline unsigned heap_caps_get_free_size(int) { return heapFree; }
inline unsigned heap_caps_get_largest_free_block(int) { return heapBlock; }
using esp_err_t = int;
using httpd_handle_t = void*;
using esp_timer_handle_t = void*;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NOT_FOUND = 1, HTTP_GET, HTTP_POST,
       CONFIG_LWIP_MAX_SOCKETS = 10, httpd_uri_match_wildcard, POWER_MODE_AC,
       LANG_EN, LANG_ZH, EVT_BMS_SHIPMODE_REQUEST, EVT_BMS_RESET_BATTERY_DATA };

enum { HTTPD_WS_TYPE_TEXT, HTTPD_WS_TYPE_BINARY, HTTPD_WS_TYPE_PONG,
       HTTPD_WS_CLIENT_HTTP, HTTPD_WS_CLIENT_WEBSOCKET };
struct httpd_ws_frame_t { int type; uint8_t* payload; size_t len; };
struct httpd_req_t {
    httpd_handle_t handle = nullptr;
    void* sess_ctx = nullptr;
    void (*free_ctx)(void*) = nullptr;
    int fd = -1, frameType = HTTPD_WS_TYPE_TEXT, reads = 0, closes = 0;
    bool upgraded = false, failSend = false;
    string token;
    std::vector<string> sent;
    void* user_ctx = nullptr;
    const char* uri = "/firmware";
    int method = HTTP_POST;
    size_t content_len = 0, pos = 0, chunk = 137;
    int delay = 0, eof = 0, auth = 200, status = 0;
    string body, response, mime;
    std::map<string,string> headers{{"Content-Type", "application/octet-stream"}}, out;
};
using Handler = int(*)(httpd_req_t*);
struct httpd_uri_t {
    const char* uri;
    int method;
    Handler handler, ws_pre_handshake_cb, ws_post_handshake_cb;
    void* user_ctx;
    bool is_websocket;
};
struct httpd_config_t {
    int server_port, stack_size, max_req_hdr_len, max_open_sockets, lru_purge_enable,
        recv_wait_timeout, send_wait_timeout, uri_match_fn;
};
inline httpd_config_t HTTPD_DEFAULT_CONFIG() { return {}; }
inline httpd_uri_t routes[HTTP_POST+1];
inline httpd_uri_t wsRoute{};
inline int httpd_start(void** s, httpd_config_t*) { *s = routes; return ESP_OK; }
inline void httpd_stop(void*) {}
inline int httpd_register_uri_handler(void*, httpd_uri_t* u) {
    if (u->is_websocket) wsRoute = *u;
    else routes[u->method] = *u;
    return ESP_OK;
}
using Req = httpd_req_t*;
struct WsState {
    std::map<int, Req> clients;
    void (*work)(void*) = nullptr;
    void* arg = nullptr;
    bool failQueue = false, failList = false, revoked = false;
    int snapshots = 0, touches = 0, checks = 0, queued = 0;
    void run() {
        assert(work);
        auto callback = work;
        work = nullptr;
        callback(arg);
    }
};
inline WsState ws;
inline int httpd_queue_work(httpd_handle_t h, void (*work)(void*), void* arg) {
    assert(h == routes && !ws.work && work);
    ++ws.queued;
    if (ws.failQueue) return ESP_FAIL;
    ws.work = work;
    ws.arg = arg;
    return ESP_OK;
}
inline int httpd_req_to_sockfd(Req r) { return r->fd; }
inline int httpd_get_client_list(httpd_handle_t h, size_t* count, int* clients) {
    assert(h == routes && *count >= ws.clients.size());
    if (ws.failList) return ESP_FAIL;
    *count = 0;
    for (auto& entry : ws.clients) {
        if (!entry.second->closes) clients[(*count)++] = entry.first;
    }
    return ESP_OK;
}
inline int httpd_ws_get_fd_info(httpd_handle_t, int fd) {
    return ws.clients.at(fd)->upgraded ? HTTPD_WS_CLIENT_WEBSOCKET : HTTPD_WS_CLIENT_HTTP;
}
inline void* httpd_sess_get_ctx(httpd_handle_t, int fd) { return ws.clients.at(fd)->sess_ctx; }
inline int httpd_sess_trigger_close(httpd_handle_t, int fd) {
    ++ws.clients.at(fd)->closes;
    return ESP_OK;
}
inline int httpd_ws_recv_frame(Req r, httpd_ws_frame_t* frame, size_t cap) {
    ++r->reads;
    if (r->body.size() > cap) return ESP_FAIL;
    frame->type = r->frameType;
    frame->len = r->body.size();
    memcpy(frame->payload, r->body.data(), frame->len);
    return ESP_OK;
}
inline int httpd_ws_send_frame_async(httpd_handle_t h, int fd, httpd_ws_frame_t* frame) {
    auto r = ws.clients.at(fd);
    assert(h == routes && r->upgraded && frame->type == HTTPD_WS_TYPE_TEXT);
    r->sent.emplace_back(reinterpret_cast<const char*>(frame->payload), frame->len);
    return r->failSend ? ESP_FAIL : ESP_OK;
}
inline int httpd_req_get_hdr_value_str(Req r, const char* key, char* dst, size_t cap) {
    auto i = r->headers.find(key);
    if (i == r->headers.end()) return ESP_ERR_NOT_FOUND;
    if (i->second.size() >= cap) return ESP_FAIL;
    strcpy(dst, i->second.c_str());
    return ESP_OK;
}
inline int httpd_req_get_url_query_str(Req, char*, size_t) { return ESP_FAIL; }
inline int httpd_query_key_value(const char*, const char*, char*, size_t) { return ESP_FAIL; }
inline void httpd_resp_set_status(Req r, const char* s) { r->status = std::stoi(s); }
inline void httpd_resp_set_type(Req r, const char* s) { r->mime = s; }
inline void httpd_resp_set_hdr(Req r, const char* k, const char* v) { r->out[k] = v; }
inline int httpd_resp_send(Req r, const char* p, size_t n) { r->response.assign(p,n); return ESP_OK; }
inline int httpd_resp_sendstr(Req r, const char* p) { return httpd_resp_send(r,p,strlen(p)); }

struct esp_image_header_t {
    uint8_t magic = 0xe9, reserved[11]{};
    uint16_t chip_id = 9;
    uint8_t rest[9]{}, hash_appended = 1;
};
struct esp_image_segment_header_t { uint32_t address, length; };
struct esp_app_desc_t {
    uint32_t magic_word = 0xabcd5432, secure_version = 3;
    char reserved[40]{}, project_name[32] = "openups", rest[176]{};
};
static_assert(sizeof(esp_image_header_t) == 24 && sizeof(esp_app_desc_t) == 256);
constexpr uint32_t ESP_APP_DESC_MAGIC_WORD = 0xabcd5432;
enum { ESP_IMAGE_HEADER_MAGIC = 0xe9, ESP_CHIP_ID_ESP32S3 = 9, ESP_IMAGE_VERIFY_SILENT, OTA_WITH_SEQUENTIAL_WRITES };
struct esp_partition_t { uint32_t address, size; };
struct esp_partition_pos_t { uint32_t offset, size; };
struct esp_image_metadata_t { uint32_t start_addr, image_len; };
using esp_ota_handle_t = unsigned;
inline esp_partition_t current{0x10000,8192}, target{0x20000,8192};
struct Device {
    esp_app_desc_t app;
    const esp_partition_t* next = &target;
    const esp_partition_t* boot = &current;
    string events, flash;
    char fault = 0;
    char loseAcAfter = 0;
    bool restoreFails = false, restarted = false;
    int64_t time = 1;
    uint64_t reboot = 0;
    int language = 0;
    int event(char c) {
        events += c;
        return fault == c ? ESP_FAIL : ESP_OK;
    }
};
inline Device dev;
inline int httpd_req_recv(Req r, char* dst, size_t n) {
    assert(n && n <= r->content_len - r->pos);
    dev.time += r->delay;
    n = std::min({n, r->chunk, r->body.size()-r->pos});
    if (!n) return r->eof;
    memcpy(dst, r->body.data()+r->pos, n);
    r->pos += n;
    return int(n);
}
inline auto esp_app_get_description() { return &dev.app; }
inline auto esp_ota_get_running_partition() { return &current; }
inline auto esp_ota_get_next_update_partition(const esp_partition_t*) { return dev.next; }
inline int esp_ota_begin(const esp_partition_t* p, size_t mode, unsigned* h) {
    assert(p == &target && mode == OTA_WITH_SEQUENTIAL_WRITES);
    *h = 42;
    return dev.event('B');
}
inline int esp_ota_write(unsigned h, const void* data, size_t n) {
    assert(h == 42 && n && dev.flash.size()+n <= target.size);
    if (dev.event('W')) return ESP_FAIL;
    dev.flash.append(static_cast<const char*>(data),n);
    return ESP_OK;
}
inline int esp_ota_abort(unsigned h) { assert(h == 42); return dev.event('A'); }
inline int esp_ota_end(unsigned h) { assert(h == 42); return dev.event('E'); }
inline int esp_image_verify(int mode, esp_partition_pos_t* p, esp_image_metadata_t* m) {
    assert(mode == ESP_IMAGE_VERIFY_SILENT && p->offset == target.address && p->size == target.size);
    assert(m->start_addr == target.address);
    m->image_len = dev.flash.size() - (dev.fault == 'L');
    return dev.event('V');
}
inline int esp_ota_set_boot_partition(const esp_partition_t* p) {
    assert(p == &target || p == &current);
    if (dev.event(p == &target ? 'P' : 'C') || (p == &current && dev.restoreFails)) return ESP_FAIL;
    dev.boot = p;
    return ESP_OK;
}
struct esp_timer_create_args_t { const char* name; void* arg; void(*callback)(void*); };
inline esp_timer_create_args_t rebootTimer{};
inline int esp_timer_create(esp_timer_create_args_t* args, void** t) {
    rebootTimer = *args;
    *t = &dev;
    return ESP_OK;
}
inline void esp_timer_stop(void*) {}
inline void esp_timer_delete(void*) {}
inline bool esp_timer_is_active(void*) { return dev.reboot != 0; }
inline int esp_timer_start_once(void* t, uint64_t us) {
    assert(t == &dev);
    if (dev.event('R')) return ESP_FAIL;
    dev.reboot = us;
    return ESP_OK;
}
inline int64_t esp_timer_get_time() { return dev.time * 1000; }
inline int64_t millis() { return dev.time; }
inline void esp_restart() { dev.restarted = true; }
struct SystemManagement {
    struct State {
        int power_mode;
        struct { bool ac_present, bq24780s_connected; int64_t last_update_time; } power;
    } state{POWER_MODE_AC, {true, true, 1}};
    bool refresh = true;
    State getGlobalState() {
        auto sample = state;
        if (refresh) sample.power.last_update_time = millis();
        if (dev.loseAcAfter && dev.events.find(dev.loseAcAfter) != string::npos) sample.power.ac_present = false;
        return sample;
    }
    void saveAllData() { dev.event('S'); }
    void clearTips() { assert(false); }
};
struct ConfigManager {
    bool hasHash = true, hasCreds = true;
    std::string user = "admin";
    uint8_t hash[32]{};
    bool (*hasher)(const char* pass, uint8_t out[32]) = nullptr;
    bool hasWebCredentials() { return hasCreds; }
    bool hasWebPasswordHash() { return hasHash; }
    const char* getWebUsername() { return user.c_str(); }
    const uint8_t* getWebPasswordHash() { return hash; }
    bool setWebCredentials(const char* u, const char* p) {
        user = u;
        hasHash = hasher && hasher(p, hash);
        return hasHash;   // 哈希失败如实上报：auth 端按 500 处理，不得假成功签发会话
    }
};
struct I18n { static void setLanguage(int lang) { dev.language = lang; } };
struct EventBus {
    static EventBus& getInstance() { static EventBus bus; return bus; }
    void publish(int, void*) { assert(false); }
};
inline void mbedtls_platform_zeroize(void* p, size_t n) { memset(p,0,n); }
inline void esp_fill_random(void* p, size_t n) {
    static unsigned seed = 1;
    auto* bytes = static_cast<unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) {
        seed = seed * 1103515245u + 12345u;
        bytes[i] = static_cast<unsigned char>(seed >> 16);
    }
}
