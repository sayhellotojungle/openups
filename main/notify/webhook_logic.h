#pragma once
#include "webhook_types.h"
#include <cmath>
#include <cstring>

#define WH_ACTION_TRIGGER 0
#define WH_ACTION_RESOLVE 1
#define WH_ACTION_TEST 2

namespace notify {
inline float hysteresis(uint8_t source) {
    switch (source) {
        case WH_VALUE_TEMPERATURE:
        case WH_VALUE_BOARD_TEMP: return WH_HYSTERESIS_TEMP;
        case WH_VALUE_VOLTAGE:
        case WH_VALUE_INPUT_VOLTAGE: return WH_HYSTERESIS_MV;
        case WH_VALUE_CURRENT: return WH_HYSTERESIS_MA;
        default: return WH_HYSTERESIS_PCT;
    }
}

struct Trigger {
    uint32_t generation = 0, last = 0, failure = 0;
    bool active = false, delivered = false, pending = false, failed = false;
    bool hasTriggered = false;
    int previous = -1, target = -1;

    void replace() {
        const auto next = generation + 1;
        *this = {};
        generation = next;
    }

    bool evaluate(const WebhookCondition_t &c, float value, uint32_t now, uint32_t cooldown) {
        if (!std::isfinite(value) || !std::isfinite(c.threshold)) return false;
        const bool ready = !pending && (!failed || now - failure >= WH_RESEND_BACKOFF_MS);
        const bool cooled = !hasTriggered || now - last >= cooldown;
        switch (c.compare_op) {
            case WH_CMP_GT: active = active ? value >= c.threshold - hysteresis(c.source) : value > c.threshold; break;
            case WH_CMP_LT: active = active ? value <= c.threshold + hysteresis(c.source) : value < c.threshold; break;
            case WH_CMP_EQ: active = value == std::trunc(c.threshold); break;
            case WH_CMP_NE: active = value != std::trunc(c.threshold); break;
            case WH_CMP_CHANGE: {
                if (previous < 0) previous = static_cast<int>(value);
                if (target < 0 && previous != value) target = static_cast<int>(value);
                return ready && cooled && target >= 0;
            }
            default: return false;
        }
        return ready && active != delivered && (!active || cooled);
    }

    void queued(bool edge, uint32_t now) {
        if (active || edge) {
            last = now;
            hasTriggered = true;
        }
        pending = true;
    }

    void finish(const WebhookQueueItem_t &item, bool success, uint32_t now) {
        if (!pending || generation != item.generation) return;
        pending = false;
        failed = !success;
        if (success && target >= 0) {
            previous = target;
            target = -1;
        } else if (success) delivered = item.action == WH_ACTION_TRIGGER;
        else failure = now;
    }
};

inline bool sameTrigger(const WebhookTrigger_t &a, const WebhookTrigger_t &b) {
    return std::memcmp(&a.condition, &b.condition, sizeof(a.condition)) == 0 &&
           std::strcmp(a.dedup_key, b.dedup_key) == 0;
}
}
