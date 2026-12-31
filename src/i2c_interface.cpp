#include "i2c_interface.h"
#include "debug.h"

I2CInterface i2cInterface;

I2CInterface::I2CInterface() : i2cBus(&Wire), initialized(false),
    i2cMutex(xSemaphoreCreateMutex()) {
}

bool I2CInterface::checkInitialized() {
    if (!initialized) {
        DBG.println("I2C Interface not initialized");
        return false;
    }
    return true;
}

bool I2CInterface::initialize(int sdaPin, int sclPin, uint32_t frequency) {
    MutexGuard lock(i2cMutex, "initialize");
    if (!lock.locked) return false;
    i2cBus->begin(sdaPin, sclPin, frequency);
    initialized = true;
    
    DBG.println("I2C Interface initialized");
    DBG.printf("I2C initialized with SDA: GPIO%d, SCL: GPIO%d, Frequency: %d Hz\n", sdaPin, sclPin, frequency);
    
    return true;
}

bool I2CInterface::isDeviceConnected(uint8_t deviceAddr) {
    MutexGuard lock(i2cMutex, "isDeviceConnected");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;
    
    i2cBus->beginTransmission(deviceAddr);
    return i2cBus->endTransmission() == 0;
}

void I2CInterface::scanI2CBus() {
    MutexGuard lock(i2cMutex, "scanI2CBus");
    if (!lock.locked) return;
    if (!checkInitialized()) return;
    
    DBG.println("\nScanning I2C bus...");
    
    int nDevices = 0;
    for (uint8_t addr = 1; addr < 127; addr++) {
        i2cBus->beginTransmission(addr);
        if (i2cBus->endTransmission() == 0) {
            DBG.printf("Device found at 0x%02X\n", addr);
            nDevices++;
        }
    }
    
    DBG.printf("Scan complete. Found %d device(s).\n", nDevices);
}

bool I2CInterface::readRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t *value) {
    MutexGuard lock(i2cMutex, "readRegisterByte");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->endTransmission(false);
    
    i2cBus->requestFrom(deviceAddr, (uint8_t)1);
    if (i2cBus->available() != 1) return false;
    
    *value = i2cBus->read();
    return true;
}

bool I2CInterface::writeRegisterByte(uint8_t deviceAddr, uint8_t reg, uint8_t value) {
    MutexGuard lock(i2cMutex, "writeRegisterByte");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->write(value);
    return i2cBus->endTransmission() == 0;
}

bool I2CInterface::readRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t *value) {
    MutexGuard lock(i2cMutex, "readRegisterWord");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->endTransmission(false);
    
    i2cBus->requestFrom(deviceAddr, (uint8_t)2);
    if (i2cBus->available() != 2) return false;
    
    uint8_t lsb = i2cBus->read();
    uint8_t msb = i2cBus->read();
    *value = (msb << 8) | lsb;
    return true;
}

bool I2CInterface::writeRegisterWord(uint8_t deviceAddr, uint8_t reg, uint16_t value) {
    MutexGuard lock(i2cMutex, "writeRegisterWord");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->write(value & 0xFF);        // LSB（BQ24780S SMBus 低字节在前）
    i2cBus->write((value >> 8) & 0xFF);  // MSB
    return i2cBus->endTransmission() == 0;
}

uint8_t I2CInterface::CRC8(const uint8_t *ptr, uint8_t len) {
    uint8_t crc = 0;
    while (len--) {
        crc ^= *ptr++;
        for (uint8_t i = 0; i < 8; i++) {
            crc = (crc & 0x80) ? ((crc << 1) ^ 0x07) : (crc << 1);
        }
    }
    return crc;
}

bool I2CInterface::readRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t *value) {
    MutexGuard lock(i2cMutex, "readRegisterByteCRC");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->endTransmission(false);
    
    i2cBus->requestFrom(deviceAddr, (uint8_t)2);
    if (i2cBus->available() != 2) return false;
    
    uint8_t data = i2cBus->read();
    uint8_t crc = i2cBus->read();
    
    uint8_t buf[2] = { (uint8_t)((deviceAddr << 1) | 0x01), data };
    if (CRC8(buf, 2) != crc) {
        DBG.printf("CRC failed: device 0x%02X, reg 0x%02X\n", deviceAddr, reg);
        return false;
    }
    
    *value = data;
    return true;
}
bool I2CInterface::readRegisterWordCRC(uint8_t deviceAddr, uint8_t reg, uint16_t *value) {
    MutexGuard lock(i2cMutex, "readRegisterWordCRC");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->endTransmission(false);
    
    i2cBus->requestFrom(deviceAddr, (uint8_t)4);
    if (i2cBus->available() != 4) return false;
    
    uint8_t dataH = i2cBus->read();
    uint8_t crcH = i2cBus->read();
    uint8_t dataL = i2cBus->read();
    uint8_t crcL = i2cBus->read();
    
    uint8_t readAddr = (deviceAddr << 1) | 0x01;
    uint8_t bufH[2] = { readAddr, dataH };
    if (CRC8(bufH, 2) != crcH) {
        DBG.println("CRC failed: High Byte");
        return false;
    }
    
    uint8_t bufL[1] = { dataL };
    if (CRC8(bufL, 1) != crcL) {
        DBG.println("CRC failed: Low Byte");
        return false;
    }
    
    *value = ((uint16_t)dataH << 8) | dataL;
    return true;
}

bool I2CInterface::readRegistersWordCRC(uint8_t deviceAddr, uint8_t startReg, uint16_t *values, uint8_t count) {
    MutexGuard lock(i2cMutex, "readRegistersWordCRC");
    if (!lock.locked) return false;
    if (!checkInitialized() || values == nullptr || count == 0) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(startReg);
    i2cBus->endTransmission(false);

    uint8_t totalBytes = count * 4; // 每个 word: dataH + crcH + dataL + crcL
    i2cBus->requestFrom(deviceAddr, totalBytes);
    if (i2cBus->available() != totalBytes) return false;

    uint8_t readAddr = (deviceAddr << 1) | 0x01;

    for (uint8_t i = 0; i < count; i++) {
        uint8_t dataH = i2cBus->read();
        uint8_t crcH = i2cBus->read();
        uint8_t dataL = i2cBus->read();
        uint8_t crcL = i2cBus->read();

        // BQ76920 块读 CRC 规则（数据手册 8.3.1.4）：
        // 仅块内首个数据字节的 CRC 覆盖 {slave address, data}，
        // 其余数据字节的 CRC 仅覆盖数据本身（初值 0）
        if (i == 0) {
            uint8_t bufH[2] = { readAddr, dataH };
            if (CRC8(bufH, 2) != crcH) return false;
        } else {
            if (CRC8(&dataH, 1) != crcH) return false;
        }

        uint8_t bufL[1] = { dataL };
        if (CRC8(bufL, 1) != crcL) return false;

        values[i] = ((uint16_t)dataH << 8) | dataL;
    }
    return true;
}


bool I2CInterface::writeRegisterByteCRC(uint8_t deviceAddr, uint8_t reg, uint8_t value) {
    MutexGuard lock(i2cMutex, "writeRegisterByteCRC");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    uint8_t buf[3] = { (uint8_t)(deviceAddr << 1), reg, value };
    uint8_t crc = CRC8(buf, 3);

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(reg);
    i2cBus->write(value);
    i2cBus->write(crc);
    return i2cBus->endTransmission() == 0;
}

bool I2CInterface::writeCommand(uint8_t deviceAddr, const uint8_t* data, uint8_t len) {
    MutexGuard lock(i2cMutex, "writeCommand");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->beginTransmission(deviceAddr);
    i2cBus->write(data, len);
    return i2cBus->endTransmission() == 0;
}

bool I2CInterface::readRaw(uint8_t deviceAddr, uint8_t* data, uint8_t len) {
    MutexGuard lock(i2cMutex, "readRaw");
    if (!lock.locked) return false;
    if (!checkInitialized()) return false;

    i2cBus->requestFrom(deviceAddr, len);
    if (i2cBus->available() < len) return false;

    for (uint8_t i = 0; i < len; i++) {
        data[i] = i2cBus->read();
    }
    return true;
}
