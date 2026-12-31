#ifndef I2C_INTERFACE_H
#define I2C_INTERFACE_H

#include <Arduino.h>
#include <Wire.h>
#include "debug.h"

class I2CInterface {
public:
    I2CInterface();
    
    // 初始化和管理
    bool initialize(int sdaPin, int sclPin, uint32_t frequency = 100000);
    bool isDeviceConnected(uint8_t deviceAddr);
    void scanI2CBus();
    
    // 基本读写操作
    bool readRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t *value);
    bool writeRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t value);
    bool readRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t *value);
    bool writeRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t value);
    
    // CRC校验读写操作
    bool readRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t *value);
    bool readRegisterWordCRC(uint8_t deviceAddr, uint8_t reg, uint16_t *value);
    bool readRegistersWordCRC(uint8_t deviceAddr, uint8_t startReg, uint16_t *values, uint8_t count);
    bool writeRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t value);

    // 原始I2C操作（无寄存器地址，适用于命令式协议如SHTC3）
    bool writeCommand(uint8_t deviceAddr, const uint8_t* data, uint8_t len);
    bool readRaw(uint8_t deviceAddr, uint8_t* data, uint8_t len);

private:
    TwoWire* i2cBus;
    bool initialized;
    SemaphoreHandle_t i2cMutex;

    // RAII 互斥锁：保证 I2C 事务跨任务原子性（web/MQTT 任务与主循环并发访问）
    struct MutexGuard {
        SemaphoreHandle_t& sem;
        const char* op;
        bool locked;
        // 超时日志全局限频（5s 一条）：每个 MutexGuard 只存活一个事务，
        // 若用实例成员限频，总线挂起时每次 20ms 超时都会各打一条 → 日志风暴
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

    bool checkInitialized();
    static uint8_t CRC8(const uint8_t *ptr, uint8_t len);
};

#endif
