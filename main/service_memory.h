#pragma once
#include "esp_heap_caps.h"
#include <atomic>
#include <cstdint>

namespace service_memory {
inline std::atomic<bool> busy{false};
inline std::atomic<bool> alertWaiting{false};
inline std::atomic<uint32_t> deferred{0}, shed{0};
inline constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
inline constexpr auto external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

inline bool room(unsigned kib, unsigned block) {
    return heap_caps_get_free_size(internal) >= kib * 1024u &&
           heap_caps_get_largest_free_block(internal) >= block * 1024u;
}

inline bool background() {
    if (!busy.load() && room(24, 6)) return true;
    ++shed;
    return false;
}

class Lease {
    bool held_ = false;
public:
    Lease() = default;
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    ~Lease() { release(); }
    void release() {
        if (held_) {
            held_ = false;
            busy.store(false);
        }
    }
    bool acquire(bool tls, unsigned minimum, unsigned block, bool alert = false) {
        if (!held_ && (alert || !alertWaiting.load()) && !busy.exchange(true)) {
            held_ = true;
            if (room(minimum, block) && (!tls ||
                (heap_caps_get_free_size(external) >= 98304 && heap_caps_get_largest_free_block(external) >= 24576) ||
                room(minimum + 56, 24))) return true;
            release();
        }
        ++deferred;
        return false;
    }
};
}
