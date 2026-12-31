#include "http_common.h"
#include "service_memory.h"
#include "config_manager.h"
#include "event_bus.h"
#include "event_types.h"
#include "i18n.h"
#include "runtime.h"
#include "system_management.h"
#include "ui_assets.h"
#include "esp_system.h"
#include "mbedtls/platform_util.h"
#include <algorithm>
#include <cstdio>
#include <new>
#include <strings.h>

using namespace web;

namespace web {
esp_err_t send(Request r, int status, const char* body, const char* mime) {
    const char* line;
    switch (status) {
        case 200: line = "200 OK"; break;
        case 400: line = "400 Bad Request"; break;
        case 401: line = "401 Unauthorized"; break;
        case 403: line = "403 Forbidden"; break;
        case 404: line = "404 Not Found"; break;
        case 405: line = "405 Method Not Allowed"; break;
        case 408: line = "408 Request Timeout"; break;
        case 409: line = "409 Conflict"; break;
        case 413: line = "413 Payload Too Large"; break;
        case 429: line = "429 Too Many Requests"; break;
        case 503: line = "503 Service Unavailable"; break;
        default: line = "500 Internal Server Error"; break;
    }
    httpd_resp_set_status(r, line);
    httpd_resp_set_type(r, mime);
    return httpd_resp_sendstr(r, body);
}

esp_err_t json(Request r, const cJSON* j, int status) {
    auto data = std::unique_ptr<char, decltype(&cJSON_free)>(cJSON_PrintUnformatted(j), cJSON_free);
    return data ? send(r, status, data.get()) : send(r, 503, "{\"success\":false}");
}

esp_err_t message(Request r, int status, const char* msg) {
    auto j = own(cJSON_CreateObject());
    add(j.get(), "success", status == 200);
    add(j.get(), "message", msg);
    return json(r, j.get(), status);
}

esp_err_t denied(Request r, int status) {
    if (status == 429) {
        httpd_resp_set_hdr(r, "Retry-After", "60");
        return message(r, 429, "Too many failed attempts, try again later");
    }
    if (status == 403) return send(r, 403, R"({"success":false,"error":"credentials_not_set","message":"Access account not configured. Visit / to set username and password."})");
    return send(r, 401, R"({"success":false,"error":"unauthorized","message":"Login required. Visit / to log in."})");
}

bool query(Request r, const char* key, char* out, size_t cap) {
    char buf[384];
    return httpd_req_get_url_query_str(r, buf, sizeof(buf)) == ESP_OK &&
           httpd_query_key_value(buf, key, out, cap) == ESP_OK;
}

bool originOk(Request r) {
    char origin[192], host[176], site[32];
    if (httpd_req_get_hdr_value_str(r, "Sec-Fetch-Site", site, sizeof(site)) == ESP_OK &&
        strcmp(site, "same-origin") && strcmp(site, "none")) return false;
    auto rc = httpd_req_get_hdr_value_str(r, "Origin", origin, sizeof(origin));
    if (rc == ESP_ERR_NOT_FOUND) return true;
    if (rc != ESP_OK || httpd_req_get_hdr_value_str(r, "Host", host, sizeof(host)) != ESP_OK) return false;
    return host[0] && !strncasecmp(origin, "http://", 7) && !strcasecmp(origin + 7, host);
}
}

namespace {
bool safeJson(View raw) {
    unsigned depth = 0, count = 0;
    bool quoted = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (!c || (quoted && static_cast<unsigned char>(c) < 32)) return false;
        if (quoted && c == '\\') {
            if (++i >= raw.size() || raw.substr(i, 5) == "u0000") return false;
        } else if (c == '"') quoted = !quoted;
        else if (!quoted) {
            if ((c == '[' || c == '{') && ++depth > 10) return false;
            if (c == ']' || c == '}') {
                if (!depth) return false;
                --depth;
            }
            if ((c == ',' || c == '[' || c == '{') && ++count > 512) return false;
        }
    }
    return !depth && !quoted;
}

bool uniqueKeys(const cJSON* j) {
    for (auto* a = j->child; a; a = a->next) {
        if (a->string) for (auto* b = a->next; b; b = b->next) if (!strcmp(a->string, b->string)) return false;
        if (a->child && !uniqueKeys(a)) return false;
    }
    return true;
}
}

WebServer::WebServer(ConfigManager* cm, SystemManagement* sm, int p) : configManager(cm), systemManager(sm), port(p) {}

WebServer::~WebServer() {
    if (server) httpd_stop(server);
    if (reboot) {
        esp_timer_stop(reboot);
        esp_timer_delete(reboot);
    }
}

bool WebServer::begin() {
    if (server) return true;
    if (!configManager || port <= 0 || port > 65535) return false;
    initDiagnostics();
    esp_timer_create_args_t timer{};
    timer.name = "http_reboot";
    timer.arg = this;
    timer.callback = [](void* arg) {
        auto* app = static_cast<WebServer*>(arg);
        if (!app->requireAc.exchange(false) || app->acOnline()) esp_restart();
    };
    if (!reboot && esp_timer_create(&timer, &reboot) != ESP_OK) return false;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = port;
    cfg.stack_size = 16384;
    cfg.max_req_hdr_len = 2048;
    cfg.max_open_sockets = std::min(7, CONFIG_LWIP_MAX_SOCKETS - 3);
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 4;
    cfg.send_wait_timeout = 4;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&server, &cfg) != ESP_OK) return false;
    httpd_uri_t ws{};
    ws.uri = "/ws";
    ws.method = HTTP_GET;
    ws.handler = frame;
    ws.user_ctx = this;
    ws.is_websocket = true;
    ws.ws_pre_handshake_cb = handshake;
    ws.ws_post_handshake_cb = connected;
    httpd_uri_t api{};
    api.uri = "/*";
    api.method = HTTP_GET;
    api.handler = dispatch;
    api.user_ctx = this;
    auto post = api;
    post.method = HTTP_POST;
    if (httpd_register_uri_handler(server, &ws) != ESP_OK || httpd_register_uri_handler(server, &api) != ESP_OK ||
        httpd_register_uri_handler(server, &post) != ESP_OK) {
        httpd_stop(server);
        server = nullptr;
        return false;
    }
    return true;
}

bool WebServer::acOnline() const {
    if (!systemManager) return false;
    const auto& state = systemManager->getGlobalState();
    return state.power_mode == POWER_MODE_AC && state.power.ac_present && state.power.bq24780s_connected &&
           state.power.last_update_time && millis() - state.power.last_update_time <= 2000;
}

esp_err_t WebServer::restart(Request r, const char* msg, unsigned seconds) {
    if (esp_timer_start_once(reboot, uint64_t(seconds) * 1000000) != ESP_OK) {
        requireAc = false;
        return message(r, 500, "Restart scheduling failed");
    }
    return message(r, 200, msg);
}

esp_err_t WebServer::dispatch(Request r) {
    httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    if (!service_memory::room(16, 4) || (r->content_len > 1024 && !service_memory::background())) {
        send(r, 503, "{\"success\":false,\"message\":\"Busy\"}");
        return ESP_FAIL;
    }
    httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(r, "Referrer-Policy", "no-referrer");
    bool consumed = r->content_len == 0;
    auto ret = self(r).route(r, View(r->uri, strcspn(r->uri, "?#")), consumed);
    return consumed ? ret : ESP_FAIL;
}

esp_err_t WebServer::route(Request r, View path, bool& consumed) {
    const bool post = r->method == HTTP_POST;
    if (!post) {
        if (r->content_len) return message(r, 400, "Unexpected request body");
        if (path == "/metrics") return systemManager ? handleMetricsRequest(r) :
            send(r, 200, "# Prometheus metrics not available in config mode\n", "text/plain; version=0.0.4; charset=utf-8");
        if (path == "/api/miot/pair" || path == "/api/miot/unbind") {
            httpd_resp_set_hdr(r, "Allow", "POST");
            return message(r, 405, "POST required");
        }
        for (const auto& a : ui_assets) if (path == a.path) {
            httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
            httpd_resp_set_type(r, a.mime);
            return httpd_resp_send(r, reinterpret_cast<const char*>(a.data), a.size);
        }
        if (path == "/api/bootstrap") return handleRoot(r, path);
    } else {
        if (!originOk(r)) return message(r, 403, "Invalid request origin");
        if (esp_timer_is_active(reboot)) return message(r, 409, "Restart pending");
    }
    const bool wizard = !systemManager && !configManager->hasWebCredentials();
    const bool authRoute = path == "/api/auth/login" || path == "/api/auth/setup" || path == "/api/auth/logout";
    if (!(post && (authRoute || (wizard && (path == "/save" || path == "/api/set-lang"))))) {
        int status = authenticate(r);
        if (status != 200) return denied(r, status);
    }
    if (!post) {
        if (path == "/api/calibration") return handleCalibration(r, nullptr);
        if (path == "/api/webhook" || path == "/api/webhook/presets" || path == "/api/webhook/test-result")
            return handleWebhook(r, path, nullptr);
        if (path == "/api/raw-files") return handleFileList(r, "/raw/");
        if (path == "/api/log-files") return handleFileList(r, "/log/");
        if (path == "/api/raw-file") return handleFileDownload(r, "/raw/");
        if (path == "/api/log-file") return handleFileDownload(r, "/log/");
        if (path == "/api/coredump") return handleCoredump(r);
        return handleApiRequest(r, path);
    }
    if (path == "/firmware") {
        auto rc = handleFirmwareUpload(r);
        consumed = rc == ESP_OK;
        return rc;
    }
    size_t limit = path == "/api/webhook" ? 12288 : path == "/save" ? 6144 : 1024;
    if (r->content_len > limit) return message(r, 413, "Request body too large");
    auto body = own(nullptr);
    if (r->content_len) {
        auto data = std::unique_ptr<char[]>(new(std::nothrow) char[r->content_len + 1]);
        if (!data) return message(r, 503, "Low memory");
        const auto deadline = now() + 10000;
        for (size_t pos = 0; pos < r->content_len;) {
            int n = httpd_req_recv(r, data.get() + pos, r->content_len - pos);
            if (n <= 0 || now() > deadline) return message(r, 408, "Incomplete request");
            pos += n;
        }
        data[r->content_len] = 0;
        consumed = true;
        if (safeJson(View(data.get(), r->content_len))) body.reset(cJSON_ParseWithOpts(data.get(), nullptr, true));
        mbedtls_platform_zeroize(data.get(), r->content_len);
        if (!cJSON_IsObject(body.get()) || !uniqueKeys(body.get())) return message(r, 400, "Invalid JSON object");
    }
    if (authRoute || path == "/api/auth/change") return auth(r, path, body.get());
    if (path == "/save" || path == "/api/calibration" || path == "/api/webhook" || path == "/api/webhook/test" || path == "/api/set-lang") {
        if (!body) return message(r, 400, "Missing request body");
        if (path == "/save") return handleSaveConfig(r, body.get());
        if (path == "/api/calibration") return handleCalibration(r, body.get());
        if (path == "/api/set-lang") {
            auto lang = text(body.get(), "lang");
            if (!is("en", lang) && !is("zh", lang)) return message(r, 400, "Invalid language");
            I18n::setLanguage(is("en", lang) ? LANG_EN : LANG_ZH);
            return send(r, 200, is("en", lang) ? R"({"success":true,"lang":"en"})" : R"({"success":true,"lang":"zh"})");
        }
        return handleWebhook(r, path, body.get());
    }
    if (path == "/api/miot/pair" || path == "/api/miot/unbind") return handleApiRequest(r, path);
    if (!systemManager) return message(r, 503, "Config mode");
    if (path == "/api/restart") {
        if (!acOnline()) return message(r, 403, "AC power required for restart");
        requireAc = true;
        return restart(r, "Device will reboot in 2 seconds", 2);
    }
    if (path == "/bms/shipmode" || path == "/bms/reset-data") {
        const bool ship = path == "/bms/shipmode";
        auto rc = message(r, 200, ship ? "请求已接收，正在进入运输模式..." : "请求已接收，正在重置电池数据...");
        EventBus::getInstance().publish(ship ? EVT_BMS_SHIPMODE_REQUEST : EVT_BMS_RESET_BATTERY_DATA, nullptr);
        return rc;
    }
    if (path == "/api/clear-tips") {
        systemManager->clearTips();
        broadcast(true, true);
        return send(r, 200, R"({"success":true})");
    }
    return message(r, 404, "Unknown route");
}
