#ifndef SHTC3_H
#define SHTC3_H

#include <stdint.h>
#include "i2c_interface.h"

#define SHTC3_ADDRESS       0x70

#define SHTC3_CMD_WAKEUP      0x3517
#define SHTC3_CMD_SLEEP       0xB098
#define SHTC3_CMD_READ_TF     0x7866
#define SHTC3_CMD_SOFT_RESET  0x805D

#define SHTC3_READ_INTERVAL_MS  30000
#define SHTC3_MEASURE_WAIT_MS   15
#define SHTC3_MAX_FAIL          3        // 连续 3 个读取周期（≈90s）失败视为失联
#define SHTC3_RETRY_MS          600000   // 失联后每 10 分钟重新探测

typedef enum {
    SHTC3_IDLE = 0,
    SHTC3_MEASURING,
} SHTC3_State_t;

class SHTC3 {
public:
    explicit SHTC3(I2CInterface& i2c);

    bool begin();
    void update();
    bool isAvailable() const { return available_; }
    float getTemperature() const { return temperature_; }
    float getHumidity() const { return humidity_; }

private:
    I2CInterface* i2c_;
    bool available_;
    SHTC3_State_t state_;
    unsigned long measure_start_;
    unsigned long last_read_;
    float temperature_;
    float humidity_;

    bool sendCommand(uint16_t cmd);
    bool readData(float& temperature, float& humidity);
    void markFailed(unsigned long now);
    uint8_t fail_streak_ = 0;
    unsigned long retry_at_ = 0;
};

#endif
