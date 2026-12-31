#pragma once
#include "webhook_types.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

inline std::atomic<uint32_t> clockMs{60000};
inline uint32_t millis() { return clockMs; }
inline void strlcpy(char *out, const char *in, size_t cap) {
    auto n = std::min(strlen(in), cap - 1);
    memcpy(out, in, n);
    out[n] = 0;
}
struct ConfigManager {
    bool save = true;
    bool loadWebhookConfig(WebhookConfig_t &) { return false; }
    void loadWebhookDefaults(WebhookConfig_t &cfg) { cfg = {}; }
    bool saveWebhookConfig(const WebhookConfig_t &) { return save; }
    bool validateWebhookConfig(const WebhookConfig_t &, char *) { return true; }
};
struct Queue {
    size_t cap, width;
    std::deque<std::string> items;
    std::mutex lock;
    std::condition_variable ready;
    Queue(size_t cap, size_t width): cap(cap), width(width) {}
};
using QueueHandle_t = Queue *;
using SemaphoreHandle_t = Queue *;
using TaskHandle_t = std::thread *;
constexpr int pdPASS = 1, pdTRUE = 1, portMAX_DELAY = -1;
inline Queue *xQueueCreate(size_t n, size_t w) { return new Queue(n, w); }
inline void xQueueReset(Queue *q) { std::lock_guard guard(q->lock); q->items.clear(); }
inline void xQueueOverwrite(Queue *q, const void *v) {
    std::lock_guard guard(q->lock);
    assert(q->cap == 1);
    q->items.clear();
    q->items.emplace_back(static_cast<const char *>(v), q->width);
    q->ready.notify_one();
}
inline void vQueueDelete(Queue *q) { delete q; }
inline bool xQueueSend(Queue *q, const void *v, int) {
    std::lock_guard guard(q->lock);
    if (q->items.size() >= q->cap) return false;
    q->items.emplace_back(static_cast<const char *>(v), q->width);
    q->ready.notify_one();
    return true;
}
inline auto xQueueSendToFront = xQueueSend;
inline bool xQueueReceive(Queue *q, void *v, int wait) {
    std::unique_lock guard(q->lock);
    if (wait < 0) q->ready.wait(guard, [&] { return !q->items.empty(); });
    else if (wait) q->ready.wait_for(guard, std::chrono::milliseconds(wait), [&] { return !q->items.empty(); });
    if (q->items.empty()) return false;
    memcpy(v, q->items.front().data(), q->width);
    q->items.pop_front();
    return true;
}
inline std::thread worker;
inline const auto mainThread = std::this_thread::get_id();
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return std::this_thread::get_id() == mainThread ? nullptr : &worker; }
inline int xTaskCreatePinnedToCore(void (*fn)(void *), const char *name, int, void *ctx, int priority, TaskHandle_t *out, int core) {
    if (!strcmp(name, "ups_mqtt")) assert(priority == 2 && core == 0);
    *out = &worker;
    worker = std::thread(fn, ctx);
    return pdPASS;
}
inline Queue *xSemaphoreCreateBinary() { return xQueueCreate(1, 1); }
inline void xSemaphoreTake(Queue *, int) { worker.join(); }
inline void xSemaphoreGive(Queue *) {}
inline void vSemaphoreDelete(Queue *q) { delete q; }
inline void vTaskDelete(void *) {}
inline unsigned pdMS_TO_TICKS(unsigned ms) { return ms; }
inline void vTaskDelay(unsigned ms) { clockMs += ms; }

using esp_err_t = int;
constexpr int ESP_OK = 0;
inline const char *esp_err_to_name(int) { return "error"; }
inline int esp_crt_bundle_attach(void *) { return ESP_OK; }
inline int sta = 1;
inline auto esp_netif_get_handle_from_ifkey(const char *) { return &sta; }
inline bool esp_netif_is_netif_up(int *) { return sta; }
struct esp_netif_ip_info_t { struct { int addr; } ip; };
inline int esp_netif_get_ip_info(int *, esp_netif_ip_info_t *ip) { ip->ip.addr = sta; return 0; }
inline int esp_netif_get_hostname(int *, const char **host) { *host = "ups-test"; return 0; }
#define IPSTR "%d.2.3.4"
#define IP2STR(ip) (ip)->addr
using esp_event_base_t = const char *;
using esp_mqtt_client_handle_t = int *;
struct esp_mqtt_client_config_t {
    struct { struct { const char *hostname; int port, transport; } address; struct { int (*crt_bundle_attach)(void *); } verification; } broker;
    struct { const char *client_id, *username; struct { const char *password; } authentication; } credentials;
    struct { struct { const char *topic, *msg; int len, qos, retain; } last_will; int keepalive; } session;
    struct { bool disable_auto_reconnect; int timeout_ms; } network;
    struct { size_t limit; } outbox;
    struct { size_t size; } buffer;
};
struct esp_mqtt_event_t { const char *topic, *data; int topic_len, data_len, current_data_offset, total_data_len; };
enum { MQTT_EVENT_ANY, MQTT_EVENT_CONNECTED, MQTT_EVENT_DISCONNECTED, MQTT_EVENT_PUBLISHED, MQTT_EVENT_DATA,
       MQTT_TRANSPORT_OVER_SSL, MQTT_TRANSPORT_OVER_TCP };
inline void (*callback)(void *, const char *, int32_t, void *);
inline void *context;
struct Publication { std::string body; int qos, retain; };
inline std::map<std::string, Publication> published;
inline std::vector<std::string> subscriptions;
inline std::mutex network;
inline std::atomic<bool> blocked{false}, stalled{false};
inline std::atomic<int> connections{0}, destroyed{0};
inline std::string broker;
inline void checkWorker() { assert(std::this_thread::get_id() != mainThread); }
inline int *esp_mqtt_client_init(esp_mqtt_client_config_t *cfg) {
    checkWorker();
    std::lock_guard guard(network);
    broker = cfg->broker.address.hostname;
    assert(cfg->broker.verification.crt_bundle_attach && cfg->session.keepalive == 60);
    assert(cfg->network.timeout_ms == 5000);
    assert(std::string(cfg->session.last_will.topic) == "ups-test/availability");
    return &sta;
}
inline int esp_mqtt_client_register_event(int *, int, decltype(callback) cb, void *ctx) {
    callback = cb;
    context = ctx;
    return 0;
}
inline int esp_mqtt_client_start(int *) {
    checkWorker();
    callback(context, nullptr, MQTT_EVENT_CONNECTED, nullptr);
    ++connections;
    return 0;
}
inline void esp_mqtt_client_destroy(int *) { checkWorker(); ++destroyed; }
inline int esp_mqtt_client_subscribe_single(int *, const char *topic, int) {
    checkWorker();
    stalled = true;
    while (blocked) std::this_thread::yield();
    stalled = false;
    std::lock_guard guard(network);
    subscriptions.emplace_back(topic);
    return 1;
}
inline int esp_mqtt_client_get_outbox_size(int *) { checkWorker(); return 0; }
inline int esp_mqtt_client_publish(int *, const char *topic, const char *body, size_t n, int qos, int retain) {
    checkWorker();
    std::lock_guard guard(network);
    published[topic] = {std::string(body, n), qos, retain};
    return qos;
}
inline int esp_mqtt_client_enqueue(int *c, const char *topic, const char *body, size_t n, int qos, int retain, bool) {
    return esp_mqtt_client_publish(c, topic, body, n, qos, retain);
}

constexpr int MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MBEDTLS_SSL_VERIFY_NONE = 0;
constexpr int MALLOC_CAP_SPIRAM = 4;
inline unsigned extFree = 131072, intFree = 65536, intBlock = 32768, extBlock = 65536;
inline unsigned heap_caps_get_free_size(int caps) { return caps & MALLOC_CAP_SPIRAM ? extFree : intFree; }
inline unsigned heap_caps_get_largest_free_block(int caps) { return caps & MALLOC_CAP_SPIRAM ? extBlock : intBlock; }
struct mbedtls_ssl_config {};
inline void mbedtls_ssl_conf_authmode(mbedtls_ssl_config *, int) {}
enum { HTTP_METHOD_GET, HTTP_METHOD_POST };
struct esp_http_client_config_t {
    const char *url;
    int method, timeout_ms, buffer_size_tx;
    bool disable_auto_redirect;
    int (*crt_bundle_attach)(void *);
};
using esp_http_client_handle_t = int *;
inline std::string url, body;
inline std::map<std::string, std::string> headers;
inline int status = 200, requests = 0;
inline int *esp_http_client_init(esp_http_client_config_t *cfg) {
    url = cfg->url;
    assert(cfg->crt_bundle_attach == esp_crt_bundle_attach);
    ++requests;
    body.clear();
    headers.clear();
    return &sta;
}
inline int esp_http_client_cleanup(int *) { return 0; }
inline int esp_http_client_set_header(int *, const char *key, const char *v) { headers[key] = v; return 0; }
inline int esp_http_client_open(int *, int) { return 0; }
inline int esp_http_client_write(int *, const char *v, int n) { body.assign(v, n); return n; }
inline int esp_http_client_fetch_headers(int *) { return 0; }
inline int esp_http_client_get_status_code(int *) { return status; }
inline void esp_http_client_set_timeout_ms(int *, int) {}
inline int esp_http_client_read(int *, char *p, int n) { memset(p, 'x', n); return n; }
