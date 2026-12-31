#include "http_common.h"
#include "service_memory.h"
#include "config_manager.h"
#include <cstdlib>
#include <new>

using namespace web;

namespace {
esp_err_t push(httpd_handle_t server, int fd, char* data) {
    httpd_ws_frame_t packet{};
    packet.type = HTTPD_WS_TYPE_TEXT;
    packet.payload = reinterpret_cast<uint8_t*>(data);
    packet.len = strlen(data);
    return httpd_ws_send_frame_async(server, fd, &packet);
}
}

esp_err_t WebServer::handshake(Request r) {
    if (!originOk(r) || r->content_len) {
        message(r, 403, "Invalid WebSocket request");
        return ESP_FAIL;
    }
    auto& app = self(r);
    Peer client{};
    int status = app.authenticate(r, &client);
    if (status != 200) {
        denied(r, status);
        return ESP_FAIL;
    }
    client.expires = now() + 86400000;
    client.generation = app.generation;
    r->sess_ctx = new(std::nothrow) Peer(client);
    if (!r->sess_ctx) return ESP_FAIL;
    r->free_ctx = [](void* ctx) { delete static_cast<Peer*>(ctx); };
    return ESP_OK;
}

esp_err_t WebServer::connected(Request r) {
    auto doc = own(self(r).telemetry("/ws"));
    auto* data = cJSON_PrintUnformatted(doc.get());
    if (!data) return ESP_FAIL;
    auto rc = push(r->handle, httpd_req_to_sockfd(r), data);
    cJSON_free(data);
    return rc;
}

bool WebServer::valid(Peer* peer, bool touch) {
    if (!peer || peer->generation != generation || !configManager->hasWebPasswordHash()) return false;
    return peer->token[0] ? session(peer->token, touch) != nullptr : now() < peer->expires;
}

esp_err_t WebServer::frame(Request r) {
    if (!r->sess_ctx) return message(r, 400, "WebSocket upgrade required");
    auto& app = self(r);
    if (!app.valid(static_cast<Peer*>(r->sess_ctx), true)) return ESP_FAIL;
    uint8_t buf[125];
    httpd_ws_frame_t packet{};
    packet.payload = buf;
    if (httpd_ws_recv_frame(r, &packet, sizeof(buf)) != ESP_OK) return ESP_FAIL;
    if (packet.type == HTTPD_WS_TYPE_PONG) return ESP_OK;
    if (packet.type != HTTPD_WS_TYPE_TEXT || packet.len > 64) return ESP_FAIL;
    if (packet.len == 3 && !memcmp(buf, "get", 3)) app.broadcast(true, false);
    return ESP_OK;
}

void WebServer::broadcast(bool transmit, bool force) {
    auto t = now();
    if (transmit && !force && lastPush && t - lastPush < 1000) return;
    if (transmit && !service_memory::background()) transmit = false;
    int clients[7];
    size_t count = 7;
    if (httpd_get_client_list(server, &count, clients) != ESP_OK) return;
    char* data = nullptr;
    for (size_t i = 0; i < count; ++i) {
        int fd = clients[i];
        if (httpd_ws_get_fd_info(server, fd) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
        if (!valid(static_cast<Peer*>(httpd_sess_get_ctx(server, fd)), false)) {
            httpd_sess_trigger_close(server, fd);
            continue;
        }
        if (!transmit) continue;
        if (!data) {
            auto doc = own(telemetry("/ws"));
            data = cJSON_PrintUnformatted(doc.get());
            if (!data) return;
            lastPush = t;
        }
        if (push(server, fd, data) != ESP_OK) httpd_sess_trigger_close(server, fd);
    }
    cJSON_free(data);
}

void WebServer::notifyClients(bool force) {
    if (!server) return;
    if (force) forcePush = true;
    if (pending.exchange(true)) return;
    if (httpd_queue_work(server, [](void* arg) {
        auto& app = *static_cast<WebServer*>(arg);
        app.pending = false;
        app.broadcast(true, app.forcePush.exchange(false));
    }, this) != ESP_OK) pending = false;
}

void WebServer::cleanupWsClients() {
    if (server) httpd_queue_work(server, [](void* arg) {
        static_cast<WebServer*>(arg)->broadcast(false, false);
    }, this);
}
