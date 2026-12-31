#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace shtc3_sim {
struct Reply {
    uint8_t bytes[6]{};
    uint8_t length = 0;
};

struct Responses {
    Reply temperature;
    Reply humidity;
    Reply identity;

    Reply select(uint16_t cmd) const {
        switch (cmd) {
            case 0x7ca2: case 0x7866: case 0x6458: case 0x609c: return temperature;
            case 0x5c24: case 0x58e0: case 0x44de: case 0x401a: return humidity;
            case 0xefc8: return identity;
            default: return {};
        }
    }
};

inline Responses encode(float temperature, float humidity) {
    auto word = [](uint8_t* dest, uint16_t value) {
        dest[0] = value >> 8;
        dest[1] = value & 255;
        uint8_t crc = 0xff;
        for (int i = 0; i < 2; ++i) {
            crc ^= dest[i];
            for (int b = 0; b < 8; ++b) crc = (crc << 1) ^ ((crc & 0x80) ? 0x31 : 0);
        }
        dest[2] = crc;
    };
    Responses r{};
    temperature = std::clamp(temperature, -40.f, 125.f);
    humidity = std::clamp(humidity, 0.f, 100.f);
    word(r.temperature.bytes, (temperature + 45.f) * 65535.f / 175.f);
    word(r.temperature.bytes + 3, humidity * 65535.f / 100.f);
    std::rotate_copy(r.temperature.bytes, r.temperature.bytes + 3, r.temperature.bytes + 6, r.humidity.bytes);
    word(r.identity.bytes, 0x0807);
    r.temperature.length = r.humidity.length = 6;
    r.identity.length = 3;
    return r;
}
}
