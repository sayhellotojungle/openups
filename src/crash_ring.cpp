#include "crash_ring.h"
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <string.h>

namespace CrashRing {
namespace {

constexpr uint32_t kMagic = 0x43526E67u;  // "CRNg"
constexpr uint32_t kSlots = 48;           // 8s 心跳 × 48 ≈ 6.4 分钟历史
constexpr uint32_t kHbMs = 8000;

/* 8 字节紧凑条目。heap/big 以 KB 截断至 255（内部堆总量 <300KB，够取证）。 */
struct Entry {
    uint32_t ms;
    uint8_t heap_kb;
    uint8_t big_kb;
    uint8_t aux;
    uint8_t tag;
};

struct Ctl {
    uint32_t magic;
    uint32_t reset;   // 导致本次开机的复位原因 = 上次会话的结束方式
    uint32_t boot;    // 开机序号
    uint32_t head;    // 下一写入位
    uint32_t count;   // 有效条数（封顶 kSlots）
    uint32_t last_hb; // 上次心跳 millis
    Entry ring[kSlots];
};

// RTC 慢速内存：冷启动未初始化；panic/WDT/软复位保留 → 黑匣子正需此语义。
RTC_NOINIT_ATTR Ctl g_ctl;

// 多生产者（loop/sc_analysis/webhook worker/async_tcp）共用环形缓冲
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

inline uint8_t kb8(uint32_t bytes) {
    uint32_t v = bytes / 1024u;
    return v > 255u ? 255u : (uint8_t)v;
}

const char* rst_name(uint32_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "POWERON";
        case ESP_RST_EXT:      return "EXT";
        case ESP_RST_SW:       return "SW";
        case ESP_RST_PANIC:    return "PANIC";
        case ESP_RST_INT_WDT:  return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT:      return "WDT";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_SDIO:     return "SDIO";
        default:               return "UNKNOWN";
    }
}

const char* tag_name(uint8_t t) {
    switch (t) {
        case TAG_BOOT:     return "BOOT";
        case TAG_HB:       return "HB";
        case TAG_BLE_UP:   return "BLE_UP";
        case TAG_BLE_DOWN: return "BLE_DOWN";
        case TAG_SC:       return "SC";
        case TAG_SC_END:   return "SC_END";
        case TAG_OTA:      return "OTA";
        case TAG_WH:       return "WH";
        case TAG_TLS:      return "TLS";
        case TAG_TLS_END:  return "TLS_END";
        case TAG_BLE_DOWN_OK: return "BLE_DOWN_OK";
        case TAG_BLE_FAIL: return "BLE_FAIL";
        default:           return "?";
    }
}

}  // namespace

void begin() {
    const uint32_t reason = (uint32_t)esp_reset_reason();
    if (g_ctl.magic != kMagic) {
        memset(&g_ctl, 0, sizeof(g_ctl));
        g_ctl.magic = kMagic;
        g_ctl.boot = 1;
    } else {
        g_ctl.boot++;  // 热复位：环形缓冲仍是崩溃前现场，保留不清
        // 欠压复位可能只破坏部分 RTC 字段：魔数有效不代表 head/count 未损坏
        if (g_ctl.head >= kSlots) g_ctl.head = 0;
        if (g_ctl.count > kSlots) g_ctl.count = kSlots;
    }
    g_ctl.reset = reason;
    push(TAG_BOOT, 0);
}

void push(uint8_t tag, uint8_t aux) {
    const uint32_t ms = millis();
    const uint8_t heap_kb = kb8(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    const uint8_t big_kb = kb8(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    portENTER_CRITICAL(&g_mux);  // 槽位分配与条目写入对跨核生产者原子
    uint32_t h = g_ctl.head;
    if (h >= kSlots) h = 0;
    Entry& e = g_ctl.ring[h];
    e.ms = ms;
    e.heap_kb = heap_kb;
    e.big_kb = big_kb;
    e.aux = aux;
    e.tag = tag;
    g_ctl.head = (h + 1) % kSlots;
    if (g_ctl.count < kSlots) g_ctl.count++;
    portEXIT_CRITICAL(&g_mux);
}

void heartbeat(uint8_t phase) {
    const uint32_t now = millis();
    if (g_ctl.last_hb && (uint32_t)(now - g_ctl.last_hb) < kHbMs) return;
    g_ctl.last_hb = now;
    push(TAG_HB, phase);
}

uint32_t lastHeartbeatMs() { return g_ctl.last_hb; }

String report() {
    String s;
    s.reserve(2400);
    char ln[64];
    snprintf_P(ln, sizeof(ln), PSTR("boot=%lu end_cause=%s(%lu) uptime_ms=%lu entries=%lu\r\n"),
               (unsigned long)g_ctl.boot, rst_name(g_ctl.reset), (unsigned long)g_ctl.reset,
               (unsigned long)millis(), (unsigned long)g_ctl.count);
    s += ln;
    const uint32_t start = (g_ctl.head + kSlots - g_ctl.count) % kSlots;
    for (uint32_t i = 0; i < g_ctl.count; i++) {
        const Entry& e = g_ctl.ring[(start + i) % kSlots];
        snprintf_P(ln, sizeof(ln), PSTR("%-8s aux=%2u heap=%-3u big=%-3u ms=%lu\r\n"),
                   tag_name(e.tag), (unsigned)e.aux, (unsigned)e.heap_kb,
                   (unsigned)e.big_kb, (unsigned long)e.ms);
        s += ln;
    }
    return s;
}

}  // namespace CrashRing
