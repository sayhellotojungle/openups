#include "shtc3.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include "utils.h"
#include "debug.h"

SHTC3::SHTC3(I2CInterface& i2c)
    : i2c_(&i2c), available_(false),
      state_(SHTC3_IDLE), measure_start_(0), last_read_(0),
      temperature_(0), humidity_(0) {}

bool SHTC3::begin() {

    sendCommand(SHTC3_CMD_WAKEUP);
    esp_rom_delay_us(340);

    if (!i2c_->isDeviceConnected(SHTC3_ADDRESS)) {
        DBG.println("SHTC3: not found at 0x70");
        available_ = false;
        return false;
    }
    DBG.println("SHTC3: found at 0x70");

    if (!sendCommand(SHTC3_CMD_SOFT_RESET)) {
        DBG.println("SHTC3: soft reset failed");
        available_ = false;
        return false;
    }
    esp_rom_delay_us(340);

    if (!sendCommand(SHTC3_CMD_WAKEUP)) {
        DBG.println("SHTC3: wake failed");
        available_ = false;
        return false;
    }

    available_ = true;
    DBG.println("SHTC3: init OK");
    return true;
}

void SHTC3::update() {
    unsigned long now = millis();
    if (!available_) {
        // 失联后周期重探（传感器重插场景）；恢复前读数保持 0，消费端按 0 显示"无数据"
        if (!retry_at_) retry_at_ = now;
        if (uint32_t(now - retry_at_) >= SHTC3_RETRY_MS) {
            retry_at_ = now;
            begin();
        }
        return;
    }

    switch (state_) {
        case SHTC3_IDLE:

            if (now - last_read_ >= SHTC3_READ_INTERVAL_MS) {
                if (!sendCommand(SHTC3_CMD_WAKEUP)) {
                    DBG.println("SHTC3: wakeup cmd fail");
                    last_read_ = now;
                    markFailed(now);
                    break;
                }
                delay(2);
                if (!sendCommand(SHTC3_CMD_READ_TF)) {
                    DBG.println("SHTC3: read cmd fail");
                    last_read_ = now;
                    markFailed(now);
                    break;
                }
                measure_start_ = now;
                state_ = SHTC3_MEASURING;
            }
            break;

        case SHTC3_MEASURING:

            if (now - measure_start_ >= SHTC3_MEASURE_WAIT_MS) {
                float t, h;
                if (readData(t, h)) {
                    temperature_ = t;
                    humidity_ = h;
                    fail_streak_ = 0;
                } else {
                    markFailed(now);
                }
                sendCommand(SHTC3_CMD_SLEEP);
                last_read_ = now;
                state_ = SHTC3_IDLE;
            }
            break;
    }
}

void SHTC3::markFailed(unsigned long now) {
    if (++fail_streak_ < SHTC3_MAX_FAIL) return;
    available_ = false;   // 不再把失联前的陈旧读数当新鲜值无限上报
    fail_streak_ = 0;
    retry_at_ = now;
    temperature_ = 0;
    humidity_ = 0;
    DBG.println("SHTC3: marked unavailable");
}

bool SHTC3::sendCommand(uint16_t cmd) {
    uint8_t buf[2] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFF) };
    return i2c_->writeCommand(SHTC3_ADDRESS, buf, 2);
}

bool SHTC3::readData(float& temperature, float& humidity) {
    uint8_t buf[6];
    if (!i2c_->readRaw(SHTC3_ADDRESS, buf, 6)) {
        DBG.println("SHTC3: readRaw fail");
        return false;
    }

    if (Utils::shtc3Crc8(buf, 2) != buf[2]) {
        DBG.println("SHTC3: temp CRC fail");
        return false;
    }
    if (Utils::shtc3Crc8(buf + 3, 2) != buf[5]) {
        DBG.println("SHTC3: hum CRC fail");
        return false;
    }

    uint16_t raw_t = ((uint16_t)buf[0] << 8) | buf[1];
    uint16_t raw_h = ((uint16_t)buf[3] << 8) | buf[4];

    temperature = -45.0f + 175.0f * (float)raw_t / 65536.0f;
    humidity = 100.0f * (float)raw_h / 65536.0f;

    if (humidity < 0.0f) humidity = 0.0f;
    if (humidity > 100.0f) humidity = 100.0f;

    return true;
}
