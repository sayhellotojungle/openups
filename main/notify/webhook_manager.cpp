#include "webhook_manager.h"
#include "webhook_http.h"
#include "service_memory.h"
#include "config_manager.h"
#include "runtime.h"
#include "i18n.h"
#include <cstdio>
#include <memory>
#include <new>

WebhookManager::WebhookManager(ConfigManager &mgr) : configManager_(mgr) {}

WebhookManager::~WebhookManager() {
    if (worker_) {
        stopping_ = true;
        WebhookQueueItem_t end{};
        xQueueSendToFront(queue_, &end, 0);
        xSemaphoreTake(stopped_, portMAX_DELAY);
    }
    if (queue_) vQueueDelete(queue_);
    if (stopped_) vSemaphoreDelete(stopped_);
}

bool WebhookManager::begin() {
    if (worker_) return true;
    if (!loadConfig()) loadDefaults();
    if (!queue_) queue_ = xQueueCreate(WH_QUEUE_SIZE, sizeof(WebhookQueueItem_t));
    if (!stopped_) stopped_ = xSemaphoreCreateBinary();
    if (!queue_ || !stopped_) return false;
    return xTaskCreatePinnedToCore(run, "webhook_task", WH_TASK_STACK_SIZE, this, WH_TASK_PRIORITY, &worker_, 0) == pdPASS;
}

bool WebhookManager::loadConfig() {
    std::lock_guard storage(storage_);
    std::unique_ptr<WebhookConfig_t> cfg(new (std::nothrow) WebhookConfig_t{});
    if (!cfg || !configManager_.loadWebhookConfig(*cfg)) return false;
    install(*cfg);
    return true;
}

void WebhookManager::loadDefaults() {
    std::lock_guard storage(storage_);
    std::unique_ptr<WebhookConfig_t> cfg(new (std::nothrow) WebhookConfig_t{});
    if (cfg) {
        configManager_.loadWebhookDefaults(*cfg);
        install(*cfg);
    }
}

WebhookConfig_t WebhookManager::getConfig() const {
    std::lock_guard guard(mutex_);
    return config_;
}

bool WebhookManager::saveConfig() {
    std::lock_guard storage(storage_);
    std::unique_ptr<WebhookConfig_t> cfg(new (std::nothrow) WebhookConfig_t(getConfig()));
    return cfg && configManager_.saveWebhookConfig(*cfg);
}

bool WebhookManager::updateConfig(const WebhookConfig_t &cfg, char *reason) {
    std::lock_guard storage(storage_);
    if (!configManager_.validateWebhookConfig(cfg, reason) || !configManager_.saveWebhookConfig(cfg)) return false;
    install(cfg);
    return true;
}

void WebhookManager::install(const WebhookConfig_t &cfg) {
    std::lock_guard guard(mutex_);
    for (unsigned i = 0; i < WH_MAX_ENDPOINTS; ++i) {
        const auto &a = config_.endpoints[i];
        const auto &b = cfg.endpoints[i];
        const bool same = i < config_.endpoint_count && i < cfg.endpoint_count && !std::strcmp(a.url, b.url);
        if (!same) {
            stats_[i] = {};
            tests_[i].available = false;
        }
        for (unsigned j = 0; j < WH_MAX_TRIGGERS; ++j) {
            if (!same || j >= a.trigger_count || j >= b.trigger_count || !notify::sameTrigger(a.triggers[j], b.triggers[j]))
                triggers_[i][j].replace();
        }
    }
    config_ = cfg;
    for (unsigned i = 0; i < cfg.endpoint_count; ++i)
        for (unsigned j = 0; j < cfg.endpoints[i].trigger_count; ++j)
            config_.endpoints[i].triggers[j].fired = triggers_[i][j].active;
}

void WebhookManager::evaluateTriggers(const System_Global_State &s) {
    const uint32_t now = millis();
    std::lock_guard guard(mutex_);
    telemetry_ = {s.bms.soc, s.bms.soh, s.bms.temperature, s.bms.current, s.bms.voltage, s.power.ac_present};
    if (!queue_ || !config_.global_enabled) return;
    for (uint8_t i = 0; i < config_.endpoint_count; ++i) {
        auto &ep = config_.endpoints[i];
        if (!ep.enabled) continue;
        for (uint8_t j = 0; j < ep.trigger_count; ++j) {
            auto &t = ep.triggers[j];
            if (!t.enabled) continue;
            auto &rt = triggers_[i][j];
            const auto &c = t.condition;
            const bool analog = c.trigger_type == WH_TRIGGER_VALUE;
            const bool edge = c.compare_op == WH_CMP_CHANGE;
            const float value = analog ? getTriggerValue(c.source, s) : getTriggerState(c.source, s);
            const bool due = rt.evaluate(c, value, now, ep.cooldown_ms);
            t.fired = rt.active;
            if (!due || !s.system.wifi_connected) continue;
            WebhookQueueItem_t item{};
            item.endpoint_index = i;
            item.trigger_index = j;
            item.generation = rt.generation;
            item.action = rt.active || edge ? WH_ACTION_TRIGGER : WH_ACTION_RESOLVE;
            item.alert_level = t.alert_level;
            item.timestamp = now;
            strlcpy(item.title, t.title, sizeof(item.title));
            strlcpy(item.dedup_key, t.dedup_key, sizeof(item.dedup_key));
            auto &msg = item.message;
            if (item.action == WH_ACTION_TRIGGER && *t.description) strlcpy(msg, t.description, sizeof(msg));
            else if (analog) {
                const auto fmt = !rt.active ? STR_WH_VAL_RECOVER : c.compare_op == WH_CMP_GT ? STR_WH_VAL_GT : STR_WH_VAL_LT;
                snprintf(msg, sizeof(msg), I18n::get(fmt), t.title, value, c.threshold);
            } else if (edge) {
                snprintf(msg, sizeof(msg), "%s: %s -> %s", t.title, getStateString(c.source, rt.previous), getStateString(c.source, rt.target));
            } else {
                snprintf(msg, sizeof(msg), rt.active ? "%s: %s" : I18n::get(STR_WH_STATE_RECOVER), t.title, getStateString(c.source, value));
            }
            if (xQueueSend(queue_, &item, 0) == pdTRUE) {
                rt.queued(edge, now);
                if (item.action == WH_ACTION_TRIGGER) stats_[i].last_trigger_ms = now;
            }
        }
    }
}

bool WebhookManager::sendTestNow(uint8_t index, std::string &msg) {
    std::lock_guard guard(mutex_);
    if (index >= config_.endpoint_count) msg = I18n::get(STR_WH_INVALID_INDEX);
    else if (!notify::online()) msg = I18n::get(STR_WH_WIFI_DOWN);
    else if (!config_.endpoints[index].enabled) msg = I18n::get(STR_WH_ENDPOINT_DISABLED);
    else {
        WebhookQueueItem_t item{};
        item.endpoint_index = index;
        auto &test = tests_[index];
        item.generation = test.sequence + 1;
        item.action = WH_ACTION_TEST;
        item.timestamp = millis();
        strlcpy(item.dedup_key, "TEST_ALERT", sizeof(item.dedup_key));
        strlcpy(item.title, I18n::get(STR_WH_TEST_TITLE), sizeof(item.title));
        strlcpy(item.message, I18n::get(STR_WH_TEST_MSG), sizeof(item.message));
        if (queue_ && xQueueSend(queue_, &item, 0) == pdTRUE) {
            test = {};
            test.available = true;
            test.sequence = item.generation;
            test.pending = true;
            msg = I18n::get(STR_WH_TEST_QUEUED);
            return true;
        }
        msg = I18n::get(STR_WH_TEST_QUEUE_FULL);
    }
    return false;
}

bool WebhookManager::getTestResult(uint8_t index, bool &pending, bool &success, int &code, uint32_t &done,
                                   char *msg, size_t size) const {
    std::lock_guard guard(mutex_);
    const auto *test = index < WH_MAX_ENDPOINTS && tests_[index].available ? &tests_[index] : nullptr;
    pending = test && test->pending;
    success = test && test->success;
    code = test ? test->code : 0;
    done = test ? test->done : 0;
    if (msg && size) strlcpy(msg, test ? test->message.c_str() : "", size);
    return test != nullptr;
}

bool WebhookManager::getEndpointStats(uint8_t index, WebhookEndpointStats_t &out) const {
    if (index >= WH_MAX_ENDPOINTS) return false;
    std::lock_guard guard(mutex_);
    out = stats_[index];
    return true;
}

void WebhookManager::run(void *arg) {
    auto &self = *static_cast<WebhookManager *>(arg);
    WebhookQueueItem_t item{};
    while (!self.stopping_) {
        if (xQueueReceive(self.queue_, &item, portMAX_DELAY) == pdTRUE && !self.stopping_) self.deliver(item);
    }
    xSemaphoreGive(self.stopped_);
    vTaskDelete(nullptr);
}

bool WebhookManager::valid(const WebhookQueueItem_t &item) const {
    const auto i = item.endpoint_index;
    if (i >= config_.endpoint_count) return false;
    if (item.action == WH_ACTION_TEST) return tests_[i].available && tests_[i].sequence == item.generation;
    return item.trigger_index < config_.endpoints[i].trigger_count && triggers_[i][item.trigger_index].generation == item.generation;
}

void WebhookManager::deliver(const WebhookQueueItem_t &item) {
    const auto i = item.endpoint_index;
    const bool test = item.action == WH_ACTION_TEST;
    notify::Response result;
    bool attempted = false;
    for (unsigned attempt = 0; attempt <= WH_MAX_RETRIES && !stopping_; ++attempt) {
        if (attempt) vTaskDelay(pdMS_TO_TICKS(1000U << (attempt - 1)));
        WebhookEndpoint_t ep;
        WebhookTelemetry_t tel;
        {
            std::lock_guard guard(mutex_);
            if (!valid(item) || stopping_) return;
            ep = config_.endpoints[i];
            tel = telemetry_;
            if (!ep.enabled || (!test && (!config_.global_enabled || !ep.triggers[item.trigger_index].enabled))) {
                result = {0, I18n::get(STR_WH_ENDPOINT_DISABLED)};
                break;
            }
        }
        if (!notify::online()) {
            result = {0, I18n::get(STR_WH_WIFI_DOWN)};
            break;
        }
        result = notify::send(item, ep, tel);
        if (result.deferred && !test) {
            service_memory::alertWaiting = true;
            for (unsigned wait = 0; wait < 30 && !stopping_; ++wait) {
                vTaskDelay(pdMS_TO_TICKS(100));
                {
                    std::lock_guard guard(mutex_);
                    if (!valid(item) || stopping_) break;
                    ep = config_.endpoints[i];
                    tel = telemetry_;
                    if (!ep.enabled || !config_.global_enabled || !ep.triggers[item.trigger_index].enabled) break;
                }
                result = notify::send(item, ep, tel);
                if (!result.deferred) break;
            }
            service_memory::alertWaiting = false;
        }
        attempted |= !result.deferred;
        if (result.ok() || result.fatal) break;
    }
    std::lock_guard guard(mutex_);
    if (!valid(item)) return;
    const auto now = millis();
    if (test) {
        auto &resultSlot = tests_[i];
        resultSlot.pending = false;
        resultSlot.success = result.ok();
        resultSlot.code = result.code;
        resultSlot.done = now;
        resultSlot.message = result.message;
    } else triggers_[i][item.trigger_index].finish(item, result.ok(), now);
    if (!attempted) return;
    auto &stats = stats_[i];
    stats.last_sent_ms = now;
    stats.last_success = result.ok();
    if (item.action == WH_ACTION_RESOLVE) ++stats.total_resolved;
    else ++stats.total_sent;
    if (!result.ok()) ++stats.total_failed;
}
