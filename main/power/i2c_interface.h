#ifndef I2C_INTERFACE_H
#define I2C_INTERFACE_H

#include "runtime.h"
#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "debug.h"

class I2CInterface {
public:
    I2CInterface();

    bool initialize(int sdaPin, int sclPin, uint32_t frequency = 100000);
    bool isDeviceConnected(uint8_t deviceAddr);
    void scanI2CBus();

    bool readRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t *value);
    bool writeRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t value);
    bool readRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t *value);
    bool writeRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t value);

    bool readRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t *value);
    bool readRegisterWordCRC(uint8_t deviceAddr, uint8_t reg, uint16_t *value);
    bool readRegistersWordCRC(uint8_t deviceAddr, uint8_t startReg, uint16_t *values, uint8_t count);
    bool writeRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t value);

    bool writeCommand(uint8_t deviceAddr, const uint8_t* data, uint8_t len);
    bool readRaw(uint8_t deviceAddr, uint8_t* data, uint8_t len);

private:
    i2c_master_bus_handle_t bus_{};
    i2c_master_dev_handle_t devices_[128]{};
    uint32_t frequency_{};
    bool transfer(uint8_t addr, const uint8_t* tx, size_t n, uint8_t* rx, size_t m);
    SemaphoreHandle_t i2cMutex;

    struct MutexGuard {
        SemaphoreHandle_t& sem;
        const char* op;
        bool locked;

        inline static unsigned long s_lastTimeoutLogMs = 0;
        MutexGuard(SemaphoreHandle_t& s, const char* operation)
            : sem(s), op(operation),
              locked(s && xSemaphoreTake(s, pdMS_TO_TICKS(20)) == pdTRUE) {}
        ~MutexGuard() {
            if (locked) {
                xSemaphoreGive(sem);
            } else {
                unsigned long now = millis();
                if (now - s_lastTimeoutLogMs > 5000) {
                    s_lastTimeoutLogMs = now;
                    DBG.printf("I2C: lock timeout on %s (bus stuck?)\n", op);
                }
            }
        }
    };

};
#endif
