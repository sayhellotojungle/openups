#include "http_common.h"
#include "config_manager.h"
#include "webhook_manager.h"
#include "webhook_presets.h"
#include "i18n.h"
#include <cfloat>
#include <cstdio>
#include <new>

#include <atomic>
extern std::atomic<WebhookManager*> publishedWebhook;
using namespace web;

namespace {
struct Reader {
    const cJSON* obj;
    bool ok = true;
    bool flag(const char* key, bool fallback = false) {
        auto* v = get(obj, key);
        if (!v) return fallback;
        if (!cJSON_IsBool(v)) ok = false;
        return cJSON_IsTrue(v);
    }
    unsigned integer(const char* key, unsigned fallback = 0, unsigned max = 255) {
        auto* v = get(obj, key);
        if (!v) return fallback;
        if (number(v, 0, max)) return static_cast<unsigned>(v->valuedouble);
        ok = false;
        return fallback;
    }
    template<size_t N> void str(const char* key, char (&dst)[N], const char* clear = nullptr) {
        if (clear && flag(clear)) {
            memset(dst, 0, N);
            return;
        }
        if (!get(obj, key)) return;
        auto* value = text(obj, key);
        if (!value || strlen(value) >= N) ok = false;
        else if (!clear || (*value && strcmp(value, "***"))) strlcpy(dst, value, N);
    }
};

bool merge(const cJSON* body, WebhookConfig_t& cfg) {
    Reader root{body};
    cfg.config_version = WH_CONFIG_VERSION;
    cfg.global_enabled = root.flag("global_enabled", cfg.global_enabled);
    auto* endpoints = get(body, "endpoints");
    if (!endpoints) return root.ok && get(body, "global_enabled");
    if (!root.ok || !cJSON_IsArray(endpoints) || cJSON_GetArraySize(endpoints) > WH_MAX_ENDPOINTS) return false;
    unsigned count = 0;
    for (auto* e = endpoints->child; e; e = e->next) {
        if (!cJSON_IsObject(e)) return false;
        Reader src{e};
        auto& dest = cfg.endpoints[count];
        if (count >= cfg.endpoint_count) {
            dest = {};
            dest.cooldown_ms = WH_DEFAULT_COOLDOWN;
            dest.verify_tls = true;
        }
        ++count;
        dest.enabled = src.flag("enabled", dest.enabled);
        dest.verify_tls = src.flag("verify_tls", dest.verify_tls);
        dest.method = src.integer("method", dest.method);
        dest.cooldown_ms = src.integer("cooldown_ms", dest.cooldown_ms, UINT32_MAX);
        src.str("name", dest.name);
        if (const char* url=text(e,"url"); url && strcmp(url,dest.url)) {
            const auto retained=[&](const char* key,const char* clear,const char* old) {
                const char* value=text(e,key);
                return *old && !src.flag(clear) && (!value || !*value || !strcmp(value,"***"));
            };
            if (retained("auth_token","clear_token",dest.auth_token) || retained("device_key","clear_key",dest.device_key)) return false;
            if (const char* header=text(e,"auth_header"); header && strchr(header,':') && !strcmp(header,dest.auth_header)) {
                View value=strchr(header,':')+1;
                while (!value.empty() && (value.front()==' ' || value.front()=='\t')) value.remove_prefix(1);
                if (value!="{token}" && value!="{key}" && value!="Bearer {token}" && value!="Basic {token}") return false;
            }
            dest.auth_header[0]=0;
        }
        src.str("url", dest.url);
        src.str("auth_header", dest.auth_header);
        src.str("message_template", dest.message_template);
        src.str("auth_token", dest.auth_token, "clear_token");
        src.str("device_key", dest.device_key, "clear_key");
        if (!src.ok || strpbrk(dest.url, "\r\n") || strpbrk(dest.auth_header, "\r\n") ||
            strpbrk(dest.auth_token, "\r\n") || strpbrk(dest.device_key, "\r\n")) return false;
        auto* triggers = get(e, "triggers");
        if (!triggers) continue;
        if (!cJSON_IsArray(triggers) || cJSON_GetArraySize(triggers) > WH_MAX_TRIGGERS) return false;
        memset(dest.triggers, 0, sizeof(dest.triggers));
        dest.trigger_count = 0;
        for (auto* item = triggers->child; item; item = item->next) {
            if (!cJSON_IsObject(item)) return false;
            auto& t = dest.triggers[dest.trigger_count++];
            Reader tr{item};
            t.enabled = tr.flag("enabled");
            t.alert_level = tr.integer("alert_level");
            t.condition.trigger_type = tr.integer("trigger_type");
            t.condition.source = tr.integer("source");
            t.condition.compare_op = tr.integer("compare_op");
            if (auto* v = get(item, "threshold")) {
                if (!number(v, -FLT_MAX, FLT_MAX, false)) return false;
                t.condition.threshold = v->valuedouble;
            }
            tr.str("dedup_key", t.dedup_key);
            tr.str("title", t.title);
            tr.str("description", t.description);
            if (!tr.ok) return false;
        }
    }
    for (unsigned i = count; i < WH_MAX_ENDPOINTS; ++i) cfg.endpoints[i] = {};
    cfg.endpoint_count = count;
    return true;
}

void render(cJSON* root, const WebhookConfig_t& cfg, WebhookManager& manager) {
    add(root, "global_enabled", cfg.global_enabled);
    add(root, "endpoint_count", cfg.endpoint_count);
    auto* list = array(root, "endpoints");
    for (int i = 0; i < cfg.endpoint_count && i < WH_MAX_ENDPOINTS; ++i) {
        const auto& ep = cfg.endpoints[i];
        auto* j = append(list);
        add(j, "enabled", ep.enabled);
        add(j, "verify_tls", ep.verify_tls);
        add(j, "method", ep.method);
        add(j, "name", ep.name);
        add(j, "url", ep.url);
        add(j, "auth_token", ep.auth_token[0] ? "***" : "");
        add(j, "device_key", ep.device_key[0] ? "***" : "");
        add(j, "auth_header", ep.auth_header);
        add(j, "cooldown_ms", ep.cooldown_ms);
        add(j, "message_template", ep.message_template);
        add(j, "trigger_count", ep.trigger_count);
        auto* triggers = array(j, "triggers");
        for (int k = 0; k < ep.trigger_count && k < WH_MAX_TRIGGERS; ++k) {
            const auto& t = ep.triggers[k];
            auto* v = append(triggers);
            add(v, "enabled", t.enabled);
            add(v, "alert_level", t.alert_level);
            add(v, "trigger_type", t.condition.trigger_type);
            add(v, "source", t.condition.source);
            add(v, "compare_op", t.condition.compare_op);
            add(v, "threshold", t.condition.threshold);
            add(v, "dedup_key", t.dedup_key);
            add(v, "title", t.title);
            add(v, "description", t.description);
        }
        WebhookEndpointStats_t stats{};
        if (manager.getEndpointStats(i, stats)) {
            add(j, "total_sent", stats.total_sent);
            add(j, "total_failed", stats.total_failed);
            add(j, "total_resolved", stats.total_resolved);
            add(j, "last_success", stats.last_success);
        }
    }
}
}

esp_err_t WebServer::handleWebhook(Request r, View path, const cJSON* body) {
    auto *webhookManager = publishedWebhook.load();
    if (!webhookManager) return message(r, 503, I18n::get(STR_WH_NOT_INIT));
    auto doc = own(cJSON_CreateObject());
    auto* root = doc.get();
    if (path == "/api/webhook/presets") {
        Configuration s{};
        BMS_Config_t b{};
        Power_Config_t power{};
        configManager->snapshotConfigurations(s, b, power);
        auto* a = array(root, "presets");
        for (unsigned i = 0; i < getWebhookPresetCount(); ++i) {
            auto* p = getWebhookPreset(i);
            if (!p) continue;
            auto* j = append(a);
            add(j, "id", p->id);
            add(j, "trigger_type", p->trigger_type);
            add(j, "source", p->source);
            add(j, "compare_op", p->compare_op);
            add(j, "threshold", resolvePresetThreshold(p, b.cell_count, b.chemistry));
            add(j, "alert_level", p->alert_level);
            add(j, "title", I18n::get(static_cast<StrId>(p->title_id)));
            add(j, "dedup_key", p->dedup_key);
        }
    } else if (path == "/api/webhook/test") {
        auto* v = get(body, "endpoint_index");
        if (v && !number(v, 0, WH_MAX_ENDPOINTS - 1)) return message(r, 400, I18n::get(STR_WH_INVALID_INDEX));
        std::string msg;
        bool queued = webhookManager->sendTestNow(v ? v->valueint : 0, msg);
        add(root, "success", queued);
        add(root, "queued", queued);
        add(root, "message", msg.c_str());
    } else if (path == "/api/webhook/test-result") {
        char idx[8] = "0";
        if (httpd_req_get_url_query_len(r) && (!query(r, "endpoint_index", idx, sizeof(idx)) || strlen(idx) != 1 ||
            idx[0] < '0' || idx[0] >= '0' + WH_MAX_ENDPOINTS)) return message(r, 400, I18n::get(STR_WH_INVALID_INDEX));
        int code = 0;
        uint32_t done = 0;
        bool pendingTest = false, success = false;
        char msg[96]{};
        bool found = webhookManager->getTestResult(idx[0] - '0', pendingTest, success, code, done, msg, sizeof(msg));
        add(root, "found", found);
        add(root, "in_progress", pendingTest);
        add(root, "success", success);
        add(root, "http_code", code);
        add(root, "done_ms", done);
        add(root, "message", msg);
    } else {
        std::unique_ptr<WebhookConfig_t> cfg(new(std::nothrow) WebhookConfig_t(webhookManager->getConfig()));
        if (!cfg) return message(r, 503, "Low memory");
        if (!body) render(root, *cfg, *webhookManager);
        else {
            if (!merge(body, *cfg)) return message(r, 400, I18n::get(STR_WH_VALIDATE_FAIL));
            char reason[64]{};
            if (!webhookManager->updateConfig(*cfg, reason)) {
                if (!reason[0]) return message(r, 500, I18n::get(STR_WH_SAVE_FAIL));
                char error[152];
                snprintf(error, sizeof(error), "%s: %s", I18n::get(STR_WH_VALIDATE_FAIL), reason);
                return message(r, 400, error);
            }
            return message(r, 200, I18n::get(STR_WH_SAVED));
        }
    }
    return json(r, root);
}
