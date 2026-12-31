#pragma once
#include "webhook_logic.h"
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace notify {
using Field = std::pair<std::string_view, std::string_view>;

inline std::optional<std::string> renderTemplate(std::string_view text, std::initializer_list<Field> fields,
                                                 size_t limit, bool url = false) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    while (!text.empty()) {
        auto part = text.substr(0, 1);
        size_t consumed = 1;
        if (text.front() == '{') {
            for (const auto &[key, value] : fields) {
                if (text.substr(0, key.size()) != key) continue;
                part = value;
                consumed = key.size();
                break;
            }
        }
        text.remove_prefix(consumed);
        for (unsigned char c : part) {
            if (url && consumed == 1 && (c == '\r' || c == '\n')) continue;
            if (!url || consumed == 1 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
                if (out.size() == limit) return std::nullopt;
                out += c;
            } else {
                if (limit - out.size() < 3) return std::nullopt;
                out += '%';
                out += hex[c >> 4];
                out += hex[c & 15];
            }
        }
    }
    return out;
}

inline void stripLines(std::string &s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '\n' || c == '\r'; }), s.end());
}

inline std::optional<std::pair<std::string, std::string>> authHeader(const WebhookEndpoint_t &ep) {
    const std::string spec(ep.auth_header);
    auto trim = [](std::string text) {
        stripLines(text);
        text.erase(0, text.find_first_not_of(" \t"));
        text.erase(text.find_last_not_of(" \t") + 1);
        return text;
    };
    const auto colon = spec.find(':');
    auto name = trim(spec.substr(0, colon));
    auto value = renderTemplate(colon == spec.npos ? "{token}" : trim(spec.substr(colon + 1)),
                                {{"{token}", ep.auth_token}, {"{key}", ep.device_key}}, 256);
    if (!value) return std::nullopt;
    stripLines(*value);
    return std::make_pair(std::move(name), std::move(*value));
}

struct Message {
    const WebhookQueueItem_t &item;
    const WebhookEndpoint_t &ep;
    const WebhookTelemetry_t &tel;
    const char *device;
    const char *ac;
    const char *action() const { return item.action == WH_ACTION_RESOLVE ? "resolve" : "trigger"; }
    const char *level() const {
        return item.alert_level == WH_LEVEL_CRITICAL ? "critical" : item.alert_level == WH_LEVEL_WARNING ? "warning" : "info";
    }
    std::optional<std::string> expand(std::string_view text, bool url) const {
        auto decimal = [](float value) {
            char buffer[48];
            std::snprintf(buffer, sizeof(buffer), "%.1f", value);
            return std::string(buffer);
        };
        return renderTemplate(text, {
            {"{title}", item.title}, {"{description}", item.message}, {"{level}", level()},
            {"{device}", device}, {"{dedup_key}", item.dedup_key}, {"{action}", action()},
            {"{timestamp}", std::to_string(item.timestamp)}, {"{token}", ep.auth_token},
            {"{key}", ep.device_key}, {"{soc}", decimal(tel.soc)}, {"{voltage}", std::to_string(tel.voltage)},
            {"{current}", std::to_string(tel.current)}, {"{temperature}", decimal(tel.temperature)},
            {"{ac}", ac}, {"{soh}", decimal(tel.soh)}
        }, url ? 1024 : 512, url);
    }
};
}
