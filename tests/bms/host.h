#pragma once
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "event_types.h"

inline unsigned long nowMs;
inline unsigned long millis() { return nowMs; }
inline void delay(unsigned long ms) { nowMs += ms; }
inline uint32_t getTimestamp() { return nowMs / 1000; }
inline void esp_rom_delay_us(unsigned) {}
using gpio_num_t = int;
constexpr int BQ76920_I2CVCC_PIN = 7;
inline bool powered;
inline void gpio_set_level(int pin, int level) {
    assert(pin == BQ76920_I2CVCC_PIN);
    powered = level;
}
using SemaphoreHandle_t = void*;
inline SemaphoreHandle_t g_spiffs_mutex = nullptr;
constexpr int portMAX_DELAY = -1;
inline bool xSemaphoreTake(void*, int) { return true; }
inline void xSemaphoreGive(void*) {}
inline struct Debug {
    void println(const char*) {}
    void printf(const char*, ...) {}
} DBG;

struct EventBus {
    EventCallback alarm = nullptr;
    static EventBus& getInstance() { static EventBus bus; return bus; }
    void subscribe(EventType t, EventCallback cb) {
        if (t == EVT_BMS_ALARM_INTERRUPT) alarm = cb;
    }
    void publish(EventType t, void* data) {
        if (t == EVT_BMS_ALARM_INTERRUPT && alarm) alarm(t, data);
    }
    void publishInt(EventType, int) {}
};

struct PowerNvs {
    std::map<std::string, std::vector<uint8_t>> values;
    struct Batch { explicit Batch(PowerNvs&) {} };
    void open(const char*) {}
    void putBytes(const char* k, const void* p, size_t n) {
        auto bytes = static_cast<const uint8_t*>(p);
        values[k].assign(bytes, bytes + n);
    }
    void getBytes(const char* k, void* p, size_t n) {
        auto it = values.find(k);
        if (it != values.end() && it->second.size() == n) memcpy(p, it->second.data(), n);
    }
#define VALUE(name, type) \
    type get##name(const char* k, type v) { getBytes(k, &v, sizeof v); return v; } \
    void put##name(const char* k, type v) { putBytes(k, &v, sizeof v); }
    VALUE(Float, float)
    VALUE(UInt, uint32_t)
    VALUE(ULong64, uint64_t)
    VALUE(UChar, uint8_t)
#undef VALUE
};

struct I2CInterface {
    uint8_t reg[256]{};
    int failWrite = -1, failRead = -1, failures = 0;
    std::vector<uint8_t> fetWrites;
    void word(int r, uint16_t v) { reg[r] = v >> 8; reg[r+1] = v; }
    bool isDeviceConnected(int addr) { return powered && addr == 0x08; }
    bool readRegisterByteCRC(int addr, int r, uint8_t* out) {
        assert(isDeviceConnected(addr));
        if (r == failRead) { ++failures; return false; }
        *out = reg[r];
        return true;
    }
    bool readRegisterWordCRC(int addr, int r, uint16_t* out) {
        uint8_t hi, lo;
        if (!readRegisterByteCRC(addr, r, &hi) || !readRegisterByteCRC(addr, r+1, &lo)) return false;
        *out = (hi << 8) | lo;
        return true;
    }
    bool readRegistersWordCRC(int addr, int r, uint16_t* out, int n) {
        for (int i = 0; i < n; ++i)
            if (!readRegisterWordCRC(addr, r + 2*i, out+i)) return false;
        return true;
    }
    bool writeRegisterByteCRC(int addr, int r, uint8_t v) {
        assert(isDeviceConnected(addr));
        if (r == failWrite) { ++failures; return false; }
        if (r == 0x00) reg[r] &= ~v;
        else reg[r] = v;
        if (r == 0x05) fetWrites.push_back(v & 3);
        return true;
    }
};
