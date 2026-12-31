#include "http_common.h"
#include "config_manager.h"
#include "esp_random.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
extern "C" {
#include "mbedtls/constant_time.h"
}
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include <algorithm>
#include <cstdio>
#include <strings.h>

using namespace web;

namespace {
constexpr int64_t ttl = 86400000;
constexpr char clearCookie[] = "UPSSESSION=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0";
}

WebServer::Session* WebServer::session(View token, bool touch) {
    if (token.size() != 32) return nullptr;
    auto t = now();
    for (auto& s : sessions) {
        if (!s.token[0]) continue;
        if (t - s.seen >= ttl) s = {};
        else if (!mbedtls_ct_memcmp(s.token, token.data(), 32)) {
            if (touch) s.seen = t;
            return &s;
        }
    }
    return nullptr;
}

WebServer::Session* WebServer::cookie(Request r) {
    char buf[1024];
    if (httpd_req_get_hdr_value_str(r, "Cookie", buf, sizeof(buf)) != ESP_OK) return nullptr;
    constexpr View key = "UPSSESSION=";
    View line(buf);
    while (!line.empty()) {
        auto end = line.find(';');
        auto part = line.substr(0, end);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.remove_prefix(1);
        if (part.substr(0, key.size()) == key) return session(part.substr(key.size()));
        if (end == View::npos) break;
        line.remove_prefix(end + 1);
    }
    return nullptr;
}

WebServer::Tracker* WebServer::tracker(Request r) {
    sockaddr_storage addr{};
    socklen_t size = sizeof(addr);
    if (getpeername(httpd_req_to_sockfd(r), reinterpret_cast<sockaddr*>(&addr), &size)) return nullptr;
    uint8_t ip[16]{};
    if (addr.ss_family == AF_INET) {
        ip[10] = ip[11] = 255;
        memcpy(ip + 12, &reinterpret_cast<sockaddr_in*>(&addr)->sin_addr, 4);
    }
#if CONFIG_LWIP_IPV6
    else if (addr.ss_family == AF_INET6) memcpy(ip, &reinterpret_cast<sockaddr_in6*>(&addr)->sin6_addr, 16);
#endif
    else return nullptr;
    const auto t = now();
    Tracker* oldest = nullptr;
    for (auto& tr : trackers) {
        if (!memcmp(tr.ip, ip, sizeof(ip))) {
            if (tr.locked > t) return nullptr;
            if (t - tr.last > 60000) tr.failures = 0;
            tr.last = t;
            return &tr;
        }
        if (tr.locked <= t && (!oldest || tr.last < oldest->last)) oldest = &tr;
    }
    if (oldest) {
        *oldest = {};
        memcpy(oldest->ip, ip, sizeof(ip));
        oldest->last = t;
    }
    return oldest;
}

bool WebServer::verify(Tracker* tr, const char* user, const char* pass) {
    uint8_t digest[32]{};
    bool ok = !mbedtls_sha256(reinterpret_cast<const unsigned char*>(pass), strlen(pass), digest, 0) &&
              configManager->hasWebPasswordHash() &&
              !mbedtls_ct_memcmp(configManager->getWebPasswordHash(), digest, sizeof(digest));
    mbedtls_platform_zeroize(digest, sizeof(digest));
    if (ok && !strcmp(user, configManager->getWebUsername())) {
        *tr = {};
        return true;
    }
    if (++tr->failures >= 5) {
        tr->locked = now() + 60000;
        tr->failures = 0;
    }
    return false;
}

int WebServer::authenticate(Request r, Peer* peer) {
    if (!configManager->hasWebCredentials() || !configManager->hasWebPasswordHash()) return 403;
    auto* s = cookie(r);
    char token[33];
    if (!s && peer && query(r, "token", token, sizeof(token))) s = session(token);
    if (s) {
        if (peer) memcpy(peer->token, s->token, sizeof(s->token));
        return 200;
    }
    char header[160];
    if (httpd_req_get_hdr_value_str(r, "Authorization", header, sizeof(header)) != ESP_OK ||
        strncasecmp(header, "Basic ", 6)) return 401;
    auto* tr = tracker(r);
    if (!tr) return 429;
    char decoded[100]{};
    size_t n = 0;
    int rc = mbedtls_base64_decode(reinterpret_cast<unsigned char*>(decoded), sizeof(decoded) - 1, &n,
                                    reinterpret_cast<const unsigned char*>(header + 6), strlen(header + 6));
    mbedtls_platform_zeroize(header, sizeof(header));
    char* colon = !rc && !memchr(decoded, 0, n) ? strchr(decoded, ':') : nullptr;
    if (colon) *colon++ = 0;
    bool ok = colon && credentials(decoded, colon) && verify(tr, decoded, colon);
    mbedtls_platform_zeroize(decoded, sizeof(decoded));
    return ok ? 200 : 401;
}

esp_err_t WebServer::auth(Request r, View path, const cJSON* body) {
    if (path == "/api/auth/logout") {
        if (auto* s = cookie(r)) *s = {};
        broadcast(false, false);
        httpd_resp_set_hdr(r, "Set-Cookie", clearCookie);
        return message(r, 200, "Logged out");
    }
    bool login = path == "/api/auth/login";
    bool setup = path == "/api/auth/setup";
    if (setup && configManager->hasWebCredentials()) return message(r, 403, "Credentials already configured");
    if (login && !configManager->hasWebCredentials()) return denied(r, 403);
    const char* user = text(body, "username");
    const char* pass = text(body, "password");
    if (!user || !pass) return message(r, 400, "Missing username or password");
    if (login) {
        auto* tr = tracker(r);
        if (!tr) return denied(r, 429);
        if (!verify(tr, user, pass)) return message(r, 401, "Invalid username or password");
    } else {
        if (!credentials(user, pass)) return message(r, 400, "Username 1-32 bytes, password 8-64 bytes");
        if (!configManager->setWebCredentials(user, pass)) return message(r, 500, "Failed to store credentials");
        ++generation;
        for (auto& s : sessions) s = {};
        for (auto& tr : trackers) tr = {};
        broadcast(false, false);
        if (!setup) {
            httpd_resp_set_hdr(r, "Set-Cookie", clearCookie);
            return message(r, 200, "Credentials updated, please re-login");
        }
    }
    auto* slot = &sessions[0];
    for (auto& s : sessions) if (!s.token[0] || s.seen < slot->seen) slot = &s;
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        slot->token[2*i] = hex[bytes[i] >> 4];
        slot->token[2*i+1] = hex[bytes[i] & 15];
    }
    slot->seen = now();
    char value[112];
    snprintf(value, sizeof(value), "UPSSESSION=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=86400", slot->token);
    httpd_resp_set_hdr(r, "Set-Cookie", value);
    return message(r, 200, login ? "Logged in" : "Credentials saved");
}
