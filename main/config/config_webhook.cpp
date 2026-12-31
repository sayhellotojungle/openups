#include "config_manager.h"
#include "webhook_presets.h"
#include "i18n.h"
#include "cJSON.h"
#include "esp_spiffs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <sys/stat.h>
#include <unistd.h>

extern SemaphoreHandle_t g_spiffs_mutex;

namespace {
constexpr auto mainFile = "/spiffs/webhook_cfg.json";
constexpr auto backup = "/spiffs/webhook_cfg.json.bak";
constexpr auto tempFile = "/spiffs/webhook_cfg.json.tmp";
constexpr auto label = "spiffs";
constexpr size_t maxBytes = 32768;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
struct FileLock {
    SemaphoreHandle_t sem = g_spiffs_mutex;
    bool ok = !sem || xSemaphoreTake(sem, pdMS_TO_TICKS(100)) == pdTRUE;
    ~FileLock() { if (ok && sem) xSemaphoreGive(sem); }
};

struct Reader {
    cJSON* obj;
    bool ok = true;
    bool flag(const char* key, bool fallback = false) {
        auto v = cJSON_GetObjectItemCaseSensitive(obj, key);
        if (!v) return fallback;
        if (!cJSON_IsBool(v)) ok = false;
        return cJSON_IsTrue(v);
    }
    double number(const char* key, double fallback = 0) {
        auto v = cJSON_GetObjectItemCaseSensitive(obj, key);
        if (!v) return fallback;
        if (!cJSON_IsNumber(v) || !std::isfinite(v->valuedouble)) {
            ok = false;
            return fallback;
        }
        return v->valuedouble;
    }
    uint32_t integer(const char* key, uint32_t fallback = 0, uint32_t max = 255) {
        double n = number(key, fallback);
        if (n >= 0 && n <= max && floor(n) == n) return static_cast<uint32_t>(n);
        ok = false;
        return fallback;
    }
    template<size_t N> void text(const char* key, char (&out)[N]) {
        auto v = cJSON_GetObjectItemCaseSensitive(obj, key);
        if (!v) return;
        if (!cJSON_IsString(v) || strlen(v->valuestring) >= N) ok = false;
        else strcpy(out, v->valuestring);
    }
};

bool decode(cJSON* root, WebhookConfig_t& out) {
    if (!cJSON_IsObject(root)) return false;
    memset(&out, 0, sizeof(out));
    Reader r{root};
    out.config_version = r.integer("config_version", WH_CONFIG_VERSION, UINT16_MAX);
    out.global_enabled = r.flag("global_enabled");
    auto list = cJSON_GetObjectItemCaseSensitive(root, "endpoints");
    if (!r.ok || !cJSON_IsArray(list)) return false;
    cJSON* obj;
    cJSON_ArrayForEach(obj, list) {
        if (!cJSON_IsObject(obj) || out.endpoint_count >= WH_MAX_ENDPOINTS) return false;
        auto& ep = out.endpoints[out.endpoint_count++];
        Reader e{obj};
        ep.enabled = e.flag("enabled");
        ep.verify_tls = e.flag("verify_tls", true);
        ep.method = e.integer("method", WH_METHOD_POST);
        ep.cooldown_ms = e.integer("cooldown_ms", WH_DEFAULT_COOLDOWN, UINT32_MAX);
        e.text("name", ep.name);
        e.text("url", ep.url);
        e.text("auth_token", ep.auth_token);
        e.text("device_key", ep.device_key);
        e.text("auth_header", ep.auth_header);
        e.text("message_template", ep.message_template);
        auto items = cJSON_GetObjectItemCaseSensitive(obj, "triggers");
        if (!e.ok || (items && !cJSON_IsArray(items))) return false;
        cJSON* item;
        cJSON_ArrayForEach(item, items) {
            if (!cJSON_IsObject(item) || ep.trigger_count >= WH_MAX_TRIGGERS) return false;
            auto& t = ep.triggers[ep.trigger_count++];
            Reader v{item};
            t.enabled = v.flag("enabled");
            t.alert_level = v.integer("alert_level");
            t.condition.trigger_type = v.integer("trigger_type");
            t.condition.source = v.integer("source");
            t.condition.compare_op = v.integer("compare_op");
            t.condition.threshold = v.number("threshold");
            v.text("dedup_key", t.dedup_key);
            v.text("title", t.title);
            v.text("description", t.description);
            if (!v.ok) return false;
        }
    }
    return true;
}

bool encode(cJSON* root, const WebhookConfig_t& cfg) {
    if (!root || !cJSON_AddNumberToObject(root, "config_version", cfg.config_version) ||
        !cJSON_AddBoolToObject(root, "global_enabled", cfg.global_enabled)) return false;
    auto list = cJSON_AddArrayToObject(root, "endpoints");
    if (!list) return false;
    for (unsigned i = 0; i < cfg.endpoint_count; ++i) {
        const auto& ep = cfg.endpoints[i];
        auto obj = cJSON_CreateObject();
        if (!obj || !cJSON_AddItemToArray(list, obj) ||
            !cJSON_AddBoolToObject(obj, "enabled", ep.enabled) ||
            !cJSON_AddBoolToObject(obj, "verify_tls", ep.verify_tls) ||
            !cJSON_AddNumberToObject(obj, "method", ep.method) ||
            !cJSON_AddNumberToObject(obj, "cooldown_ms", ep.cooldown_ms) ||
            !cJSON_AddStringToObject(obj, "name", ep.name) || !cJSON_AddStringToObject(obj, "url", ep.url) ||
            !cJSON_AddStringToObject(obj, "auth_token", ep.auth_token) ||
            !cJSON_AddStringToObject(obj, "device_key", ep.device_key) ||
            !cJSON_AddStringToObject(obj, "auth_header", ep.auth_header) ||
            !cJSON_AddStringToObject(obj, "message_template", ep.message_template)) return false;
        auto items = cJSON_AddArrayToObject(obj, "triggers");
        if (!items) return false;
        for (unsigned j = 0; j < ep.trigger_count; ++j) {
            const auto& t = ep.triggers[j];
            auto item = cJSON_CreateObject();
            if (!item || !cJSON_AddItemToArray(items, item) ||
                !cJSON_AddBoolToObject(item, "enabled", t.enabled) ||
                !cJSON_AddNumberToObject(item, "alert_level", t.alert_level) ||
                !cJSON_AddNumberToObject(item, "trigger_type", t.condition.trigger_type) ||
                !cJSON_AddNumberToObject(item, "source", t.condition.source) ||
                !cJSON_AddNumberToObject(item, "compare_op", t.condition.compare_op) ||
                !cJSON_AddNumberToObject(item, "threshold", t.condition.threshold) ||
                !cJSON_AddStringToObject(item, "dedup_key", t.dedup_key) ||
                !cJSON_AddStringToObject(item, "title", t.title) ||
                !cJSON_AddStringToObject(item, "description", t.description)) return false;
        }
    }
    return true;
}

enum class FileState { Missing, Invalid, Error, Valid };
FileState parse(const char* path, WebhookConfig_t& cfg, const char* expected = nullptr) {
    struct stat st{};
    if (stat(path, &st)) return errno == ENOENT ? FileState::Missing : FileState::Error;
    if (st.st_size <= 0 || size_t(st.st_size) > maxBytes) return FileState::Invalid;
    size_t len = st.st_size;
    auto data = std::unique_ptr<char[]>(new(std::nothrow) char[len + 1]);
    if (!data) return FileState::Error;
    FILE* f = fopen(path, "rb");
    if (!f) return FileState::Error;
    size_t got = fread(data.get(), 1, len, f);
    if (fclose(f) || got != len) return FileState::Error;
    if (memchr(data.get(), 0, len)) return FileState::Invalid;
    data[len] = 0;
    if (expected && strcmp(data.get(), expected)) return FileState::Invalid;
    Json root(cJSON_ParseWithOpts(data.get(), nullptr, true), cJSON_Delete);
    return decode(root.get(), cfg) ? FileState::Valid : FileState::Invalid;
}
bool removeIfPresent(const char* path) {
    return unlink(path) == 0 || errno == ENOENT;
}
bool writeTemp(const char* text) {
    auto f = fopen(tempFile, "wb");
    if (!f) return false;
    size_t len = strlen(text);
    bool ok = fwrite(text, 1, len, f) == len && !fflush(f) && !fsync(fileno(f));
    return fclose(f) == 0 && ok;
}
template<size_t N> bool bounded(const char (&s)[N]) { return memchr(s, 0, N); }
}

bool ConfigManager::clearWebhookFiles() {
    FileLock lock;
    if (!lock.ok || !esp_spiffs_mounted(label)) return false;
    bool ok = true;
    for (auto path : {mainFile, backup, tempFile}) ok &= removeIfPresent(path);
    return ok;
}

bool ConfigManager::loadWebhookConfig(WebhookConfig_t& cfg) {
    FileLock lock;
    if (!lock.ok || resetPending || !esp_spiffs_mounted(label)) return false;
    auto scratch = std::unique_ptr<WebhookConfig_t>(new(std::nothrow) WebhookConfig_t);
    if (!scratch) return false;
    for (auto path : {mainFile, backup}) {
        auto state = parse(path, *scratch);
        if (state == FileState::Error) return false;
        if (state != FileState::Valid || !validateWebhookConfig(*scratch)) continue;
        cfg = *scratch;
        if (path != mainFile && removeIfPresent(mainFile)) rename(path, mainFile);
        return true;
    }
    return false;
}

bool ConfigManager::saveWebhookConfig(const WebhookConfig_t& cfg) {
    if (!validateWebhookConfig(cfg)) return false;
    Json root(cJSON_CreateObject(), cJSON_Delete);
    if (!encode(root.get(), cfg)) return false;
    std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(root.get()), cJSON_free);
    root.reset();
    if (!text || strlen(text.get()) > maxBytes) return false;
    auto scratch = std::unique_ptr<WebhookConfig_t>(new(std::nothrow) WebhookConfig_t);
    FileLock lock;
    size_t total, used;
    if (!scratch || !lock.ok || resetPending || !esp_spiffs_mounted(label) || esp_spiffs_info(label, &total, &used) != ESP_OK ||
        used + strlen(text.get()) + 4096 > total) return false;
    auto state = parse(mainFile, *scratch);
    if (state == FileState::Error) return false;
    bool goodMain = state == FileState::Valid && validateWebhookConfig(*scratch);
    if (!goodMain) {
        auto prior = parse(backup, *scratch);
        if (prior == FileState::Error) return false;
    }
    if (!writeTemp(text.get()) || parse(tempFile, *scratch, text.get()) != FileState::Valid || !validateWebhookConfig(*scratch)) {
        unlink(tempFile);
        return false;
    }
    if (goodMain) {
        if (!removeIfPresent(backup) || rename(mainFile, backup)) return false;
    } else if (state != FileState::Missing && !removeIfPresent(mainFile)) return false;
    return rename(tempFile, mainFile) == 0;
}

void ConfigManager::loadWebhookDefaults(WebhookConfig_t& cfg) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    memset(&cfg, 0, sizeof(cfg));
    cfg.config_version = WH_CONFIG_VERSION;
    cfg.endpoint_count = 1;
    for (auto& ep : cfg.endpoints) {
        ep.cooldown_ms = WH_DEFAULT_COOLDOWN;
        ep.verify_tls = true;
        ep.method = WH_METHOD_POST;
    }
    auto& ep = cfg.endpoints[0];
    strcpy(ep.name, "standard");
    for (auto id : {WH_P_AC_OFF, WH_P_BMS_FAULT, WH_P_SOC_LOW})
        applyPreset(ep.triggers[ep.trigger_count++], id, current.bms.cell_count, current.bms.chemistry);
}

bool ConfigManager::validateWebhookConfig(const WebhookConfig_t& cfg, char* reason) {
    auto fail = [reason](StrId id, unsigned index = 0) {
        if (reason) snprintf(reason, 64, I18n::get(id), index + 1);
        return false;
    };
    if (cfg.config_version != WH_CONFIG_VERSION) return fail(STR_WH_V_VERSION);
    if (cfg.endpoint_count > WH_MAX_ENDPOINTS) return fail(STR_WH_V_ENDPOINT_COUNT);
    for (unsigned i = 0; i < cfg.endpoint_count; ++i) {
        const auto& ep = cfg.endpoints[i];
        if (!bounded(ep.name) || !bounded(ep.url) || !bounded(ep.auth_token) || !bounded(ep.device_key) ||
            !bounded(ep.auth_header) || !bounded(ep.message_template)) return fail(STR_WH_V_URL_SCHEME, i);
        if (ep.enabled && !*ep.url) return fail(STR_WH_V_URL_EMPTY, i);
        if (ep.enabled && strncmp(ep.url, "https://", 8) && strncmp(ep.url, "http://", 7)) return fail(STR_WH_V_URL_SCHEME, i);
        if (ep.method > WH_METHOD_GET) return fail(STR_WH_V_METHOD, i);
        if (ep.cooldown_ms < 10000) return fail(STR_WH_V_COOLDOWN, i);
        if (ep.trigger_count > WH_MAX_TRIGGERS) return fail(STR_WH_V_TRIGGER_COUNT, i);
        for (unsigned j = 0; j < ep.trigger_count; ++j) {
            const auto& t = ep.triggers[j];
            const auto& c = t.condition;
            if (!bounded(t.dedup_key) || !bounded(t.title) || !bounded(t.description) ||
                !std::isfinite(c.threshold)) return fail(STR_WH_V_SOURCE_VALUE, i);
            if (c.trigger_type > WH_TRIGGER_STATE) return fail(STR_WH_V_TRIGGER_TYPE, i);
            if (c.compare_op > WH_CMP_NE) return fail(STR_WH_V_CMP_OP, i);
            if (c.trigger_type == WH_TRIGGER_VALUE) {
                if (c.compare_op != WH_CMP_GT && c.compare_op != WH_CMP_LT) return fail(STR_WH_V_VALUE_OP, i);
                if (c.source >= WH_VALUE_SOURCE_MAX) return fail(STR_WH_V_SOURCE_VALUE, i);
            } else {
                if (c.compare_op != WH_CMP_EQ && c.compare_op != WH_CMP_NE && c.compare_op != WH_CMP_CHANGE)
                    return fail(STR_WH_V_STATE_OP, i);
                if (c.source >= WH_STATE_SOURCE_MAX) return fail(STR_WH_V_SOURCE_STATE, i);
            }
            if (t.alert_level > WH_LEVEL_CRITICAL) return fail(STR_WH_V_LEVEL, i);
        }
    }
    return true;
}
