#ifndef UTILS_H
#define UTILS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

class Utils {
public:

    static void parseFirmwareVersion(const char* versionTag,
                                     char* firmware_version, size_t fw_len,
                                     char* hardware_version, size_t hw_len);

    static uint8_t applyGammaMapping(uint8_t percent, uint8_t max_value);

    static uint8_t shtc3Crc8(const uint8_t* data, uint8_t len);

    static int parseBQ24780sDischargeCurrent(uint16_t reg_value);

    static int parseBQ24780sInputCurrent(uint16_t reg_value);

    static int parseBQ24780sIDCHG(uint16_t reg_value);

    static int parseBQ76920Protect1(uint8_t reg_value);

    static int parseBQ76920Protect2(uint8_t reg_value, uint8_t protect1_reg);

    static float parseBQ76920OvTrip(uint8_t reg_value, uint8_t gain_reg, uint8_t offset_reg);

    static float parseBQ76920UvTrip(uint8_t reg_value, uint8_t gain_reg, uint8_t offset_reg);
};

#endif
