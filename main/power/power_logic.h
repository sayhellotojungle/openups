#pragma once
#include <algorithm>
#include <stdint.h>
#include <math.h>
#include <stddef.h>

namespace power_logic {
inline constexpr uint16_t OCV_SOC_TABLE[][2] = {

    {4200,   100},
    {4185,    98},
    {4170,    97},
    {4150,    96},
    {4125,    93},
    {4100,    91},
    {4075,    89},
    {4050,    87},
    {4025,    84},
    {4000,    82},
    {3959,    79},
    {3955,    78},
    {3930,    76},
    {3906,    73},
    {3883,    71},
    {3861,    68},
    {3852,    67},
    {3843,    66},
    {3835,    65},
    {3813,    63},
    {3780,    59},
    {3761,    56},
    {3753,    55},
    {3735,    53},
    {3729,    52},
    {3701,    48},
    {3682,    45},
    {3672,    44},
    {3664,    43},
    {3656,    42},
    {3649,    41},
    {3633,    37},
    {3620,    33},
    {3618,    32},
    {3612,    30},
    {3610,    29},
    {3603,    26},
    {3593,    22},
    {3590,    21},
    {3565,    18},
    {3540,    15},
    {3510,    12},
    {3480,    10},
    {3415,     7},
    {3350,     5},
    {3250,     3},
    {3150,     2},
    {3060,     1},
    {3000,     0}
};
inline constexpr int OCV_TABLE_SIZE = sizeof(OCV_SOC_TABLE) / sizeof(OCV_SOC_TABLE[0]);

inline float ncmSoc(uint16_t cell_mv) {
    if (cell_mv <= OCV_SOC_TABLE[OCV_TABLE_SIZE - 1][0]) return 0.0f;
    if (cell_mv >= OCV_SOC_TABLE[0][0]) return 100.0f;

    for (int i = 0; i < OCV_TABLE_SIZE - 1; i++) {
        uint16_t v1 = OCV_SOC_TABLE[i][0];
        uint16_t soc1 = OCV_SOC_TABLE[i][1];
        uint16_t v2 = OCV_SOC_TABLE[i+1][0];
        uint16_t soc2 = OCV_SOC_TABLE[i+1][1];
        if (cell_mv >= v2 && cell_mv <= v1) {
            float soc = soc2 + (cell_mv - v2) * (soc1 - soc2) / (float)(v1 - v2);
            return std::clamp(soc, 0.0f, 100.0f);
        }
    }
    return -1.0f;
}

inline constexpr uint16_t LFP_OCV_TABLE[][2] = {

    {3650, 100}, {3500, 99}, {3450, 97}, {3400, 94}, {3370, 90}, {3350, 87},

    {3250, 22}, {3230, 17}, {3200, 12}, {3150, 8}, {3100, 5},
    {3000, 3},  {2900, 2},  {2800, 1},  {2500, 0},
};
inline constexpr int LFP_OCV_TABLE_SIZE = sizeof(LFP_OCV_TABLE) / sizeof(LFP_OCV_TABLE[0]);

inline float lfpSoc(uint16_t cell_mv) {

    if (cell_mv < 3350 && cell_mv > 3250) return -1.0f;

    if (cell_mv <= LFP_OCV_TABLE[LFP_OCV_TABLE_SIZE - 1][0]) return 0.0f;
    if (cell_mv >= LFP_OCV_TABLE[0][0]) return 100.0f;

    for (int i = 0; i < LFP_OCV_TABLE_SIZE - 1; i++) {
        uint16_t v1 = LFP_OCV_TABLE[i][0];
        uint16_t soc1 = LFP_OCV_TABLE[i][1];
        uint16_t v2 = LFP_OCV_TABLE[i+1][0];
        uint16_t soc2 = LFP_OCV_TABLE[i+1][1];
        if (cell_mv >= v2 && cell_mv <= v1) {
            float soc = soc2 + (cell_mv - v2) * (soc1 - soc2) / (float)(v1 - v2);
            return std::clamp(soc, 0.0f, 100.0f);
        }
    }
    return -1.0f;
}

inline bool lfpFull(uint16_t high, uint16_t low, int16_t current, float cutoff,
                    uint32_t now, uint32_t& start) {
    if (!(high > 3450 && low >= 3400 && current > 0 && current < cutoff)) {
        start = 0;
        return false;
    }
    if (!start) {
        start = now;
        return false;
    }
    return now - start >= 60000;
}

struct ThermalState {
    bool sensorFault;
    bool overTemperature;
    bool recovered;
};

inline ThermalState thermalState(float board, float env, float limit, float recovery) {
    const bool invalid = !(board >= -50 && board <= 150 && env >= -50 && env <= 150);
    return {invalid, invalid || board > limit || env > limit,
            !invalid && !(board > recovery || env > recovery)};
}

template<class Window>
inline bool withinWindow(uint8_t current_day, uint8_t current_hour, const Window* windows, uint8_t count) {

    if (current_day > 6 || current_hour > 23) {
        return true;
    }

    if (count == 0) {
        return true;
    }

    for (uint8_t i = 0; i < count; i++) {
        const Window& window = windows[i];

        bool today_enabled = (window.day_mask & (1 << current_day)) != 0;

        if (window.start_hour < window.end_hour) {

            if (today_enabled && current_hour >= window.start_hour && current_hour < window.end_hour) {
                return true;
            }
        } else if (window.start_hour > window.end_hour) {

            uint8_t previous_day = (current_day + 6) % 7;
            bool previous_day_enabled = (window.day_mask & (1 << previous_day)) != 0;
            if ((today_enabled && current_hour >= window.start_hour) ||
                (previous_day_enabled && current_hour < window.end_hour)) {
                return true;
            }
        } else {

            if (today_enabled) {
                return true;
            }
        }
    }

    return false;
}

inline float ntc(uint32_t adc_val, const uint16_t* table, size_t table_size) {
    if (table_size < 2) return NAN;

    if (adc_val < table[0]) return NAN;
    if (adc_val > table[table_size - 1]) return NAN;

    int left = 0, right = (int)table_size - 1;
    while (left < right - 1) {
        int mid = left + (right - left) / 2;
        if (table[mid] == adc_val) return -10.0f + (float)mid;
        else if (table[mid] < adc_val) left = mid;
        else right = mid;
    }

    if (table[right] <= table[left]) return NAN;
    float ratio = (float)(adc_val - table[left]) / (float)(table[right] - table[left]);
    return -10.0f + (float)left + ratio;
}

inline uint8_t crc8(const uint8_t *ptr, uint8_t len) {
    uint8_t crc = 0;
    while (len--) {
        crc ^= *ptr++;
        for (uint8_t i = 0; i < 8; i++) {
            crc = (crc & 0x80) ? ((crc << 1) ^ 0x07) : (crc << 1);
        }
    }
    return crc;
}

inline bool decodeWords(uint8_t addr, const uint8_t* bytes, uint16_t* values, size_t count) {
    for (size_t i = 0; i < count; ++i, bytes += 4) {
        const uint8_t first[] = {static_cast<uint8_t>((addr << 1) | 1), bytes[0]};
        if ((i ? crc8(bytes, 1) : crc8(first, 2)) != bytes[1] || crc8(bytes + 2, 1) != bytes[3]) return false;
        values[i] = (bytes[0] << 8) | bytes[2];
    }
    return true;
}

}
