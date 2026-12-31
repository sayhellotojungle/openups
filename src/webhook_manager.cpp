// webhook_manager.cpp
#include "webhook_manager.h"
#include "config_manager.h"
#include "i18n.h"
#include "debug.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include <string.h>
#include <ctype.h>
#include <new>
#include <esp_heap_caps.h>
#include "ssl_client.h"
#include "crash_ring.h"

// 启用 ESP32 内置根证书库做 TLS 证书校验 (verify_tls 开启时使用)
class WebhookSecureClient : public WiFiClientSecure {
public:
    void useBuiltinCABundle() {
        _use_ca_bundle = true;
        attach_ssl_certificate_bundle(sslclient.get(), true);
    }
};

WebhookManager* WebhookManager::instance_ = nullptr;

WebhookManager::WebhookManager(ConfigManager& configMgr)
    : configManager_(configMgr)
    , webhookTaskHandle_(nullptr)
    , configMutex_(xSemaphoreCreateMutex())
    , currentFsmState_(1) // SYS_STATE_NORMAL
    , testResultCsec_(portMUX_INITIALIZER_UNLOCKED)
{
    instance_ = this;
    memset(&config_, 0, sizeof(config_));
    memset(stats_, 0, sizeof(stats_));
    memset(prevState_, 0, sizeof(prevState_));
    memset(prevStateValid_, 0, sizeof(prevStateValid_));
    memset(lastTriggerMs_, 0, sizeof(lastTriggerMs_));
    memset(trigRt_, 0, sizeof(trigRt_));
    memset(&telemetry_, 0, sizeof(telemetry_));
    lastTestIndex_ = 0xFF;  // 未测试
    lastTestStartMs_ = 0;
    lastTestInProgress_ = false;
    lastTestSuccess_ = false;
    lastTestHttpCode_ = 0;
    lastTestDoneMs_ = 0;
    memset(lastTestMsg_, 0, sizeof(lastTestMsg_));
}

WebhookManager::~WebhookManager() {
    if (webhookTaskHandle_) {
        vTaskDelete(webhookTaskHandle_);
        webhookTaskHandle_ = nullptr;
    }
    if (configMutex_) {
        vSemaphoreDelete(configMutex_);
        configMutex_ = nullptr;
    }
    instance_ = nullptr;
}

bool WebhookManager::begin() {
    if (!configMutex_) {
        DBG.println(F("[Webhook] 互斥锁创建失败"));
        return false;
    }

    // 加载配置
    if (!loadConfig()) {
        DBG.println(F("[Webhook] 无已存配置，加载默认值"));
        loadDefaults();
    }

    return true;
}

void WebhookManager::service(bool bleActive) {
    if (WorkSchedule::tls) WorkSchedule::sampleTls(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    WorkSchedule::waiting = WorkSchedule::pending && WiFi.status() == WL_CONNECTED;
    if (bleActive || WorkSchedule::busy() || !WorkSchedule::waiting || (WorkSchedule::bleRequested && !WorkSchedule::urgent)) return;
    const uint32_t now = millis();
    if (nextStartMs_ && (int32_t)(now - nextStartMs_) < 0) return;
    if (!xSemaphoreTake(configMutex_, 0)) return;
    if (!retryAfter_ || (int32_t)(now - retryAfter_) >= 0) {
        retryAfter_ = 0;
        nextStartMs_ = ensureWorkerLocked() ? 0 : now + 1000;
    } else WorkSchedule::waiting = 0;
    xSemaphoreGive(configMutex_);
}

bool WebhookManager::ensureWorkerLocked() {
    if (webhookTaskHandle_) return true;
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr size_t need = WH_TASK_STACK_SIZE;
    const size_t available = heap_caps_get_free_size(caps);
    if (available < need + 18432 ||
        heap_caps_get_largest_free_block(caps) < need + 2048) return false;
    WorkSchedule::workerBefore = available;
    WorkSchedule::worker = 1;

    // 创建后台任务 (核心 0，不阻塞主循环所在的核心 1)
    BaseType_t ret = xTaskCreatePinnedToCore(
        webhookTaskFunc,
        "webhook_task",
        WH_TASK_STACK_SIZE,
        this,
        WH_TASK_PRIORITY,
        &webhookTaskHandle_,
        0  // 核心 0
    );

    if (ret != pdPASS) {
        WorkSchedule::worker = 0;
        webhookTaskHandle_ = nullptr;
        DBG.println(F("[Webhook] 任务创建失败"));
        return false;
    }

    ++WorkSchedule::workerStarts;
    CrashRing::push(CrashRing::TAG_WH);
    return true;
}

// =============================================================================
// 配置管理
// =============================================================================

bool WebhookManager::loadConfig() {
    return configManager_.loadWebhookConfig(config_);
}

bool WebhookManager::saveConfig() {
    WebhookConfig_t copy;
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    copy = config_;
    xSemaphoreGive(configMutex_);
    return configManager_.saveWebhookConfig(copy);
}

void WebhookManager::loadDefaults() {
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    configManager_.loadWebhookDefaults(config_);
    xSemaphoreGive(configMutex_);
}

WebhookConfig_t WebhookManager::getConfig() const {
    WebhookConfig_t copy;
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    copy = config_;
    xSemaphoreGive(configMutex_);
    return copy;
}

bool WebhookManager::updateConfig(const WebhookConfig_t& newConfig, char* reason) {
    if (!configManager_.validateWebhookConfig(newConfig, reason)) {
        DBG.println(F("[Webhook] 配置验证失败"));
        return false;
    }

    xSemaphoreTake(configMutex_, portMAX_DELAY);

    // 与新配置逐触发器比对：条件(类型/源/运算符/阈值/去重键)未变的保留运行时状态
    // (投递生命周期 / 冷却时刻 / 边缘检测缓存)，避免"只改 Token 或冷却也重发告警"；
    // 端点 URL 变化 (视为替换/新增) 时清零该下标统计。
    // 未保留的下标递增运行时代际，使队列中引用旧触发器的消息失效
    bool keep[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS] = {{false}};
    TriggerRuntime keepRt[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS];
    uint32_t keepMs[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS] = {{0}};
    uint8_t keepPrev[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS] = {{0}};
    bool keepValid[WH_MAX_ENDPOINTS][WH_MAX_TRIGGERS] = {{false}};
    memset(keepRt, 0, sizeof(keepRt));

    for (uint8_t i = 0; i < newConfig.endpoint_count && i < WH_MAX_ENDPOINTS; i++) {
        const WebhookEndpoint_t& oldEp = config_.endpoints[i];
        const WebhookEndpoint_t& newEp = newConfig.endpoints[i];
        bool epSame = (i < config_.endpoint_count) &&
                      (strcmp(oldEp.url, newEp.url) == 0);
        if (!epSame) {
            memset(&stats_[i], 0, sizeof(stats_[i]));
        }
        for (uint8_t j = 0; j < newEp.trigger_count && j < WH_MAX_TRIGGERS; j++) {
            const WebhookTrigger_t& oldTrig = oldEp.triggers[j];
            const WebhookTrigger_t& newTrig = newEp.triggers[j];
            bool same = epSame && j < oldEp.trigger_count &&
                        memcmp(&oldTrig.condition, &newTrig.condition, sizeof(WebhookCondition_t)) == 0 &&
                        strcmp(oldTrig.dedup_key, newTrig.dedup_key) == 0;
            if (!same) continue;
            keep[i][j] = true;
            keepRt[i][j] = trigRt_[i][j];
            keepMs[i][j] = lastTriggerMs_[i][j];
            keepPrev[i][j] = prevState_[i][j];
            keepValid[i][j] = prevStateValid_[i][j];
        }
    }

    ++configRevision_;
    config_ = newConfig;
    memset(prevState_, 0, sizeof(prevState_));
    memset(prevStateValid_, 0, sizeof(prevStateValid_));
    memset(lastTriggerMs_, 0, sizeof(lastTriggerMs_));
    for (uint8_t i = newConfig.endpoint_count; i < WH_MAX_ENDPOINTS; i++) {
        memset(&stats_[i], 0, sizeof(stats_[i]));
    }
    for (uint8_t i = 0; i < WH_MAX_ENDPOINTS; i++) {
        for (uint8_t j = 0; j < WH_MAX_TRIGGERS; j++) {
            uint32_t prevGen = trigRt_[i][j].generation;
            memset(&trigRt_[i][j], 0, sizeof(trigRt_[i][j]));
            if (keep[i][j]) {
                trigRt_[i][j] = keepRt[i][j];
                lastTriggerMs_[i][j] = keepMs[i][j];
                prevState_[i][j] = keepPrev[i][j];
                prevStateValid_[i][j] = keepValid[i][j];
            } else {
                trigRt_[i][j].generation = prevGen + 1;
            }
        }
    }
    for (uint8_t i = 0; i < config_.endpoint_count && i < WH_MAX_ENDPOINTS; i++) {
        for (uint8_t j = 0; j < config_.endpoints[i].trigger_count && j < WH_MAX_TRIGGERS; j++) {
            config_.endpoints[i].triggers[j].fired = trigRt_[i][j].conditionActive;
        }
    }
    xSemaphoreGive(configMutex_);

    bool ok = saveConfig();
    if (ok) {
        DBG.printf("[Webhook] 配置已更新: %u 端点\n", newConfig.endpoint_count);
    }
    return ok;
}

// =============================================================================
// 触发器求值 (每次主循环由 SystemManagement 调用)
// =============================================================================

void WebhookManager::evaluateTriggers(const System_Global_State& state) {
    xSemaphoreTake(configMutex_, portMAX_DELAY);

    // 更新遥测快照，供后台任务模板变量替换。
    // 全局开关关闭时也更新：测试发送不依赖全局开关，模板变量不能是陈旧值
    telemetry_.soc = state.bms.soc;
    telemetry_.soh = state.bms.soh;
    telemetry_.temperature = state.bms.temperature;
    telemetry_.current = state.bms.current;
    telemetry_.voltage = state.bms.voltage;
    telemetry_.ac_present = state.power.ac_present;

    if (!config_.global_enabled) {
        xSemaphoreGive(configMutex_);
        return;
    }

    for (uint8_t i = 0; i < config_.endpoint_count && i < WH_MAX_ENDPOINTS; i++) {
        WebhookEndpoint_t& ep = config_.endpoints[i];
        if (!ep.enabled) continue;

        for (uint8_t j = 0; j < ep.trigger_count && j < WH_MAX_TRIGGERS; j++) {
            WebhookTrigger_t& trig = ep.triggers[j];
            if (!trig.enabled) continue;

            if (trig.condition.trigger_type == WH_TRIGGER_VALUE) {
                evaluateValueTrigger(ep, j, state);
            } else {
                evaluateStateTrigger(ep, j, state);
            }
        }
    }

    xSemaphoreGive(configMutex_);
}

void WebhookManager::evaluateValueTrigger(WebhookEndpoint_t& ep, uint8_t trigIdx,
                                           const System_Global_State& state) {
    uint8_t epIdx = &ep - config_.endpoints;
    WebhookTrigger_t& trig = ep.triggers[trigIdx];
    float currentValue = getTriggerValue(trig.condition.source, state);
    float threshold = trig.condition.threshold;
    float hysteresis = getHysteresis(trig.condition.source);
    TriggerRuntime& rt = trigRt_[epIdx][trigIdx];

    // 触发消息：用户填写的触发器描述优先，否则用自动生成的阈值描述
    const char* userMsg = (trig.description[0] != '\0') ? trig.description : nullptr;

    if (trig.condition.compare_op == WH_CMP_GT) {
        // 大于阈值进入告警，小于(阈值-迟滞)退出告警；迟滞带内维持当前告警态。
        // 入队成功只置 pending，送达确认由后台任务按 HTTP 结果写 deliveredActive
        bool wantActive = rt.conditionActive ? (currentValue >= threshold - hysteresis)
                                             : (currentValue > threshold);
        char msg[WH_DESC_MAX_LEN];
        if (wantActive) {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_VAL_GT),
                     trig.title, currentValue, threshold);
        } else {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_VAL_RECOVER),
                     trig.title, currentValue);
        }
        requestTriggerSync(epIdx, trigIdx, wantActive,
                           (wantActive && userMsg) ? userMsg : msg);
    } else if (trig.condition.compare_op == WH_CMP_LT) {
        // 小于阈值进入告警，大于(阈值+迟滞)退出告警
        bool wantActive = rt.conditionActive ? (currentValue <= threshold + hysteresis)
                                             : (currentValue < threshold);
        char msg[WH_DESC_MAX_LEN];
        if (wantActive) {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_VAL_LT),
                     trig.title, currentValue, threshold);
        } else {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_VAL_RECOVER),
                     trig.title, currentValue);
        }
        requestTriggerSync(epIdx, trigIdx, wantActive,
                           (wantActive && userMsg) ? userMsg : msg);
    }
}

void WebhookManager::evaluateStateTrigger(WebhookEndpoint_t& ep, uint8_t trigIdx,
                                           const System_Global_State& state) {
    uint8_t epIdx = &ep - config_.endpoints;
    WebhookTrigger_t& trig = ep.triggers[trigIdx];
    uint8_t currentState = getTriggerState(trig.condition.source, state);
    TriggerRuntime& rt = trigRt_[epIdx][trigIdx];
    const char* userMsg = (trig.description[0] != '\0') ? trig.description : nullptr;

    if (trig.condition.compare_op == WH_CMP_EQ) {
        // 等于目标值进入告警，不等于时退出
        uint8_t targetState = (uint8_t)trig.condition.threshold;
        bool wantActive = (currentState == targetState);
        char msg[WH_DESC_MAX_LEN];
        if (wantActive) {
            snprintf(msg, sizeof(msg), "%s: %s",
                     trig.title, getStateString(trig.condition.source, currentState));
        } else {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_STATE_RECOVER),
                     trig.title, getStateString(trig.condition.source, currentState));
        }
        requestTriggerSync(epIdx, trigIdx, wantActive,
                           (wantActive && userMsg) ? userMsg : msg);
    } else if (trig.condition.compare_op == WH_CMP_NE) {
        // 不等于目标值进入告警（用于"任意故障"类），等于目标值时退出
        uint8_t targetState = (uint8_t)trig.condition.threshold;
        bool wantActive = (currentState != targetState);
        char msg[WH_DESC_MAX_LEN];
        if (wantActive) {
            snprintf(msg, sizeof(msg), "%s: %s",
                     trig.title, getStateString(trig.condition.source, currentState));
        } else {
            snprintf(msg, sizeof(msg), I18n::get(STR_WH_STATE_RECOVER),
                     trig.title, getStateString(trig.condition.source, currentState));
        }
        requestTriggerSync(epIdx, trigIdx, wantActive,
                           (wantActive && userMsg) ? userMsg : msg);
    } else if (trig.condition.compare_op == WH_CMP_CHANGE) {
        // 任何状态变化都触发 (边缘检测，记录上一帧状态)
        bool valid = prevStateValid_[epIdx][trigIdx];
        uint8_t prev = prevState_[epIdx][trigIdx];
        if (valid && currentState != prev) {
            char msg[WH_DESC_MAX_LEN];
            snprintf(msg, sizeof(msg), "%s: %s -> %s",
                     trig.title, getStateString(trig.condition.source, prev),
                     getStateString(trig.condition.source, currentState));
            if (!enqueueWebhookLocked(epIdx, trigIdx, WH_ACTION_TRIGGER, trig.title,
                                      userMsg ? userMsg : msg, trig.alert_level)) return;
        }
        prevState_[epIdx][trigIdx] = currentState;
        prevStateValid_[epIdx][trigIdx] = true;
    }
}

// =============================================================================
// 值/状态获取
// =============================================================================

float WebhookManager::getTriggerValue(uint8_t source, const System_Global_State& state) {
    switch (source) {
        case WH_VALUE_TEMPERATURE:   return state.bms.temperature;
        case WH_VALUE_CURRENT:       return (float)state.bms.current;
        case WH_VALUE_VOLTAGE:       return (float)state.bms.voltage;
        case WH_VALUE_SOC:           return state.bms.soc;
        case WH_VALUE_SOH:           return state.bms.soh;
        case WH_VALUE_INPUT_VOLTAGE: return (float)state.power.input_voltage;
        case WH_VALUE_BOARD_TEMP:    return state.system.board_temperature;
        default:                     return 0.0f;
    }
}

uint8_t WebhookManager::getTriggerState(uint8_t source, const System_Global_State& state) {
    switch (source) {
        case WH_STATE_AC_POWER:   return state.power.ac_present ? 1 : 0;
        case WH_STATE_CHARGER:    return state.power.charger_enabled ? 1 : 0;
        case WH_STATE_BMS_FAULT:  return (uint8_t)state.bms.fault_type;
        case WH_STATE_POWER_FAULT: return (uint8_t)state.power.fault_type;
        case WH_STATE_FSM_STATE:  return currentFsmState_;
        case WH_STATE_POWER_MODE: return state.power_mode;
        case WH_STATE_EMERGENCY:  return state.emergency_shutdown ? 1 : 0;
        case WH_STATE_BALANCING:  return state.bms.balancing_active ? 1 : 0;
        default:                  return 0;
    }
}

float WebhookManager::getHysteresis(uint8_t source) {
    switch (source) {
        case WH_VALUE_TEMPERATURE:
        case WH_VALUE_BOARD_TEMP:   return WH_HYSTERESIS_TEMP;
        case WH_VALUE_CURRENT:      return (float)WH_HYSTERESIS_MA;
        case WH_VALUE_VOLTAGE:
        case WH_VALUE_INPUT_VOLTAGE: return (float)WH_HYSTERESIS_MV;
        case WH_VALUE_SOC:
        case WH_VALUE_SOH:          return WH_HYSTERESIS_PCT;
        default:                    return 0.0f;
    }
}

const char* WebhookManager::getLevelString(uint8_t level) {
    switch (level) {
        case WH_LEVEL_CRITICAL: return "critical";
        case WH_LEVEL_WARNING:  return "warning";
        case WH_LEVEL_INFO:
        default:                return "info";
    }
}

// BMS 故障枚举 → 本地化故障名
static const char* whBmsFaultString(uint8_t value) {
    switch (value) {
        case BMS_FAULT_OVER_VOLTAGE:    return I18n::get(STR_WH_F_BMS_OV);
        case BMS_FAULT_UNDER_VOLTAGE:   return I18n::get(STR_WH_F_BMS_UV);
        case BMS_FAULT_OVER_CURRENT:    return I18n::get(STR_WH_F_BMS_OC);
        case BMS_FAULT_SHORT_CIRCUIT:   return I18n::get(STR_WH_F_BMS_SC);
        case BMS_FAULT_OVER_TEMP:       return I18n::get(STR_WH_F_BMS_OT);
        case BMS_FAULT_CHIP_ERROR:      return I18n::get(STR_WH_F_BMS_CHIP);
        case BMS_FAULT_PASSIVE_SHUTDOWN:return I18n::get(STR_WH_F_BMS_PASSIVE);
        case BMS_FAULT_NONE:            return I18n::get(STR_WH_ST_BMS_NORMAL);
        default:                        return I18n::get(STR_WH_ST_BMS_FAULT);
    }
}

// 电源故障枚举 → 本地化故障名
static const char* whPowerFaultString(uint8_t value) {
    switch (value) {
        case POWER_FAULT_CHIP_ERROR:           return I18n::get(STR_WH_F_PWR_CHIP);
        case POWER_FAULT_OVER_CURRENT:         return I18n::get(STR_WH_F_PWR_OC);
        case POWER_FAULT_OVER_TEMPERATURE:     return I18n::get(STR_WH_F_PWR_OT);
        case POWER_FAULT_INPUT_OVERVOLTAGE:    return I18n::get(STR_WH_F_PWR_IN_OV);
        case POWER_FAULT_INPUT_UNDERVOLTAGE:   return I18n::get(STR_WH_F_PWR_IN_UV);
        case POWER_FAULT_BATTERY_OVERVOLTAGE:  return I18n::get(STR_WH_F_PWR_BAT_OV);
        case POWER_FAULT_BATTERY_UNDERVOLTAGE: return I18n::get(STR_WH_F_PWR_BAT_UV);
        case POWER_FAULT_SHORT_CIRCUIT:        return I18n::get(STR_WH_F_PWR_SC);
        case POWER_FAULT_CHARGE_TIMEOUT:       return I18n::get(STR_WH_F_PWR_TIMEOUT);
        case POWER_FAULT_I2C_COMMUNICATION:    return I18n::get(STR_WH_F_PWR_I2C);
        case POWER_FAULT_NONE:                 return I18n::get(STR_WH_ST_PWR_NORMAL);
        default:                               return I18n::get(STR_WH_ST_PWR_FAULT);
    }
}

const char* WebhookManager::getStateString(uint8_t source, uint8_t value) {
    switch (source) {
        case WH_STATE_AC_POWER:   return value ? I18n::get(STR_WH_ST_AC_ON) : I18n::get(STR_WH_ST_AC_OFF);
        case WH_STATE_CHARGER:    return value ? I18n::get(STR_WH_ST_CHG_ON) : I18n::get(STR_WH_ST_CHG_OFF);
        case WH_STATE_BMS_FAULT:  return whBmsFaultString(value);
        case WH_STATE_POWER_FAULT: return whPowerFaultString(value);
        case WH_STATE_FSM_STATE:
            switch (value) {
                case 0: return I18n::get(STR_WH_ST_FSM_INIT);
                case 1: return I18n::get(STR_WH_ST_FSM_NORMAL);
                case 2: return I18n::get(STR_WH_ST_FSM_WARNING);
                case 3: return I18n::get(STR_WH_ST_FSM_CRITICAL);
                default: return I18n::get(STR_WH_ST_UNKNOWN);
            }
        case WH_STATE_POWER_MODE:
            switch (value) {
                case 0: return I18n::get(STR_WH_ST_PM_AC);
                case 1: return I18n::get(STR_WH_ST_PM_BATTERY);
                case 2: return I18n::get(STR_WH_ST_PM_HYBRID);
                case 3: return I18n::get(STR_WH_ST_PM_CHARGING);
                default: return I18n::get(STR_WH_ST_UNKNOWN);
            }
        case WH_STATE_EMERGENCY:  return value ? I18n::get(STR_WH_ST_EMERGENCY) : I18n::get(STR_WH_ST_FSM_NORMAL);
        case WH_STATE_BALANCING:  return value ? I18n::get(STR_WH_ST_BALANCING) : I18n::get(STR_WH_ST_BAL_STOP);
        default:                  return I18n::get(STR_WH_ST_UNKNOWN);
    }
}

// =============================================================================
// 队列操作
// =============================================================================

bool WebhookManager::enqueueWebhookLocked(uint8_t epIdx, uint8_t trigIdx, uint8_t action,
                                          const char* title, const char* desc, uint8_t level) {
    if (epIdx >= WH_MAX_ENDPOINTS || trigIdx >= WH_MAX_TRIGGERS) return false;

    // 冷却检查 (仅对 trigger 动作，resolve 不受冷却限制)。
    // 冷却按触发器粒度；被拦截时返回 false，调用方保持 fired 不变，冷却期满后补发
    if (action == WH_ACTION_TRIGGER && isCoolingDown(epIdx, trigIdx)) {
        static uint32_t lastLogMs = 0;
        uint32_t now = millis();
        if (now - lastLogMs >= 1000) {
            lastLogMs = now;
            DBG.printf("[Webhook] 端点 %d 触发器 %d 冷却中，跳过\n", epIdx, trigIdx);
        }
        return false;
    }

    WebhookQueueItem_t item;
    memset(&item, 0, sizeof(item));
    uint32_t now = millis();
    item.endpoint_index = epIdx;
    item.trigger_index = trigIdx;
    item.action = action;
    item.alert_level = level;
    item.timestamp = now;
    item.generation = trigRt_[epIdx][trigIdx].generation;

    const WebhookEndpoint_t& ep = config_.endpoints[epIdx];
    const WebhookTrigger_t& trig = ep.triggers[trigIdx];

    strlcpy(item.dedup_key, trig.dedup_key, sizeof(item.dedup_key));
    strlcpy(item.title, title, sizeof(item.title));
    strlcpy(item.message, desc, sizeof(item.message));

    const auto& c = trig.condition;
    const bool urgent = level == WH_LEVEL_CRITICAL || (c.trigger_type == WH_TRIGGER_STATE &&
        (c.source == WH_STATE_AC_POWER || c.source == WH_STATE_BMS_FAULT ||
         c.source == WH_STATE_POWER_FAULT || c.source == WH_STATE_EMERGENCY));
    if (!webhookQueue_.push(item, urgent)) {
        static uint32_t lastQueueFullLogMs = 0;
        if (millis() - lastQueueFullLogMs >= 1000) {
            lastQueueFullLogMs = millis();
            DBG.println(F("[Webhook] 队列已满，丢弃消息"));
        }
        return false;
    }

    WorkSchedule::pending = webhookQueue_.size();
    WorkSchedule::urgent = webhookQueue_.urgent();
    if (urgent) retryAfter_ = 0;
    if (action == WH_ACTION_TRIGGER) {
        lastTriggerMs_[epIdx][trigIdx] = now;
        stats_[epIdx].last_trigger_ms = now;
    }

    return true;
}

void WebhookManager::requestTriggerSync(uint8_t epIdx, uint8_t trigIdx, bool active, const char* msg) {
    if (epIdx >= WH_MAX_ENDPOINTS || trigIdx >= WH_MAX_TRIGGERS) return;
    TriggerRuntime& rt = trigRt_[epIdx][trigIdx];
    WebhookTrigger_t& trig = config_.endpoints[epIdx].triggers[trigIdx];
    rt.conditionActive = active;
    trig.fired = active;

    if (rt.pending || active == rt.deliveredActive) return;
    uint32_t now = millis();
    if (rt.retryAtMs != 0 && (int32_t)(now - rt.retryAtMs) < 0) return;

    uint8_t action = active ? WH_ACTION_TRIGGER : WH_ACTION_RESOLVE;
    if (enqueueWebhookLocked(epIdx, trigIdx, action, trig.title, msg, trig.alert_level)) {
        rt.pending = true;
        rt.pendingAction = action;
    } else {
        rt.retryAtMs = now + 3000;
    }
}

void WebhookManager::finishQueueItem(const WebhookQueueItem_t& item, bool success) {
    if (item.endpoint_index >= WH_MAX_ENDPOINTS || item.trigger_index >= WH_MAX_TRIGGERS) return;
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    TriggerRuntime& rt = trigRt_[item.endpoint_index][item.trigger_index];
    if (rt.generation == item.generation && rt.pending && rt.pendingAction == item.action) {
        rt.pending = false;
        if (success) {
            rt.deliveredActive = (item.action == WH_ACTION_TRIGGER);
            rt.retryAtMs = 0;
        } else {
            rt.retryAtMs = millis() + WH_RESEND_BACKOFF_MS;
        }
    }
    xSemaphoreGive(configMutex_);
}

bool WebhookManager::isCoolingDown(uint8_t epIdx, uint8_t trigIdx) {
    if (epIdx >= WH_MAX_ENDPOINTS || trigIdx >= WH_MAX_TRIGGERS) return true;
    uint32_t now = millis();
    uint32_t elapsed = now - lastTriggerMs_[epIdx][trigIdx];
    return lastTriggerMs_[epIdx][trigIdx] && elapsed < config_.endpoints[epIdx].cooldown_ms;
}

// =============================================================================
// 测试端点 (异步：入队后由后台任务发送并记录结果)
// =============================================================================

bool WebhookManager::sendTestNow(uint8_t index, String& responseMsg) {
    if (index >= WH_MAX_ENDPOINTS) {
        responseMsg = I18n::get(STR_WH_INVALID_INDEX);
        return false;
    }
    if (WiFi.status() != WL_CONNECTED) {
        responseMsg = I18n::get(STR_WH_WIFI_DOWN);
        return false;
    }

    // 快照端点配置，检查是否启用
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    bool enabled = index < config_.endpoint_count && config_.endpoints[index].enabled;
    if (!enabled) {
        xSemaphoreGive(configMutex_);
        responseMsg = I18n::get(STR_WH_ENDPOINT_DISABLED);
        return false;
    }
    if (webhookQueue_.size() >= WH_QUEUE_SIZE) {
        xSemaphoreGive(configMutex_);
        responseMsg = I18n::get(STR_WH_TEST_QUEUE_FULL);
        return false;
    }

    // 标记"测试进行中"（后台任务发送完成后更新终态）
    portENTER_CRITICAL(&testResultCsec_);
    lastTestIndex_ = index;
    lastTestStartMs_ = millis();
    lastTestInProgress_ = true;
    lastTestSuccess_ = false;
    lastTestHttpCode_ = 0;
    lastTestDoneMs_ = 0;
    portEXIT_CRITICAL(&testResultCsec_);

    // 构造测试消息，入队（非阻塞）
    WebhookQueueItem_t testItem;
    memset(&testItem, 0, sizeof(testItem));
    testItem.endpoint_index = index;
    testItem.trigger_index = 0;
    testItem.action = WH_ACTION_TEST;
    testItem.generation = configRevision_;
    testItem.alert_level = WH_LEVEL_INFO;
    testItem.timestamp = millis();
    strlcpy(testItem.dedup_key, "TEST_ALERT", sizeof(testItem.dedup_key));
    strlcpy(testItem.title, I18n::get(STR_WH_TEST_TITLE), sizeof(testItem.title));
    strlcpy(testItem.message, I18n::get(STR_WH_TEST_MSG), sizeof(testItem.message));

    webhookQueue_.push(testItem, false);
    WorkSchedule::pending = webhookQueue_.size();
    xSemaphoreGive(configMutex_);

    responseMsg = I18n::get(STR_WH_TEST_QUEUED);
    return true;
}

bool WebhookManager::getTestResult(uint8_t index, bool& inProgress, bool& success, int& httpCode,
                                   uint32_t& doneMs, char* msg, size_t msgSize) const {
    inProgress = false;
    success = false;
    httpCode = 0;
    doneMs = 0;
    if (msg && msgSize) msg[0] = '\0';

    portENTER_CRITICAL(&testResultCsec_);
    if (index >= WH_MAX_ENDPOINTS || lastTestIndex_ != index) {
        portEXIT_CRITICAL(&testResultCsec_);
        return false;
    }
    inProgress = lastTestInProgress_;
    success = lastTestSuccess_;
    httpCode = lastTestHttpCode_;
    doneMs = lastTestDoneMs_;
    if (msg && msgSize) strlcpy(msg, lastTestMsg_, msgSize);
    portEXIT_CRITICAL(&testResultCsec_);
    return true;
}

void WebhookManager::recordTestResult(uint8_t index, bool success, int httpCode, const char* msg, uint32_t itemTs) {
    portENTER_CRITICAL(&testResultCsec_);
    // itemTs 早于最近一次测试发起时刻说明该队列项过期
    // （用户在上一测试发送期间又点了一次测试）；用减法比较，millis 回绕安全
    int32_t age = (int32_t)(itemTs - lastTestStartMs_);
    if (lastTestIndex_ == index && age >= 0) {
        lastTestInProgress_ = false;
        lastTestSuccess_ = success;
        lastTestHttpCode_ = httpCode;
        lastTestDoneMs_ = millis();
        if (msg) strlcpy(lastTestMsg_, msg, sizeof(lastTestMsg_));
    }
    portEXIT_CRITICAL(&testResultCsec_);
}

// =============================================================================
// FreeRTOS 后台任务
// =============================================================================

void WebhookManager::webhookTaskFunc(void* pvParameters) {
    WebhookManager* self = static_cast<WebhookManager*>(pvParameters);
    WebhookQueueItem_t item;

    uint32_t idleSince = millis();
    for (;;) {
        xSemaphoreTake(self->configMutex_, portMAX_DELAY);
        const bool activeUrgent = self->webhookQueue_.urgent();
        const bool yieldBle = WorkSchedule::bleRequested && !activeUrgent;
        const bool received = !yieldBle && WiFi.status() == WL_CONNECTED && self->webhookQueue_.pop(item);
        WorkSchedule::pending = self->webhookQueue_.size();
        WorkSchedule::urgent = self->webhookQueue_.urgent();
        if (!received && (yieldBle || (uint32_t)(millis() - idleSince) >= 1500)) {
            xSemaphoreGive(self->configMutex_);
            break;
        }
        xSemaphoreGive(self->configMutex_);
        if (!received) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        {
            // 发送 (含重试)
            String responseMsg;
            bool success = false;
            int httpCode = 0;
            for (uint8_t retry = 0; retry <= WH_MAX_RETRIES; retry++) {
                if (retry > 0) {
                    // 指数退避: 1s, 2s, 4s
                    vTaskDelay(pdMS_TO_TICKS(1000UL << (retry - 1)));
                }
                success = self->sendWebhook(item, responseMsg, &httpCode);
                if (success || httpCode <= -1000 || WiFi.status() != WL_CONNECTED) break;
            }

            idleSince = millis();
            if (!success && httpCode != -1000 && (httpCode == -1001 || WiFi.status() != WL_CONNECTED) &&
                (uint32_t)(idleSince - item.timestamp) < 300000) {
                xSemaphoreTake(self->configMutex_, portMAX_DELAY);
                self->webhookQueue_.push(item, activeUrgent, true);
                WorkSchedule::pending = self->webhookQueue_.size();
                WorkSchedule::urgent = self->webhookQueue_.urgent();
                self->retryAfter_ = idleSince + 5000;
                xSemaphoreGive(self->configMutex_);
                break;
            }
            // 测试消息：记录终态供 Web 端轮询
            if (item.action == WH_ACTION_TEST) {
                self->recordTestResult(item.endpoint_index, success, httpCode, responseMsg.c_str(), item.timestamp);
            } else {
                self->finishQueueItem(item, success);
            }

            // 更新统计
            uint8_t epIdx = item.endpoint_index;
            if (epIdx < WH_MAX_ENDPOINTS && httpCode != -1000) {
                xSemaphoreTake(self->configMutex_, portMAX_DELAY);
                self->stats_[epIdx].last_sent_ms = millis();
                self->stats_[epIdx].last_success = success;
                if (item.action == WH_ACTION_TRIGGER || item.action == WH_ACTION_TEST) {
                    self->stats_[epIdx].total_sent++;
                } else {
                    self->stats_[epIdx].total_resolved++;
                }
                if (!success) {
                    self->stats_[epIdx].total_failed++;
                }
                xSemaphoreGive(self->configMutex_);

                if (!success) {
                    DBG.printf("[Webhook] 端点 %d 发送失败: %s\n", epIdx, responseMsg.c_str());
                }
            }
        }
    }
    xSemaphoreTake(self->configMutex_, portMAX_DELAY);
    self->webhookTaskHandle_ = nullptr;
    WorkSchedule::workerStack = uxTaskGetStackHighWaterMark(nullptr);
    WorkSchedule::worker = 2;
    xSemaphoreGive(self->configMutex_);
    vTaskDelete(nullptr);
}

// =============================================================================
// HTTP 发送
// =============================================================================

// 剔除 Header 名/值中的 CR/LF，防止用户输入引入 HTTP 头注入
static void whStripCRLF(String& s) {
    s.replace("\r", "");
    s.replace("\n", "");
}

// 响应体仅用于诊断展示。Content-Length 已知的响应交给
// HTTPClient::writeToStream 走库内解码与终止逻辑（socket 超时兜底），
// 只丢弃超出上限的字节，防止远端大响应耗尽堆内存
class WhCappedResponseStream : public Stream {
public:
    WhCappedResponseStream(String& dst, size_t limit) : dst_(dst), limit_(limit) {}
    size_t write(uint8_t c) override {
        if (dst_.length() < limit_) {
            dst_ += (char)c;
        }
        return 1;
    }
    using Print::write;
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

private:
    String& dst_;
    size_t limit_;
};

static const uint32_t WH_BODY_IDLE_MS = 500;   // body 读取空闲窗口：连续无字节超过该时长视为 body 结束

// 读一个 body 字节：读不到则 delay 让出 CPU（替代 Stream::timedRead 忙轮询），
// 空闲超 WH_BODY_IDLE_MS 或超出总预算返回 -1
static int whReadBodyByte(NetworkClient* s, uint32_t& lastRx, uint32_t deadline) {
    for (;;) {
        int c = s->read();
        if (c >= 0) {
            lastRx = millis();
            return c;
        }
        delay(1);
        uint32_t now = millis();
        if (now - lastRx >= WH_BODY_IDLE_MS || (int32_t)(now - deadline) >= 0) {
            return -1;
        }
    }
}

// 读一行（到 \n，剔除尾部 \r）；返回内容长度
static size_t whReadLine(NetworkClient* s, char* buf, size_t cap, uint32_t deadline, uint32_t& lastRx) {
    size_t n = 0;
    while (n + 1 < cap) {
        int c = whReadBodyByte(s, lastRx, deadline);
        if (c < 0 || c == '\n') {
            break;
        }
        buf[n++] = (char)c;
    }
    while (n > 0 && buf[n - 1] == '\r') {
        n--;
    }
    buf[n] = '\0';
    return n;
}

static bool whIsHexLine(const char* buf, size_t n) {
    if (n == 0 || n > 8) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (isxdigit((unsigned char)buf[i]) == 0) {
            return false;
        }
    }
    return true;
}

// 无 Content-Length 响应的有界 body 读取（诊断用途）。
// core 3.3.11 的 writeToStream 对无长度响应在 socket 空闲时 delay(1) 无限自旋，
// 且 NetworkClient::connected() 检测不到对端 FIN（上游 issue #13059，master 已修），
// 因此这类响应不走库路径：空闲窗口 500ms 判结束，总预算 WH_HTTP_TIMEOUT。
// HTTP/1.1 下无 Content-Length 的 body 要么 chunked 要么连接定界：
// 嗅探首行是否为十六进制长度行识别 chunked，命中则解码，否则原样读取
static void whReadBodyBounded(HTTPClient& http, String& out, size_t cap) {
    out = "";
    NetworkClient* s = http.getStreamPtr();
    if (!s || !http.connected()) {
        return;
    }
    s->setTimeout(WH_BODY_IDLE_MS);   // 约束 TLS peek 的 timedRead 空闲窗口
    uint32_t deadline = millis() + WH_HTTP_TIMEOUT;
    uint32_t lastRx = millis();

    char line[24];
    size_t n = whReadLine(s, line, sizeof(line), deadline, lastRx);
    if (n > 0 && whIsHexLine(line, n)) {
        while (out.length() < cap && (int32_t)(millis() - deadline) < 0) {
            uint32_t clen = (uint32_t)strtoul(line, nullptr, 16);
            if (clen == 0) {
                break;
            }
            while (clen > 0) {
                int c = whReadBodyByte(s, lastRx, deadline);
                if (c < 0) {
                    return;
                }
                if (out.length() < cap) {
                    out += (char)c;
                }
                clen--;
            }
            // 跳过块尾 CRLF；明文 peek 空闲时瞬时返回 -1，TLS peek 空闲有界 500ms
            int c = s->peek();
            if (c == '\r') {
                whReadBodyByte(s, lastRx, deadline);
                whReadBodyByte(s, lastRx, deadline);
            } else if (c == '\n') {
                whReadBodyByte(s, lastRx, deadline);
            }
            n = whReadLine(s, line, sizeof(line), deadline, lastRx);
            if (!whIsHexLine(line, n)) {
                break;
            }
        }
        return;
    }

    out.concat(line, n);
    while (out.length() < cap) {
        int c = whReadBodyByte(s, lastRx, deadline);
        if (c < 0) {
            break;
        }
        out += (char)c;
    }
}

bool WebhookManager::sendWebhook(const WebhookQueueItem_t& item, String& responseMsg, int* httpCodeOut) {
    responseMsg.clear();
    if (httpCodeOut) *httpCodeOut = 0;
    if (item.endpoint_index >= WH_MAX_ENDPOINTS) return false;

    // 快照端点配置和遥测数据 (避免与主循环并发读写)
    WebhookEndpoint_t ep;
    WebhookTelemetry_t tel;
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    ep = config_.endpoints[item.endpoint_index];
    const bool valid = item.endpoint_index < config_.endpoint_count && ep.enabled &&
        (item.action == WH_ACTION_TEST ? item.generation == configRevision_ :
         config_.global_enabled && item.trigger_index < ep.trigger_count &&
         ep.triggers[item.trigger_index].enabled &&
         trigRt_[item.endpoint_index][item.trigger_index].generation == item.generation);
    tel = telemetry_;
    xSemaphoreGive(configMutex_);
    if (!valid) {
        responseMsg = F("Webhook configuration changed");
        if (httpCodeOut) *httpCodeOut = -1000;
        return false;
    }

    // URL 标签替换: 支持全部变量, 值做 URL 编码 (GET 场景消息通过 URL 传递)
    String url = substituteVariables(ep.url, item, tel, ep.auth_token, ep.device_key, true);
    whStripCRLF(url);

    bool success = false;
    WebhookSecureClient* secureClient = nullptr;
    {
        // http 在块作用域退出时先析构，secureClient 在块退出后释放：
        // ~HTTPClient 触达 _client 时对象必然存活（无悬垂窗口）；
        // 且仅 https 才构造 TLS 上下文，HTTP-only 发送零额外堆分配
        HTTPClient http;

        if (url.startsWith("https://")) {
            constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
            const auto available = heap_caps_get_free_size(caps);
            if (!WorkSchedule::tlsReady(available, heap_caps_get_largest_free_block(caps))) {
                ++WorkSchedule::tlsDeferred;
                if (httpCodeOut) *httpCodeOut = -1001;
                responseMsg = F("Low internal memory");
                return false;
            }
            secureClient = new (std::nothrow) WebhookSecureClient();
            if (!secureClient) {
                if (httpCodeOut) *httpCodeOut = -1001;
                ++WorkSchedule::tlsDeferred;
                responseMsg = F("TLS allocation failed");
                return false;
            }
            WorkSchedule::tlsMin = available;
            WorkSchedule::tls = 1;
            CrashRing::push(CrashRing::TAG_TLS);
            secureClient->setHandshakeTimeout(10);
            if (ep.verify_tls) {
                // 使用 ESP32 内置根证书库做完整证书链校验
                secureClient->useBuiltinCABundle();
            } else {
                // 用户显式选择跳过证书校验
                secureClient->setInsecure();
            }
            http.begin(*secureClient, url);
        } else {
            http.begin(url);
        }

        http.setTimeout(WH_HTTP_TIMEOUT);
        http.setConnectTimeout(WH_HTTP_TIMEOUT);

        // 自定义认证 Header：支持 "Name: Value" 格式，{token}/{key} 标签替换
        if (ep.auth_header[0] != '\0') {
            String spec(ep.auth_header);
            int colon = spec.indexOf(':');
            String hname, hval;
            if (colon > 0) {
                hname = spec.substring(0, colon);
                hname.trim();
                hval = spec.substring(colon + 1);
                hval.trim();
            } else {
                hname = spec;
                hname.trim();
                hval = ep.auth_token;   // 未写 Value 时默认值为 token
            }
            hval.replace("{token}", ep.auth_token);
            hval.replace("{key}", ep.device_key);
            whStripCRLF(hname);
            whStripCRLF(hval);
            if (hname.length() > 0 && hval.length() > 0) {
                http.addHeader(hname, hval);
            }
        }

        int httpCode;
        if (ep.method == WH_METHOD_GET) {
            httpCode = http.GET();
        } else {
            // POST: JSON 体走消息模板
            String payload = buildPayload(item, ep, tel);
            http.addHeader("Content-Type", "application/json");
            httpCode = http.POST(payload);
        }

        // 响应体截断读取（诊断用途）：
        // - 204/304 按 RFC 不得携带 body，跳过
        // - Content-Length 已知：writeToStream，库内解码，socket 超时兜底
        // - 无长度信息（chunked / 连接定界 / 空 body keep-alive）：走有界自读，
        //   规避 core 3.3.11 无超时自旋缺陷
        responseMsg = "";
        if (httpCode >= 0 && httpCode != 204 && httpCode != 304) {
            if (http.getSize() > 0) {
                WhCappedResponseStream respStream(responseMsg, 512);
                http.writeToStream(&respStream);
            } else if (http.getSize() < 0) {
                whReadBodyBounded(http, responseMsg, 512);
            }
        }

        success = (httpCode >= 200 && httpCode < 300);
        if (httpCodeOut) *httpCodeOut = httpCode;

        if (secureClient) WorkSchedule::sampleTls(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        http.end();
    }
    delete secureClient;
    WorkSchedule::tls = 0;
    CrashRing::push(CrashRing::TAG_TLS_END);

    return success;
}

// =============================================================================
// 通用 Payload 构建
// =============================================================================

String WebhookManager::buildPayload(const WebhookQueueItem_t& item,
                                    const WebhookEndpoint_t& ep,
                                    const WebhookTelemetry_t& tel) {
    // 通用 Webhook: POST JSON，token/key 通过 URL / Header / 消息模板的 {token}/{key} 标签发送
    // 768B 按常规字段规模选取；模板标签极端重复展开时 ArduinoJson 7 会按需从堆扩容，不会截断
    StaticJsonDocument<768> doc;

    doc["title"] = item.title;

    if (ep.message_template[0] != '\0') {
        doc["message"] = substituteVariables(ep.message_template, item, tel, ep.auth_token, ep.device_key);
    } else {
        doc["message"] = item.message;
    }

    doc["level"] = getLevelString(item.alert_level);
    doc["action"] = (item.action == WH_ACTION_RESOLVE) ? "resolve" : "trigger";
    doc["dedup_key"] = item.dedup_key;
    doc["device"] = WiFi.getHostname();
    doc["timestamp"] = item.timestamp;

    String output;
    serializeJson(doc, output);
    return output;
}

// =============================================================================
// 模板变量替换
// =============================================================================

// 对单个替换值做 URL 编码 (保留 URL 安全字符，其余按 UTF-8 字节逐个转义)
static String whUrlEncode(const String& in) {
    String out;
    out.reserve(in.length() * 3);
    for (size_t i = 0; i < in.length(); i++) {
        char c = in[i];
        if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += c;
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
            out += buf;
        }
    }
    return out;
}

String WebhookManager::substituteVariables(const String& tpl,
                                            const WebhookQueueItem_t& item,
                                            const WebhookTelemetry_t& tel,
                                            const char* token, const char* key,
                                            bool urlEncode) {
    String result = tpl;

    auto enc = [urlEncode](const String& s) { return urlEncode ? whUrlEncode(s) : s; };
    auto encC = [&enc](const char* s) { return enc(String(s ? s : "")); };

    result.replace("{title}", encC(item.title));
    result.replace("{description}", encC(item.message));
    result.replace("{level}", enc(getLevelString(item.alert_level)));
    result.replace("{device}", enc(WiFi.getHostname()));
    result.replace("{dedup_key}", encC(item.dedup_key));
    result.replace("{action}", enc((item.action == WH_ACTION_RESOLVE) ? "resolve" : "trigger"));
    result.replace("{timestamp}", enc(String(item.timestamp)));

    // 密钥标签 (插入到 payload 中): {token} → token, {key} → device key
    result.replace("{token}", encC(token));
    result.replace("{key}", encC(key));

    // 实时遥测变量
    result.replace("{soc}", enc(String(tel.soc, 1)));
    result.replace("{voltage}", enc(String(tel.voltage)));
    result.replace("{current}", enc(String(tel.current)));
    result.replace("{temperature}", enc(String(tel.temperature, 1)));
    result.replace("{ac}", enc(tel.ac_present ? I18n::get(STR_WH_AC_ON) : I18n::get(STR_WH_AC_OFF)));
    result.replace("{soh}", enc(String(tel.soh, 1)));

    return result;
}

// =============================================================================
// 统计查询
// =============================================================================

bool WebhookManager::getEndpointStats(uint8_t index, WebhookEndpointStats_t& out) const {
    if (index >= WH_MAX_ENDPOINTS) return false;
    xSemaphoreTake(configMutex_, portMAX_DELAY);
    out = stats_[index];
    xSemaphoreGive(configMutex_);
    return true;
}
