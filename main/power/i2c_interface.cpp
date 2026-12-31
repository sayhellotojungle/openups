#include "i2c_interface.h"
#include "power_logic.h"

I2CInterface::I2CInterface() : i2cMutex(xSemaphoreCreateMutex()) {}

bool I2CInterface::initialize(int sdaPin, int sclPin, uint32_t frequency) {
    MutexGuard lock(i2cMutex, __func__);
    if (!lock.locked || !frequency) return false;
    if (bus_) return frequency_ == frequency;
    i2c_master_bus_config_t cfg{};
    cfg.i2c_port = I2C_NUM_0;
    cfg.sda_io_num = static_cast<gpio_num_t>(sdaPin);
    cfg.scl_io_num = static_cast<gpio_num_t>(sclPin);
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&cfg, &bus_) != ESP_OK) return false;
    frequency_ = frequency;
    return true;
}

bool I2CInterface::isDeviceConnected(uint8_t addr) {
    MutexGuard lock(i2cMutex, __func__);
    return lock.locked && bus_ && addr < 128 && i2c_master_probe(bus_, addr, 50) == ESP_OK;
}

void I2CInterface::scanI2CBus() {
    MutexGuard lock(i2cMutex, __func__);
    if (!lock.locked || !bus_) return;
    int count = 0;
    for (uint8_t addr = 1; addr < 127; ++addr) {
        if (i2c_master_probe(bus_, addr, 50) == ESP_OK) {
            DBG.printf("Device found at 0x%02X\n", addr);
            ++count;
        }
    }
    DBG.printf("Scan complete. Found %d device(s).\n", count);
}

bool I2CInterface::transfer(uint8_t addr, const uint8_t* tx, size_t n, uint8_t* rx, size_t m) {
    MutexGuard lock(i2cMutex, __func__);
    if (!lock.locked || !bus_ || addr >= 128 || (n && !tx) || (m && !rx) || !(n || m)) return false;
    auto& dev = devices_[addr];
    if (!dev) {
        i2c_device_config_t cfg{};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = addr;
        cfg.scl_speed_hz = frequency_;
        if (i2c_master_bus_add_device(bus_, &cfg, &dev) != ESP_OK) return false;
    }
    if (!n) return i2c_master_receive(dev, rx, m, 50) == ESP_OK;
    if (!m) return i2c_master_transmit(dev, tx, n, 50) == ESP_OK;
    return i2c_master_transmit_receive(dev, tx, n, rx, m, 50) == ESP_OK;
}

bool I2CInterface::readRegisterByte(uint8_t addr, uint8_t reg, uint8_t* value) {
    return transfer(addr, &reg, 1, value, 1);
}

bool I2CInterface::writeRegisterByte(uint8_t addr, uint8_t reg, uint8_t value) {
    const uint8_t bytes[] = {reg, value};
    return writeCommand(addr, bytes, sizeof(bytes));
}

bool I2CInterface::readRegisterWord(uint8_t addr, uint8_t reg, uint16_t* value) {
    uint8_t bytes[2];
    if (!value || !transfer(addr, &reg, 1, bytes, 2)) return false;
    *value = (bytes[1] << 8) | bytes[0];
    return true;
}

bool I2CInterface::writeRegisterWord(uint8_t addr, uint8_t reg, uint16_t value) {
    const uint8_t bytes[] = {reg, uint8_t(value), uint8_t(value >> 8)};
    return writeCommand(addr, bytes, sizeof(bytes));
}

bool I2CInterface::readRegisterByteCRC(uint8_t addr, uint8_t reg, uint8_t* value) {
    uint8_t bytes[2];
    if (!value || !transfer(addr, &reg, 1, bytes, 2)) return false;
    const uint8_t data[] = {uint8_t((addr << 1) | 1), bytes[0]};
    if (power_logic::crc8(data, 2) != bytes[1]) return false;
    *value = bytes[0];
    return true;
}

bool I2CInterface::readRegisterWordCRC(uint8_t addr, uint8_t reg, uint16_t* value) {
    return readRegistersWordCRC(addr, reg, value, 1);
}

bool I2CInterface::readRegistersWordCRC(uint8_t addr, uint8_t reg, uint16_t* values, uint8_t count) {
    uint8_t bytes[252];
    if (!values || !count || count > sizeof(bytes) / 4) return false;
    return transfer(addr, &reg, 1, bytes, count * 4) && power_logic::decodeWords(addr, bytes, values, count);
}

bool I2CInterface::writeRegisterByteCRC(uint8_t addr, uint8_t reg, uint8_t value) {
    uint8_t data[] = {uint8_t(addr << 1), reg, value, 0};
    data[3] = power_logic::crc8(data, 3);
    return writeCommand(addr, data + 1, 3);
}

bool I2CInterface::writeCommand(uint8_t addr, const uint8_t* data, uint8_t len) {
    return transfer(addr, data, len, nullptr, 0);
}

bool I2CInterface::readRaw(uint8_t addr, uint8_t* data, uint8_t len) {
    return transfer(addr, nullptr, 0, data, len);
}
