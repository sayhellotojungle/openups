#include "bq24780s.h"
#include "i2c_interface.h"
#include "hardware_interface.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include "debug.h"

BQ24780S::BQ24780S(I2CInterface* i2c)
    : i2c(i2c)
    , initialized_(false)
    , current_iadp_gain_(BQ24780SConst::IadpGain::Gain20x)
    , current_idchg_gain_(BQ24780SConst::IdchgGain::Gain16x) {
}

bool BQ24780S::begin() {
    if (i2c == nullptr) {
        DBG.println("BQ24780S: I2C interface not available");
        return false;
    }

    initialized_ = true;
    const bool inhibited = setCharging(false);
    const bool current_zero = setChargeCurrent(0);
    const bool voltage_zero = setChargeVoltage(0);
    if (!inhibited || !current_zero || !voltage_zero) return false;

    uint16_t device_id = 0;
    if (readRegister(0xFF, &device_id)) {
        if (device_id == 0x38) {
            chip_variant_ = BQ24780SConst::ChipVariant::BQ24800;
            DBG.println("BQ24780S: Detected BQ24800 (DeviceID=0x38)");
        } else {
            chip_variant_ = BQ24780SConst::ChipVariant::BQ24780S;
            DBG.printf("BQ24780S: Detected BQ24780S (DeviceID=0x%02X)\n", device_id);
        }
    } else {
        return false;
    }

    DBG.println("BQ24780S: Initialized successfully");
    return true;
}

bool BQ24780S::applyHardwareConfig(const HardwareConfig& config) {
    if (!initialized_) {
        DBG.println("BQ24780S: Not initialized, cannot apply config");
        return false;
    }

    DBG.println("BQ24780S: Applying hardware configuration...");
    bool success = true;

    if (setIadpGain(config.iadp_gain)) {
        DBG.printf("BQ24780S: IADP gain set to %s\n",
                     config.iadp_gain == BQ24780SConst::IadpGain::Gain20x ? "20x" : "40x");
    } else {
        DBG.println("BQ24780S: Failed to set IADP gain");
        success = false;
    }

    if (setIdchgGain(config.idchg_gain)) {
        DBG.printf("BQ24780S: IDCHG gain set to %s\n",
                     config.idchg_gain == BQ24780SConst::IdchgGain::Gain8x ? "8x" : "16x");
    } else {
        DBG.println("BQ24780S: Failed to set IDCHG gain");
        success = false;
    }

    if (configureMonitoringOutputs(config.enable_idchg_monitor, config.enable_pmon_monitor)) {
        DBG.printf("BQ24780S: Monitoring outputs configured (IDCHG=%s, PMON=%s)\n",
                      config.enable_idchg_monitor ? "EN" : "DIS",
                      config.enable_pmon_monitor ? "EN" : "DIS");
    } else {
        DBG.println("BQ24780S: Failed to configure monitoring outputs");
        success = false;
    }

    if (configureDischargeRegulation(config.enable_discharge_regulation)) {
        DBG.printf("BQ24780S: Discharge regulation %s\n",
                      config.enable_discharge_regulation ? "enabled" : "disabled");
    } else {
        DBG.println("BQ24780S: Failed to configure discharge regulation");
        success = false;
    }

    if (setHybridPowerBoost(config.enable_hybrid_boost)) {
        DBG.printf("BQ24780S: Hybrid power boost %s\n",
                      config.enable_hybrid_boost ? "enabled" : "disabled");
    } else {
        DBG.println("BQ24780S: Failed to configure hybrid power boost");
        success = false;
    }

    if (setInputCurrentLimit(config.input_current_limit)) {
        DBG.printf("BQ24780S: Input current limit set to %u mA\n", config.input_current_limit);
    } else {
        DBG.println("BQ24780S: Failed to set input current limit");
        success = false;
    }

    if (setDischargeCurrentLimit(config.discharge_current_max)) {
        DBG.printf("BQ24780S: Discharge current limit set to %u mA\n", config.discharge_current_max);
    } else {
        DBG.println("BQ24780S: Failed to set discharge current limit");
        success = false;
    }

    if (success) {
        DBG.println("BQ24780S: Hardware configuration applied successfully");
    } else {
        DBG.println("BQ24780S: Hardware configuration completed with errors");
    }

    return success;
}

bool BQ24780S::isConnected() {
    if (i2c == nullptr) {
        return false;
    }

    unsigned long current_time = millis();
    unsigned long ttl = last_connection_status_ ? 5000UL : 1000UL;
    if (last_connection_check_time_ && current_time - last_connection_check_time_ < ttl) {

        return last_connection_status_;
    }

    last_connection_status_ = i2c->isDeviceConnected(BQ24780SConst::ADDRESS);
    last_connection_check_time_ = current_time;

    return last_connection_status_;
}

bool BQ24780S::readRegister(uint8_t reg, uint16_t *value) {
    if (!initialized_ || i2c == nullptr) {
        return false;
    }

    bool result = i2c->readRegisterWord(BQ24780SConst::ADDRESS, reg, value);
    last_connection_status_ = result;

    last_connection_check_time_ = millis();

    return result;
}

bool BQ24780S::writeRegister(uint8_t reg, uint16_t value) {
    if (!initialized_ || i2c == nullptr) {
        return false;
    }

    bool result = i2c->writeRegisterWord(BQ24780SConst::ADDRESS, reg, value);
    last_connection_status_ = result;

    last_connection_check_time_ = millis();

    return result;
}

bool BQ24780S::setIadpGain(BQ24780SConst::IadpGain gain) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &reg_value)) {
        DBG.println("BQ24780S: Failed to read CHARGE_OPTION0 for IADP gain");
        return false;
    }

    if (gain == BQ24780SConst::IadpGain::Gain40x) {
        reg_value |= 0x0010;
    } else {
        reg_value &= ~0x0010;
    }

    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION0, reg_value);
    if (result) {
        current_iadp_gain_ = gain;
        DBG.printf("BQ24780S: IADP gain set to %s (bit4=%d)\n",
                      gain == BQ24780SConst::IadpGain::Gain20x ? "20x" : "40x",
                      (reg_value >> 4) & 0x01);
    } else {
        DBG.println("BQ24780S: Failed to write IADP gain");
    }
    return result;
}

bool BQ24780S::setIdchgGain(BQ24780SConst::IdchgGain gain) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &reg_value)) {
        DBG.println("BQ24780S: Failed to read CHARGE_OPTION0 for IDCHG gain");
        return false;
    }

    if (gain == BQ24780SConst::IdchgGain::Gain16x) {
        reg_value |= 0x0008;
    } else {
        reg_value &= ~0x0008;
    }

    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION0, reg_value);
    if (result) {
        current_idchg_gain_ = gain;
        DBG.printf("BQ24780S: IDCHG gain set to %s (bit3=%d)\n",
                      gain == BQ24780SConst::IdchgGain::Gain8x ? "8x" : "16x",
                      (reg_value >> 3) & 0x01);
    } else {
        DBG.println("BQ24780S: Failed to write IDCHG gain");
    }
    return result;
}

bool BQ24780S::configureMonitoringOutputs(bool enable_idchg, bool enable_pmon) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;

    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION1, &reg_value)) {
        DBG.println("BQ24780S: Failed to read CHARGE_OPTION1 for monitoring config");
        return false;
    }

    if (enable_idchg) {
        reg_value |= 0x0800;
    } else {
        reg_value &= ~0x0800;
    }

    if (enable_pmon) {
        reg_value |= 0x0400;
    } else {
        reg_value &= ~0x0400;
    }

    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION1, reg_value);
    if (result) {
        DBG.printf("BQ24780S: Monitoring outputs configured (EN_IDCHG=%d, EN_PMON=%d)\n",
                      (reg_value >> 11) & 0x01,
                      (reg_value >> 10) & 0x01);
    } else {
        DBG.println("BQ24780S: Failed to configure monitoring outputs");
    }
    return result;
}

bool BQ24780S::configureDischargeRegulation(bool enable) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;

    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION3, &reg_value)) {
        DBG.println("BQ24780S: Failed to read CHARGE_OPTION3 for discharge regulation");
        return false;
    }

    if (enable) {
        reg_value |= 0x8000;
    } else {
        reg_value &= ~0x8000;
    }

    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION3, reg_value);
    if (result) {
        DBG.printf("BQ24780S: Discharge regulation %s (bit15=%d)\n",
                      enable ? "enabled" : "disabled",
                      (reg_value >> 15) & 0x01);
    } else {
        DBG.println("BQ24780S: Failed to configure discharge regulation");
    }
    return result;
}

bool BQ24780S::setHybridPowerBoost(bool enable) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;

    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION3, &reg_value)) {
        DBG.println("BQ24780S: Failed to read CHARGE_OPTION3 for hybrid boost");
        return false;
    }

    if (enable) {
        reg_value |= 0x0004;
    } else {
        reg_value &= ~0x0004;
    }

    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION3, reg_value);
    if (!result) {
        DBG.println("BQ24780S: Failed to set hybrid power boost");
        return false;
    }

    if (chip_variant_ == BQ24780SConst::ChipVariant::BQ24800) {
        uint16_t reg2_value;
        if (readRegister(BQ24780SConst::Registers::CHARGE_OPTION2, &reg2_value)) {
            if (enable) {
                reg2_value |= (1 << BQ24780SConst::Registers::CHARGE_OPTION2_EN_BATT_BOOST_BIT);
            } else {
                reg2_value &= ~(1 << BQ24780SConst::Registers::CHARGE_OPTION2_EN_BATT_BOOST_BIT);
            }
            if (!writeRegister(BQ24780SConst::Registers::CHARGE_OPTION2, reg2_value)) {
                DBG.println("BQ24800: Failed to set EN_BATT_BOOST");
                return false;
            }
        } else return false;
    }

    DBG.printf("BQ24780S: Hybrid power boost %s\n", enable ? "enabled" : "disabled");
    return true;
}

bool BQ24780S::setVsysMin(uint16_t voltage_mV) {
    if (!initialized_ || chip_variant_ != BQ24780SConst::ChipVariant::BQ24800) {
        return false;
    }

    uint16_t reg_value = (voltage_mV / BQ24780SConst::Voltage::VSYS_MIN_STEP) & 0x3F;
    reg_value <<= 8;

    bool result = writeRegister(BQ24780SConst::Registers::VSYS_MIN, reg_value);
    if (result) {
        DBG.printf("BQ24800: VsysMin set to %u mV\n", voltage_mV);
    } else {
        DBG.println("BQ24800: Failed to set VsysMin");
    }
    return result;
}

bool BQ24780S::getVsysMin(uint16_t* voltage_mV) {
    if (!initialized_ || chip_variant_ != BQ24780SConst::ChipVariant::BQ24800 || voltage_mV == nullptr) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::VSYS_MIN, &reg_value)) {
        return false;
    }

    uint16_t voltage_bits = (reg_value >> 8) & 0x3F;
    *voltage_mV = voltage_bits * BQ24780SConst::Voltage::VSYS_MIN_STEP;
    return true;
}

uint16_t BQ24780S::calculateIadpCurrent(uint16_t voltage_mV) const {

    uint16_t gain = (current_iadp_gain_ == BQ24780SConst::IadpGain::Gain20x) ? 20 : 40;
    return (uint32_t)voltage_mV * 1000 / (gain * BQ24780SConst::Current::SENSE_RESISTOR);
}

uint16_t BQ24780S::calculateIdchgCurrent(uint16_t voltage_mV) const {

    uint16_t gain = (current_idchg_gain_ == BQ24780SConst::IdchgGain::Gain8x) ? 8 : 16;
    return (uint32_t)voltage_mV * 1000 / (gain * BQ24780SConst::Current::SENSE_RESISTOR);
}

uint32_t BQ24780S::calculatePmonPower(uint16_t voltage_mV) const {

    const uint32_t RSNS_RATIO = 1;

    return (uint32_t)voltage_mV * 1000 /
           (BQ24780SConst::Power::PMON_RESISTANCE *
            BQ24780SConst::Power::PMON_SCALE_FACTOR *
            RSNS_RATIO);
}

bool BQ24780S::setChargeCurrent(uint16_t current_mA) {
    if (!initialized_) {
        return false;
    }

    if (current_mA > BQ24780SConst::Current::CHARGE_CURRENT_MAX) {
        DBG.printf("BQ24780S: Charge current %u mA exceeds maximum, limiting to %u mA\n",
                       current_mA, BQ24780SConst::Current::CHARGE_CURRENT_MAX);
        current_mA = BQ24780SConst::Current::CHARGE_CURRENT_MAX;
    }

    uint16_t reg_value = (current_mA / static_cast<uint16_t>(BQ24780SConst::Current::CHARGE_CURRENT_STEP)) & 0x7F;
    reg_value <<= 6;

    uint16_t actual = 0;
    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_CURRENT, reg_value) &&
                  getChargeCurrent(&actual) && actual == reg_value;

    if (!result) {
        DBG.printf("BQ24780S: Failed to set charge current to %u mA\n", current_mA);
    }
    return result;
}

bool BQ24780S::getChargeCurrent(uint16_t* current_mA) {
    if (!initialized_ || current_mA == nullptr) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_CURRENT, &reg_value)) {
        return false;
    }

    uint16_t current_bits = (reg_value >> 6) & 0x7F;
    *current_mA = current_bits * static_cast<uint16_t>(BQ24780SConst::Current::CHARGE_CURRENT_STEP);

    return true;
}

bool BQ24780S::setChargeVoltage(uint16_t voltage_mV) {
    if (!initialized_) {
        return false;
    }

    if (voltage_mV > BQ24780SConst::Voltage::CHARGE_VOLTAGE_MAX) {
        DBG.printf("BQ24780S: Charge voltage %u mV exceeds maximum %u mV\n",
                       voltage_mV, BQ24780SConst::Voltage::CHARGE_VOLTAGE_MAX);
        return false;
    }

    uint16_t reg_value = (voltage_mV / static_cast<uint16_t>(BQ24780SConst::Voltage::CHARGE_VOLTAGE_STEP)) & 0x7FF;
    reg_value <<= 4;

    uint16_t actual = 0;
    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_VOLTAGE, reg_value) &&
                  getChargeVoltage(&actual) && actual == reg_value;

    if (!result) {
        DBG.printf("BQ24780S: Failed to set charge voltage to %u mV\n", voltage_mV);
    }
    return result;
}

bool BQ24780S::getChargeVoltage(uint16_t* voltage_mV) {
    if (!initialized_ || voltage_mV == nullptr) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_VOLTAGE, &reg_value)) {
        return false;
    }

    uint16_t voltage_bits = (reg_value >> 4) & 0x7FF;
    *voltage_mV = voltage_bits * static_cast<uint16_t>(BQ24780SConst::Voltage::CHARGE_VOLTAGE_STEP);

    return true;
}

bool BQ24780S::setCharging(bool enable) {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &reg_value)) {
        return false;
    }

    if (enable) {
        reg_value &= ~0x01;
    } else {
        reg_value |= 0x01;
    }

    uint16_t actual = 0;
    bool result = writeRegister(BQ24780SConst::Registers::CHARGE_OPTION0, reg_value) &&
                  readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &actual) &&
                  (actual & 1) == (reg_value & 1);

    if (result) {
        DBG.printf("BQ24780S: %s charging\n", enable ? "Enabled" : "Disabled");
    } else {
        DBG.printf("BQ24780S: Failed to %s charging\n", enable ? "enable" : "disable");
    }
    return result;
}

bool BQ24780S::isChargingEnabled() {
    if (!initialized_) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &reg_value)) {
        return false;
    }

    return (reg_value & 0x01) == 0;
}

bool BQ24780S::setInputCurrentLimit(uint16_t current_mA) {
    if (!initialized_) {
        return false;
    }

    if (current_mA > BQ24780SConst::Current::INPUT_CURRENT_MAX) {
        DBG.printf("BQ24780S: Input current limit %u mA exceeds maximum, limiting to %u mA\n",
                       current_mA, BQ24780SConst::Current::INPUT_CURRENT_MAX);
        current_mA = BQ24780SConst::Current::INPUT_CURRENT_MAX;
    }

    uint16_t reg_value = (current_mA / static_cast<uint16_t>(BQ24780SConst::Current::INPUT_CURRENT_STEP)) & 0x3F;
    reg_value <<= 7;

    bool result = writeRegister(BQ24780SConst::Registers::INPUT_CURRENT, reg_value);

    if (!result) {
        DBG.printf("BQ24780S: Failed to set input current limit to %u mA\n", current_mA);
    }
    return result;
}

bool BQ24780S::getInputCurrentLimit(uint16_t* current_mA) {
    if (!initialized_ || current_mA == nullptr) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::INPUT_CURRENT, &reg_value)) {
        return false;
    }

    uint16_t current_bits = (reg_value >> 7) & 0x3F;
    *current_mA = current_bits * static_cast<uint16_t>(BQ24780SConst::Current::INPUT_CURRENT_STEP);

    return true;
}

bool BQ24780S::setDischargeCurrentLimit(uint16_t current_mA) {
    if (!initialized_) {
        return false;
    }

    if (current_mA > BQ24780SConst::Current::DISCHARGE_CURRENT_MAX) {
        DBG.printf("BQ24780S: Discharge current limit %u mA exceeds maximum, limiting to %u mA\n",
                       current_mA, BQ24780SConst::Current::DISCHARGE_CURRENT_MAX);
        current_mA = BQ24780SConst::Current::DISCHARGE_CURRENT_MAX;
    }

    uint16_t reg_value = (current_mA / static_cast<uint16_t>(BQ24780SConst::Current::DISCHARGE_CURRENT_STEP)) & 0x3F;
    reg_value <<= 9;

    bool result = writeRegister(BQ24780SConst::Registers::DISCHARGE_CURRENT, reg_value);

    if (!result) {
        DBG.printf("BQ24780S: Failed to set discharge current limit to %u mA\n", current_mA);
    }
    return result;
}

bool BQ24780S::getDischargeCurrentLimit(uint16_t* current_mA) {
    if (!initialized_ || current_mA == nullptr) {
        return false;
    }

    uint16_t reg_value;
    if (!readRegister(BQ24780SConst::Registers::DISCHARGE_CURRENT, &reg_value)) {
        return false;
    }

    uint16_t current_bits = (reg_value >> 9) & 0x3F;
    *current_mA = current_bits * static_cast<uint16_t>(BQ24780SConst::Current::DISCHARGE_CURRENT_STEP);

    return true;
}

bool BQ24780S::readProchotStatus(uint16_t* status) {
    if (!initialized_ || status == nullptr) {
        return false;
    }

    uint16_t raw_status;
    bool result = readRegister(BQ24780SConst::Registers::PROCHOT_STATUS, &raw_status);

    if (result) {
        *status = raw_status & 0x007F;

        if (*status > 0) {
            DBG.print("BQ24780S: PROCHOT status = 0x");
            DBG.printf("%X", *status);
            DBG.print(" | ");

            if (*status & 0x01) DBG.print("ACOK ");
            if (*status & 0x02) DBG.print("BATPRES ");
            if (*status & 0x04) DBG.print("VSYS ");
            if (*status & 0x08) DBG.print("IDCHG ");
            if (*status & 0x10) DBG.print("INOM ");
            if (*status & 0x20) DBG.print("ICRIT ");
            if (*status & 0x40) DBG.print("CMP ");

            DBG.println("");
        }
    } else {
        DBG.println("BQ24780S: Failed to read PROCHOT status");
    }

    return result;
}

bool BQ24780S::debugReadChargeRegisters() {
    if (!initialized_) {
        DBG.println("BQ24780S: Not initialized, cannot read registers");
        return false;
    }

    DBG.println("\n========== BQ24780S Charge Registers Debug ==========");

    bool success = true;
    uint16_t reg_value;

    DBG.print("Reading CHARGE_VOLTAGE (0x15): ");
    if (readRegister(BQ24780SConst::Registers::CHARGE_VOLTAGE, &reg_value)) {
        DBG.printf("0x%04X", reg_value);
        uint16_t voltage_bits = (reg_value >> 4) & 0x7FF;
        uint16_t voltage_mV = voltage_bits * static_cast<uint16_t>(BQ24780SConst::Voltage::CHARGE_VOLTAGE_STEP);
        DBG.printf("  -> Voltage: %u mV (%.3f V)\n", voltage_mV, voltage_mV / 1000.0f);
    } else {
        DBG.println("FAILED");
        success = false;
    }

    DBG.print("Reading CHARGE_CURRENT (0x14): ");
    if (readRegister(BQ24780SConst::Registers::CHARGE_CURRENT, &reg_value)) {
        DBG.printf("0x%04X", reg_value);
        uint16_t current_bits = (reg_value >> 6) & 0x7F;
        uint16_t current_mA = current_bits * static_cast<uint16_t>(BQ24780SConst::Current::CHARGE_CURRENT_STEP);
        DBG.printf("  -> Current: %u mA (%.2f A)\n", current_mA, current_mA / 1000.0f);
    } else {
        DBG.println("FAILED");
        success = false;
    }

    DBG.print("Reading CHARGE_OPTION0 (0x12): ");
    if (readRegister(BQ24780SConst::Registers::CHARGE_OPTION0, &reg_value)) {
        DBG.printf("0x%04X", reg_value);
        DBG.print("  -> ");
        DBG.print("CHRG_INHIBIT (Bit0): ");
        DBG.print((reg_value & 0x01) ? "1 (Charging DISABLED)\n" : "0 (Charging ENABLED)\n");

        DBG.print("    IDCHG Gain (Bit3): ");
        DBG.println((reg_value & 0x08) ? "16x" : "8x");

        DBG.print("    IADP Gain (Bit4): ");
        DBG.println((reg_value & 0x10) ? "40x" : "20x");
    } else {
        DBG.println("FAILED");
        success = false;
    }

    if (chip_variant_ == BQ24780SConst::ChipVariant::BQ24800) {
        DBG.print("Reading CHARGE_OPTION2 (0x38): ");
        if (readRegister(BQ24780SConst::Registers::CHARGE_OPTION2, &reg_value)) {
            DBG.printf("0x%04X", reg_value);
            DBG.print("  -> EN_BATT_BOOST (Bit6): ");
            DBG.println((reg_value & (1 << BQ24780SConst::Registers::CHARGE_OPTION2_EN_BATT_BOOST_BIT)) ? "1 (Enabled)" : "0 (Disabled)");
            DBG.print("    VBOOST (Bit5): ");
            DBG.println((reg_value & (1 << BQ24780SConst::Registers::CHARGE_OPTION2_VBOOST_BIT)) ? "1 (VSYSMIN+2.3V)" : "0 (VSYSMIN+1.5V)");
        } else {
            DBG.println("FAILED");
            success = false;
        }

        DBG.print("Reading VSYS_MIN (0x3E): ");
        if (readRegister(BQ24780SConst::Registers::VSYS_MIN, &reg_value)) {
            DBG.printf("0x%04X", reg_value);
            uint16_t vsys_min_bits = (reg_value >> 8) & 0x3F;
            uint16_t vsys_min_mV = vsys_min_bits * BQ24780SConst::Voltage::VSYS_MIN_STEP;
            DBG.printf("  -> VsysMin: %u mV (%.3f V)\n", vsys_min_mV, vsys_min_mV / 1000.0f);
        } else {
            DBG.println("FAILED");
            success = false;
        }
    }

    if (success) {
        DBG.println("=====================================================\n");
    } else {
        DBG.println("===== Some registers failed to read =====\n");
    }

    return success;
}

bool BQ24780S::readAllRegisters(uint16_t* values) {
    if (!initialized_ || values == nullptr) {
        return false;
    }

    const uint8_t registers[] = {
        BQ24780SConst::Registers::CHARGE_OPTION0,
        BQ24780SConst::Registers::CHARGE_OPTION1,
        BQ24780SConst::Registers::CHARGE_OPTION2,
        BQ24780SConst::Registers::CHARGE_OPTION3,
        BQ24780SConst::Registers::PROCHOT_OPTION0,
        BQ24780SConst::Registers::PROCHOT_OPTION1,
        BQ24780SConst::Registers::PROCHOT_STATUS,
        BQ24780SConst::Registers::CHARGE_CURRENT,
        BQ24780SConst::Registers::CHARGE_VOLTAGE,
        BQ24780SConst::Registers::DISCHARGE_CURRENT,
        BQ24780SConst::Registers::INPUT_CURRENT
    };

    const int num_registers = sizeof(registers) / sizeof(registers[0]);

    for (int i = 0; i < num_registers; i++) {
        if (!readRegister(registers[i], &values[i])) {
            DBG.printf("BQ24780S: Failed to read register 0x%02X\n", registers[i]);
            return false;
        }
    }

    if (chip_variant_ == BQ24780SConst::ChipVariant::BQ24800) {
        if (!readRegister(BQ24780SConst::Registers::VSYS_MIN, &values[11])) {
            values[11] = 0;
        }
    }

    return true;
}
