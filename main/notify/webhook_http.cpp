#include "webhook_http.h"
#include "service_memory.h"
#include <cstring>
#include "webhook_template.h"
#include "notify_json.h"
#include "runtime.h"
#include "i18n.h"
#include "esp_http_client.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "mbedtls/ssl.h"
#include <memory>

namespace notify {
bool online() {
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip{};
    return sta && esp_netif_is_netif_up(sta) && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr;
}

static esp_err_t disableVerification(void *cfg) {
    mbedtls_ssl_conf_authmode(static_cast<mbedtls_ssl_config *>(cfg), MBEDTLS_SSL_VERIFY_NONE);
    return ESP_OK;
}

static std::string payload(const Message &m, const char *text) {
    Json json;
    auto *root = json.root();
    json.add(root, "title", m.item.title);
    json.add(root, "message", text);
    json.add(root, "level", m.level());
    json.add(root, "action", m.action());
    json.add(root, "dedup_key", m.item.dedup_key);
    json.add(root, "device", m.device);
    json.add(root, "timestamp", m.item.timestamp);
    return json.render();
}

Response send(const WebhookQueueItem_t &item, const WebhookEndpoint_t &ep, const WebhookTelemetry_t &tel) {
    service_memory::Lease lease;
    if (!lease.acquire(strncmp(ep.url, "http://", 7) != 0, 24, 6, true)) return {0, "Busy", true};
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    const char *hostname = nullptr;
    if (!sta || esp_netif_get_hostname(sta, &hostname) != ESP_OK || !hostname) hostname = "UPS";
    const std::string device(hostname);
    const Message message{item, ep, tel, device.c_str(), I18n::get(tel.ac_present ? STR_WH_AC_ON : STR_WH_AC_OFF)};
    const auto expanded = message.expand(ep.url, true);
    if (!expanded) return {0, "Webhook URL too long", false, true};
    const auto &url = *expanded;
    const auto header = authHeader(ep);
    if (!header) return {0, "Authentication header too long", false, true};
    const auto &[name, value] = *header;
    const bool post = ep.method != WH_METHOD_GET;
    std::string body;
    if (post) {
        const auto text = message.expand(*ep.message_template ? ep.message_template : "{description}", false);
        if (!text) return {0, "Webhook message too long", false, true};
        body = payload(message, text->c_str());
    }
    if (post && body.empty()) return {0, "JSON allocation failed"};
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.method = post ? HTTP_METHOD_POST : HTTP_METHOD_GET;
    cfg.disable_auto_redirect = true;
    cfg.timeout_ms = WH_HTTP_TIMEOUT;
    cfg.buffer_size_tx = std::max<size_t>(1024, url.size() + name.size() + value.size() + 512);
    if (url.compare(0, 8, "https://") == 0) {
        cfg.crt_bundle_attach = ep.verify_tls ? esp_crt_bundle_attach : disableVerification;
    } else if (url.compare(0, 7, "http://") != 0) return {0, "Invalid URL", false, true};
    auto *client = esp_http_client_init(&cfg);
    if (!client) return {0, "HTTP initialization failed"};
    std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>
        cleanup(client, esp_http_client_cleanup);
    if (!name.empty() && !value.empty() && esp_http_client_set_header(client, name.c_str(), value.c_str()) != ESP_OK)
        return {0, "Invalid authentication header"};
    if (post && esp_http_client_set_header(client, "Content-Type", "application/json") != ESP_OK)
        return {0, "HTTP header failed"};
    const auto err = esp_http_client_open(client, body.size());
    if (err != ESP_OK) return {0, esp_err_to_name(err)};
    if (post && esp_http_client_write(client, body.data(), body.size()) != static_cast<int>(body.size()))
        return {0, "HTTP write failed"};
    const auto length = esp_http_client_fetch_headers(client);
    if (length < 0) return {0, "HTTP response failed"};
    Response response{esp_http_client_get_status_code(client), {}};
    if (response.code == 204 || response.code == 304) return response;
    esp_http_client_set_timeout_ms(client, 500);
    const uint32_t start = millis();
    const size_t limit = length > 0 ? std::min<int64_t>(length, 512) : 512;
    while (response.message.size() < limit && millis() - start < WH_HTTP_TIMEOUT) {
        char buffer[64];
        const int n = esp_http_client_read(client, buffer, std::min(sizeof(buffer), limit - response.message.size()));
        if (n <= 0) break;
        response.message.append(buffer, n);
    }
    return response;
}
}
