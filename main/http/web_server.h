#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>
#include "esp_http_server.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "data_structures.h"

class ConfigManager;
class SystemManagement;

class WebServer {
public:
    WebServer(ConfigManager*, SystemManagement*, int port = 80);
    ~WebServer();
    bool begin();
    void notifyClients(bool force = false);
    void cleanupWsClients();

private:
    using Request = httpd_req_t*;
    using View = std::string_view;
    struct Session {
        char token[33];
        int64_t seen;
    } sessions[4]{};
    struct Tracker {
        uint8_t ip[16];
        unsigned failures;
        int64_t last;
        int64_t locked;
    } trackers[12]{};
    struct Peer {
        char token[33];
        int64_t expires;
        uint32_t generation;
    };
    ConfigManager* configManager;
    SystemManagement* systemManager;
    int port;
    httpd_handle_t server = nullptr;
    esp_timer_handle_t reboot = nullptr;
    std::atomic<bool> requireAc{false};
    bool acOnline() const;
    uint32_t generation = 0;
    int64_t lastPush = 0;
    std::atomic<bool> pending{false};
    std::atomic<bool> forcePush{false};
    static esp_err_t dispatch(Request);
    static esp_err_t handshake(Request);
    static esp_err_t connected(Request);
    static esp_err_t frame(Request);
    static WebServer& self(Request r) { return *static_cast<WebServer*>(r->user_ctx); }
    esp_err_t route(Request, View, bool&);
    esp_err_t auth(Request, View, const cJSON*);
    Tracker* tracker(Request);
    Session* session(View, bool touch = true);
    Session* cookie(Request);
    bool verify(Tracker*, const char*, const char*);
    int authenticate(Request, Peer* = nullptr);
    bool valid(Peer*, bool touch);
    void broadcast(bool send, bool force);
    esp_err_t handleRoot(Request, View);
    esp_err_t handleSaveConfig(Request, const cJSON*);
    esp_err_t handleFirmwareUpload(Request);
    esp_err_t handleApiRequest(Request, View);
    esp_err_t handleMetricsRequest(Request);
    esp_err_t handleFileList(Request, const char*);
    esp_err_t handleFileDownload(Request, const char*);
    esp_err_t handleCoredump(Request);
    esp_err_t handleCalibration(Request, const cJSON*);
    esp_err_t handleWebhook(Request, View, const cJSON*);
    esp_err_t restart(Request, const char*, unsigned seconds);
    cJSON* telemetry(View);
};
