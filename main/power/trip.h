#pragma once
#include <cmath>
#include <cstdint>

namespace power_logic {
inline bool trip(uint16_t mv, float gain, float offset, bool over, uint8_t &out) {
    if (!(gain > 0) || !std::isfinite(gain) || !std::isfinite(offset)) return false;
    const float raw = ((mv - offset) / gain - (over ? 8200 : 4096)) / 16;
    const float code = over ? std::floor(raw) : std::ceil(raw);
    if (!(code >= 0 && code <= 255)) return false;
    out = static_cast<uint8_t>(code);
    return true;
}
}
