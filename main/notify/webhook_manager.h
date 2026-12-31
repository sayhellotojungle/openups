#pragma once
#include "data_structures.h"
#include "webhook_logic.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <atomic>
#include <mutex>
#include <string>

class ConfigManager;

class WebhookManager {
public:
    WebhookManager(ConfigManager &configMgr);
    ~WebhookManager();
    bool begin();
    void evaluateTriggers(const System_Global_State &state);
    void setFsmState(uint8_t state) { currentFsmState_ = state; }
    WebhookConfig_t getConfig() const;
    bool updateConfig(const WebhookConfig_t &newConfig, char *reason = nullptr);
    bool loadConfig();
    bool saveConfig();
    void loadDefaults();
    bool sendTestNow(uint8_t index, std::string &responseMsg);
    bool getTestResult(uint8_t index, bool &inProgress, bool &success, int &httpCode,
                       uint32_t &doneMs, char *msg, size_t msgSize) const;
    bool getEndpointStats(uint8_t index, WebhookEndpointStats_t &out) const;
private:
    ConfigManager &configManager_;
    mutable std::mutex mutex_;
    std::mutex storage_;
    WebhookConfig_t config_{};
    WebhookEndpointStats_t stats_[WH_MAX_ENDPOINTS]{};
    notify::Trigger triggers_[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS]{};
    WebhookTelemetry_t telemetry_{};
    std::atomic<uint8_t> currentFsmState_{1};
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t worker_ = nullptr;
    SemaphoreHandle_t stopped_ = nullptr;
    std::atomic<bool> stopping_{false};
    struct Test {
        bool available = false;
        uint32_t sequence = 0, done = 0;
        bool pending = false, success = false;
        int code = 0;
        std::string message;
    } tests_[WH_MAX_ENDPOINTS]{};
    void install(const WebhookConfig_t &);
    float getTriggerValue(uint8_t, const System_Global_State &);
    uint8_t getTriggerState(uint8_t, const System_Global_State &);
    const char *getStateString(uint8_t, uint8_t);
    bool valid(const WebhookQueueItem_t &) const;
    static void run(void *);
    void deliver(const WebhookQueueItem_t &);
};
