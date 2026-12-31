#pragma once
#include "webhook_types.h"
#include <atomic>
#include <stddef.h>

namespace WorkSchedule {
inline std::atomic<uint32_t> pending{0}, worker{0}, analysis{0}, tls{0}, waiting{0};
inline std::atomic<uint32_t> bleRequested{0}, urgent{0};
inline std::atomic<uint32_t> workerStarts{0}, workerBefore{0}, workerAfter{0}, workerStack{0};
inline std::atomic<uint32_t> tlsMin{0}, tlsDeferred{0}, analysisBefore{0}, analysisAfter{0}, analysisStack{0};
inline bool busy() { return worker.load() || analysis.load(); }
inline bool canStartBle(bool telemetry) { return !busy() && (!telemetry || !waiting.load()); }
inline bool canStartAnalysis(bool ble) { return !ble && !busy() && !waiting.load() && !bleRequested.load(); }
inline bool tlsReady(size_t available, size_t largest) { return available >= 73728 && largest >= 20480; }
inline void sampleTls(uint32_t value) {
    auto lowest = tlsMin.load();
    while (value < lowest && !tlsMin.compare_exchange_weak(lowest, value)) {}
}
}

class WebhookBacklog {
    struct Entry { WebhookQueueItem_t item; bool urgent; } entries_[WH_QUEUE_SIZE + 3];
    unsigned count_ = 0;
public:
    unsigned size() const { return count_; }
    bool urgent() const { return count_ && entries_[0].urgent; }
    bool push(const WebhookQueueItem_t& item, bool urgent, bool retry = false) {
        if (count_ >= WH_QUEUE_SIZE + (retry ? 3 : urgent ? 2 : 0)) return false;
        unsigned i = count_++;
        while (i && urgent && !entries_[i-1].urgent) {
            entries_[i] = entries_[i-1];
            --i;
        }
        entries_[i] = {item, urgent};
        return true;
    }
    bool pop(WebhookQueueItem_t& item) {
        if (!count_) return false;
        item = entries_[0].item;
        --count_;
        for (unsigned i = 0; i < count_; ++i) entries_[i] = entries_[i+1];
        return true;
    }
};
