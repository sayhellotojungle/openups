// webhook_manager.h
#pragma once
// Webhook 告警推送管理器
// 平台不预置，通用 POST JSON 推送；Token 与 Device Key 分离
// 值阈值触发 + 状态变化触发 + 触发→解除生命周期

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "webhook_types.h"
#include "work_schedule.h"
#include "data_structures.h"

// 前向声明
class ConfigManager;

// FreeRTOS 队列动作
#define WH_ACTION_TRIGGER   0
#define WH_ACTION_RESOLVE   1
#define WH_ACTION_TEST      2

class WebhookManager {
public:
    WebhookManager(ConfigManager& configMgr);
    ~WebhookManager();

    bool begin();
    void service(bool bleActive);

    // 触发器求值 (每次主循环由 SystemManagement 调用)
    void evaluateTriggers(const System_Global_State& state);

    // 更新 FSM 状态缓存 (由 SystemManagement 调用)
    void setFsmState(uint8_t state) { currentFsmState_ = state; }

    // 配置访问 (返回副本，线程安全)
    WebhookConfig_t getConfig() const;
    bool updateConfig(const WebhookConfig_t& newConfig, char* reason = nullptr);
    bool loadConfig();
    bool saveConfig();
    void loadDefaults();

    // 测试端点 (异步：仅入队立即返回，由后台任务发送并记录结果，
    // 避免在 async_tcp 任务里做阻塞 TLS 拖垮整个 Web 服务)
    bool sendTestNow(uint8_t index, String& responseMsg);

    // 获取最近一次测试结果 (index 不匹配或从未测试时返回 false)
    bool getTestResult(uint8_t index, bool& inProgress, bool& success, int& httpCode,
                       uint32_t& doneMs, char* msg, size_t msgSize) const;

    // 获取端点统计 (返回副本，线程安全)
    bool getEndpointStats(uint8_t index, WebhookEndpointStats_t& out) const;

private:
    static WebhookManager* instance_;
    ConfigManager& configManager_;
    WebhookConfig_t config_;
    WebhookEndpointStats_t stats_[WH_MAX_ENDPOINTS];

    // 并发保护: config_ / stats_ / telemetry_ 读写锁
    SemaphoreHandle_t configMutex_;

    // FreeRTOS 队列和任务
    WebhookBacklog webhookQueue_;
    uint32_t nextStartMs_ = 0;
    uint32_t retryAfter_ = 0;
    uint32_t configRevision_ = 0;
    TaskHandle_t webhookTaskHandle_;
    bool ensureWorkerLocked();

    // FSM 状态缓存
    uint8_t currentFsmState_;

    // 状态变化触发: 上一帧状态缓存 (运行时)
    uint8_t prevState_[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS];
    bool prevStateValid_[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS];

    // 冷却判定: 每个触发器独立的最近触发时刻 (运行时，按 dedup/触发器粒度冷却)
    uint32_t lastTriggerMs_[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS];

    struct TriggerRuntime {
        bool conditionActive;
        bool deliveredActive;
        bool pending;
        uint8_t pendingAction;
        uint32_t retryAtMs;
        uint32_t generation;
    };
    TriggerRuntime trigRt_[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS];

    // 遥测快照 (供后台任务模板变量替换)
    WebhookTelemetry_t telemetry_;

    // 最近一次测试结果（sendTestNow 置 in_progress，后台任务写终态，临界区保护）
    mutable portMUX_TYPE testResultCsec_;  // mutable：const 读接口 getTestResult 也要进临界区
    uint8_t lastTestIndex_;
    uint32_t lastTestStartMs_;  // 最近一次测试发起时刻：过滤迟到的旧队列项结果
    bool lastTestInProgress_;
    bool lastTestSuccess_;
    int lastTestHttpCode_;
    uint32_t lastTestDoneMs_;
    char lastTestMsg_[96];

    // 触发器求值辅助
    void evaluateValueTrigger(WebhookEndpoint_t& ep, uint8_t trigIdx,
                              const System_Global_State& state);
    void evaluateStateTrigger(WebhookEndpoint_t& ep, uint8_t trigIdx,
                              const System_Global_State& state);

    // 值/状态获取
    float getTriggerValue(uint8_t source, const System_Global_State& state);
    uint8_t getTriggerState(uint8_t source, const System_Global_State& state);
    float getHysteresis(uint8_t source);
    const char* getLevelString(uint8_t level);
    const char* getStateString(uint8_t source, uint8_t value);

    // 队列操作 (内部调用，调用方需持有 configMutex_)
    bool enqueueWebhookLocked(uint8_t epIdx, uint8_t trigIdx, uint8_t action,
                              const char* title, const char* desc, uint8_t level);

    // FreeRTOS 后台任务
    static void webhookTaskFunc(void* pvParameters);

    // HTTP 发送 (httpCodeOut 可选，输出远端 HTTP 状态码)
    bool sendWebhook(const WebhookQueueItem_t& item, String& responseMsg, int* httpCodeOut = nullptr);

    // 通用 Payload 构建
    String buildPayload(const WebhookQueueItem_t& item, const WebhookEndpoint_t& ep,
                        const WebhookTelemetry_t& tel);

    // 模板变量替换 ({token} → token, {key} → key)
    // urlEncode=true 时对每个替换值做 URL 编码 (用于 URL 标签，GET 场景)
    String substituteVariables(const String& tpl, const WebhookQueueItem_t& item,
                               const WebhookTelemetry_t& tel, const char* token, const char* key,
                               bool urlEncode = false);

    // 冷却检查 (按触发器粒度，调用方需持有 configMutex_)
    bool isCoolingDown(uint8_t epIdx, uint8_t trigIdx);

    // 记录测试结果 (后台任务调用)；itemTs 为该队列项入队时刻，
    // 早于最近一次测试发起时刻的结果视为过期丢弃（同端点连测竞态）
    void recordTestResult(uint8_t index, bool success, int httpCode, const char* msg, uint32_t itemTs);

    void requestTriggerSync(uint8_t epIdx, uint8_t trigIdx, bool active, const char* msg);

    void finishQueueItem(const WebhookQueueItem_t& item, bool success);
};
