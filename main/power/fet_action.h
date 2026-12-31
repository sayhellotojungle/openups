#pragma once
#include <atomic>

enum PendingFETAction {
    FET_ACTION_NONE = 0,
    FET_ACTION_DISABLE_DISCHARGE,
    FET_ACTION_ENABLE_DISCHARGE,
    FET_ACTION_DISABLE_CHARGE,
    FET_ACTION_ENABLE_CHARGE,
    FET_ACTION_DISABLE_BOTH,
    FET_ACTION_ENTER_SHIP_MODE,
    FET_ACTION_EMERGENCY_SHUTDOWN,
};

namespace power_logic {
constexpr bool restoresFet(PendingFETAction action) {
    return action == FET_ACTION_ENABLE_CHARGE || action == FET_ACTION_ENABLE_DISCHARGE;
}

constexpr int priority(PendingFETAction action) {
    switch (action) {
        case FET_ACTION_EMERGENCY_SHUTDOWN: return 5;
        case FET_ACTION_ENTER_SHIP_MODE: return 4;
        case FET_ACTION_DISABLE_BOTH: return 3;
        case FET_ACTION_DISABLE_CHARGE:
        case FET_ACTION_DISABLE_DISCHARGE: return 2;
        case FET_ACTION_ENABLE_CHARGE:
        case FET_ACTION_ENABLE_DISCHARGE: return 1;
        default: return 0;
    }
}

inline bool enqueueFet(std::atomic<PendingFETAction>& slot, PendingFETAction request) {
    if (!priority(request)) return false;
    auto current = slot.load();
    for (;;) {
        if (priority(current) > priority(request)) return false;
        if (current == request) return true;
        if (restoresFet(current) && restoresFet(request)) return false;
        auto next = priority(current) == 2 && priority(request) == 2 ? FET_ACTION_DISABLE_BOTH : request;
        if (slot.compare_exchange_weak(current, next)) return true;
    }
}
}
