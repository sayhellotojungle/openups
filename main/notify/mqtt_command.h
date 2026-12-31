#pragma once
#include <cstdint>
#include <string_view>

namespace notify {
inline constexpr const char *commands[] = {
    "/command/led_brightness/set", "/command/buzzer_volume/set", "/command/hid_report_mode/set"
};
struct Command {
    uint8_t index;
    uint8_t value;
};

inline bool parseCommand(std::string_view device, std::string_view topic, std::string_view text, Command &out) {
    if (device.empty() || topic.substr(0, device.size()) != device || text.empty() || text.size() > 63) return false;
    topic.remove_prefix(device.size());
    uint8_t i = 0;
    while (i < 3 && topic != commands[i]) ++i;
    if (i == 3) return false;
    if (i == 2) {
        if (text == "mAh") text = "0";
        if (text == "mWh") text = "1";
        if (text == "%") text = "2";
    }
    const bool negative = text.front() == '-';
    if (negative) text.remove_prefix(1);
    if (text.empty()) return false;
    unsigned value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
        if (value > (i == 2 ? 2u : 100u)) return false;
    }
    if (negative && value) return false;
    out = {i, static_cast<uint8_t>(value)};
    return true;
}
}
