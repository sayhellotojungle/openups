#include "utils.h"
#include <string.h>
#include <math.h>
#include <stdlib.h>

void Utils::parseFirmwareVersion(const char* versionTag,
                                  char* firmware_version, size_t fw_len,
                                  char* hardware_version, size_t hw_len) {
    if (fw_len == 0 || hw_len == 0) return;
    if (versionTag == nullptr || strlen(versionTag) == 0) {
        strncpy(firmware_version, "UNKNOWN", fw_len - 1);
        firmware_version[fw_len - 1] = '\0';
        strncpy(hardware_version, "UNKNOWN", hw_len - 1);
        hardware_version[hw_len - 1] = '\0';
        return;
    }

    const char* sigPos = strstr(versionTag, "SIG:");
    const char* verPos = strstr(versionTag, ":VER:");

    if (sigPos == nullptr || verPos == nullptr) {
        strncpy(firmware_version, "INVALID", fw_len - 1);
        firmware_version[fw_len - 1] = '\0';
        strncpy(hardware_version, "INVALID", hw_len - 1);
        hardware_version[hw_len - 1] = '\0';
        return;
    }

    const char* nameStart = sigPos + 4;
    size_t nameLen = verPos - nameStart;

    if (nameLen > 0 && nameLen < hw_len) {
        strncpy(hardware_version, nameStart, nameLen);
        hardware_version[nameLen] = '\0';
    } else {
        strncpy(hardware_version, "UNKNOWN", hw_len - 1);
        hardware_version[hw_len - 1] = '\0';
    }

    const char* versionStart = verPos + 5;
    strncpy(firmware_version, versionStart, fw_len - 1);
    firmware_version[fw_len - 1] = '\0';
}

uint8_t Utils::applyGammaMapping(uint8_t percent, uint8_t max_value) {
    if (percent == 0) return 0;
    if (percent >= 100) return max_value;

    const float gamma = 1.6f;
    const float offset = 15.0f;

    float normalized_in = static_cast<float>(percent) / 100.0f;
    float shifted_in = normalized_in + (offset / 100.0f);
    float base_shift = offset / 100.0f;

    float numerator = powf(shifted_in, gamma) - powf(base_shift, gamma);
    float denominator = powf(1.0f + base_shift, gamma) - powf(base_shift, gamma);
    float normalized_out = numerator / denominator;

    uint8_t result = static_cast<uint8_t>(normalized_out * max_value + 0.5f);
    if (result > max_value) result = max_value;
    if (result == 0 && percent > 0) result = 1;

    return result;
}

int Utils::parseBQ24780sDischargeCurrent(uint16_t reg_value) {

    int current_ma = 0;
    if (reg_value & (1 << 9))  current_ma += 512;
    if (reg_value & (1 << 10)) current_ma += 1024;
    if (reg_value & (1 << 11)) current_ma += 2048;
    if (reg_value & (1 << 12)) current_ma += 4096;
    if (reg_value & (1 << 13)) current_ma += 8192;
    if (reg_value & (1 << 14)) current_ma += 16384;

    return current_ma;
}

int Utils::parseBQ24780sInputCurrent(uint16_t reg_value) {

    int current_ma = 0;
    if (reg_value & (1 << 7))  current_ma += 128;
    if (reg_value & (1 << 8))  current_ma += 256;
    if (reg_value & (1 << 9))  current_ma += 512;
    if (reg_value & (1 << 10)) current_ma += 1024;
    if (reg_value & (1 << 11)) current_ma += 2048;
    if (reg_value & (1 << 12)) current_ma += 4096;

    return current_ma;
}

int Utils::parseBQ76920Protect1(uint8_t reg_value) {

    int rsns = (reg_value >> 7) & 0x01;

    uint8_t scd_thresh = reg_value & 0x07;

    const int scd_threshold_low_mv[] = {22, 33, 44, 56, 67, 78, 89, 100};

    const int scd_threshold_high_mv[] = {44, 67, 89, 111, 133, 155, 178, 200};

    int threshold_mv;
    if (rsns == 0) {
        threshold_mv = scd_threshold_low_mv[scd_thresh];
    } else {
        threshold_mv = scd_threshold_high_mv[scd_thresh];
    }

    return threshold_mv * 200;
}

int Utils::parseBQ76920Protect2(uint8_t reg_value, uint8_t protect1_reg) {

    int rsns = (protect1_reg >> 7) & 0x01;

    uint8_t ocd_thresh = reg_value & 0x0F;

    const int ocd_threshold_low_mv[] = {8, 11, 14, 17, 19, 22, 25, 28, 31, 33, 36, 39, 42, 44, 47, 50};

    const int ocd_threshold_high_mv[] = {17, 22, 28, 33, 39, 44, 50, 56, 61, 67, 72, 78, 83, 89, 94, 100};

    int threshold_mv;
    if (rsns == 0) {
        threshold_mv = ocd_threshold_low_mv[ocd_thresh];
    } else {
        threshold_mv = ocd_threshold_high_mv[ocd_thresh];
    }

    return threshold_mv * 200;
}

float Utils::parseBQ76920OvTrip(uint8_t reg_value, uint8_t gain_reg, uint8_t offset_reg) {

    float bq_gain_uv = 365.0f + gain_reg;

    int bq_offset = static_cast<int8_t>(offset_reg);

    uint16_t fullAdc = ((uint16_t)reg_value << 4) | 0x08;
    fullAdc |= 0x2000;

    float voltage_mV = (fullAdc * bq_gain_uv) / 1000.0f + bq_offset;

    return voltage_mV;
}

float Utils::parseBQ76920UvTrip(uint8_t reg_value, uint8_t gain_reg, uint8_t offset_reg) {

    float bq_gain_uv = 365.0f + gain_reg;

    int bq_offset = static_cast<int8_t>(offset_reg);

    uint16_t fullAdc = ((uint16_t)reg_value << 4);
    fullAdc |= 0x1000;

    float voltage_mV = (fullAdc * bq_gain_uv) / 1000.0f + bq_offset;

    return voltage_mV;
}

uint8_t Utils::shtc3Crc8(const uint8_t* data, uint8_t len) {
    uint8_t crc = 0xFF;
    for (uint8_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : (crc << 1);
        }
    }
    return crc;
}
