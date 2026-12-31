#include "bq76920.h"
#include "trip.h"
#include "i2c_interface.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>
#include "debug.h"

BQ76920::BQ76920()
    : i2c(nullptr)
    , bq_gain(DEFAULT_GAIN_MV_PER_LSB)
    , bq_offset(DEFAULT_OFFSET_MV)
    , current_zero_drift(CURRENT_ZERO_DRIFT)
    , actual_cell_count(0) {
}

BQ76920::BQ76920(I2CInterface& i2c_interface)
    : i2c(&i2c_interface)
    , bq_gain(DEFAULT_GAIN_MV_PER_LSB)
    , bq_offset(DEFAULT_OFFSET_MV)
    , current_zero_drift(CURRENT_ZERO_DRIFT)
    , actual_cell_count(0) {
}

bool BQ76920::begin() {

    if (i2c == nullptr) {
        DBG.println("BQ76920: I2C interface not available");
        return false;
    }

    if (!isConnected()) {
        DBG.println("BQ76920: Device not connected");
        return false;
    }

    setMOS(0,0);
    delay(INIT_DELAY_MS);
    DBG.println("BQ76920: Initialized successfully");
    return true;
}

bool BQ76920::initializeChip(const BQ76920_InitConfig &config) {
    if (config.cell_count < 3 || config.cell_count > 5) {
        DBG.println("BQ76920: Invalid cell count, must be 3-5");
        return false;
    }

    actual_cell_count = config.cell_count;

    if (!writeRegister(CC_CFG_REG_ADDR, 0x19)) {
        DBG.println("BQ76920: Failed to write CC_CFG register");
        return false;
    }
    delay(INIT_DELAY_MS);

    if (!writeRegister(CELL_BALANCE_REG_ADDR, 0x00)) {
        DBG.println("BQ76920: Failed to disable cell balancing");
        return false;
    }
    delay(INIT_DELAY_MS);

    uint8_t sys_ctrl1;
    if (!readRegister(SYS_CTRL1_REG_ADDR, &sys_ctrl1)) {
        DBG.println("BQ76920: Failed to read SYS_CTRL1 register");
        return false;
    }

    sys_ctrl1 |= (ADC_ENABLE_BIT | TEMP_SELECT_BIT);
    if (!writeRegister(SYS_CTRL1_REG_ADDR, sys_ctrl1)) {
        DBG.println("BQ76920: Failed to enable ADC and temperature sensing");
        return false;
    }

    DBG.println("BQ76920: Reading calibration parameters...");
    uint8_t retry = INIT_RETRY_COUNT;
    bool calibration_success = false;

    while(retry--) {
        if (readADCParams()) {
            calibration_success = true;
            break;
        }
        delay(CALIBRATION_RETRY_DELAY_MS);
    }

    if (!calibration_success) return false;

    bq_gain = bq_gain * GAIN_ADJUSTMENT_FACTOR;

    uint8_t ovReg, uvReg;
    if (!power_logic::trip(config.cell_ov_threshold,bq_gain,bq_offset,true,ovReg) ||
        !power_logic::trip(config.cell_uv_threshold,bq_gain,bq_offset,false,uvReg)) return false;
    if (!writeRegister(OV_TRIP_REG_ADDR, ovReg)) {
        DBG.println("BQ76920: Failed to configure over-voltage threshold");
        return false;
    }
    if (!writeRegister(UV_TRIP_REG_ADDR, uvReg)) {
        DBG.println("BQ76920: Failed to configure under-voltage threshold");
        return false;
    }

    uint8_t protect3 = ((config.uv_delay & 0x03) << 6) | ((config.ov_delay & 0x03) << 4);
    if (!writeRegister(PROTECT3_REG_ADDR, protect3)) {
        DBG.println("BQ76920: Failed to configure voltage protection delay");
        return false;
    }

    if (!setOCDSCDProtection(config.max_discharge_current * RSENSE_VALUE, config.ocd_delay,
                             config.short_circuit_threshold * RSENSE_VALUE, config.scd_delay)) {
        DBG.println("BQ76920: Failed to configure over-current and short circuit protection");
        return false;
    }

    DBG.printf("BQ76920: Initialization complete. Cells: %d, Gain: %.4f mV/LSB, Offset: %d mV\n",
    actual_cell_count, bq_gain, bq_offset);

    if (config.coulomb_counter_enabled) {
        uint8_t sys_ctrl2;
        if (!readRegister(SYS_CTRL2_REG_ADDR, &sys_ctrl2)) {
            DBG.println("BQ76920: Failed to read SYS_CTRL2 register");
            return false;
        }

        sys_ctrl2 |= CC_ENABLE_BIT;
        if (!writeRegister(SYS_CTRL2_REG_ADDR, sys_ctrl2)) {
            DBG.println("BQ76920: Failed to enable coulomb counter");
            return false;
        }

        DBG.println("BQ76920: Waiting for ADC stabilization...");
        delay(ADC_STABILIZE_DELAY_MS);
        DBG.println("BMS: Calibrating current zero drift...");
        calibrateCurrentZero();
    }

    DBG.println("BQ76920: Chip initialized successfully");
    return true;
}

bool BQ76920::updateConfiguration(const BQ76920_InitConfig &config) {

    if (config.cell_count < 3 || config.cell_count > 5) {
        DBG.println("BQ76920: Invalid cell count in update, must be 3-5");
        return false;
    }

    bool success = true;

    uint8_t ovReg, uvReg;
    if (actual_cell_count != config.cell_count ||
        !power_logic::trip(config.cell_ov_threshold,bq_gain,bq_offset,true,ovReg) ||
        !power_logic::trip(config.cell_uv_threshold,bq_gain,bq_offset,false,uvReg)) return false;

    if (!writeRegister(OV_TRIP_REG_ADDR, ovReg)) {
        DBG.println("BQ76920: Failed to update over-voltage threshold");
        success = false;
    }

    if (!writeRegister(UV_TRIP_REG_ADDR, uvReg)) {
        DBG.println("BQ76920: Failed to update under-voltage threshold");
        success = false;
    }

    uint8_t protect3 = ((config.uv_delay & 0x03) << 6) | ((config.ov_delay & 0x03) << 4);
    if (!writeRegister(PROTECT3_REG_ADDR, protect3)) {
        DBG.println("BQ76920: Failed to update voltage protection delay");
        success = false;
    }

    if (!setOCDSCDProtection(config.max_discharge_current * RSENSE_VALUE, config.ocd_delay,
                             config.short_circuit_threshold * RSENSE_VALUE, config.scd_delay)) {
        DBG.println("BQ76920: Failed to update over-current and short circuit protection");
        success = false;
    }

    if (success) {
        DBG.printf("BQ76920: Configuration updated. Cells: %d, OV: %dmV, UV: %dmV, Max Current: %dmA\n",
            config.cell_count, config.cell_ov_threshold, config.cell_uv_threshold, config.max_discharge_current);
    }

    return success;
}

bool BQ76920::isConnected() {
    if (i2c == nullptr) {
        return false;
    }

    unsigned long current_time = millis();
    unsigned long ttl = last_connection_status_ ? 5000UL : 1000UL;
    if (current_time - last_connection_check_time_ < ttl) {

        return last_connection_status_;
    }

    last_connection_status_ = i2c->isDeviceConnected(BQ76920_ADDRESS);
    last_connection_check_time_ = current_time;

    return last_connection_status_;
}

bool BQ76920::readRegister(uint8_t reg, uint8_t *value) {
    if (i2c == nullptr) {
        return false;
    }

    bool result = i2c->readRegisterByteCRC(BQ76920_ADDRESS, reg, value);

    if (result) {
        last_connection_status_ = true;
        last_connection_check_time_ = millis();
    }

    return result;
}
bool BQ76920::readRegisterWord(uint8_t reg, uint16_t *value) {
    if (i2c == nullptr) {
        return false;
    }

    bool result = i2c->readRegisterWordCRC(BQ76920_ADDRESS, reg, value);

    if (result) {
        last_connection_status_ = true;
        last_connection_check_time_ = millis();
    }

    return result;
}

bool BQ76920::writeRegister(uint8_t reg, uint8_t value) {
    if (i2c == nullptr) {
        return false;
    }

    bool result = i2c->writeRegisterByteCRC(BQ76920_ADDRESS, reg, value);

    if (result) {
        last_connection_status_ = true;
        last_connection_check_time_ = millis();
    }

    return result;
}

bool BQ76920::readADCParams() {
    uint8_t gain_reg1, gain_reg2, offset_reg;

    const bool gain_success = readRegister(GAIN_REG1_ADDR, &gain_reg1) &&
                             readRegister(GAIN_REG2_ADDR, &gain_reg2);

    if (gain_success && readRegister(OFFSET_REG_ADDR, &offset_reg)) {
        const uint16_t gain_uV = BASE_GAIN_UV +
                                (((uint16_t)(gain_reg1 & GAIN_MASK1) << GAIN_SHIFT1) +
                                 ((uint16_t)(gain_reg2 & GAIN_MASK2) >> GAIN_SHIFT2));
        const auto offset = static_cast<int8_t>(offset_reg);
        const float gain = gain_uV / UV_TO_MV_FACTOR;
        if (offset < CALIBRATION_OFFSET_MIN || offset > CALIBRATION_OFFSET_MAX ||
            gain < CALIBRATION_GAIN_MIN || gain > CALIBRATION_GAIN_MAX) return false;
        bq_offset = offset;
        bq_gain = gain;
        return true;
    }
    return false;
}

uint16_t BQ76920::getCellVoltage_mV(uint8_t cell_idx) {

    if (cell_idx >= actual_cell_count) {
        return 0;
    }

    uint8_t hw_channel;
    if (cell_idx < (actual_cell_count - 1)) {
        hw_channel = cell_idx;
    } else {
        hw_channel = 4;
    }

    const uint8_t base_addr = VOLTAGE_BASE_ADDR + (hw_channel * VOLTAGE_REG_STEP);

    uint16_t adc_raw_word = 0;
    if (!readRegisterWord(base_addr, &adc_raw_word)) {

        return 0;
    }

    const uint16_t adc_raw = adc_raw_word & 0x3FFF;

    const float mv = adc_raw * bq_gain + bq_offset;
    return mv > 0 ? static_cast<uint16_t>(mv) : 0;
}

bool BQ76920::getCellVoltages_mV(uint16_t* voltages, uint8_t count) {
    if (count > actual_cell_count || voltages == nullptr || i2c == nullptr) return false;

    uint16_t raw_regs[5];
    if (!i2c->readRegistersWordCRC(BQ76920_ADDRESS, VOLTAGE_BASE_ADDR, raw_regs, 5)) {

        bool any_failed = false;
        for (uint8_t i = 0; i < count; i++) {
            uint16_t v = getCellVoltage_mV(i);
            if (v == 0) any_failed = true;
            voltages[i] = v;
        }
        return !any_failed;
    }

    for (uint8_t i = 0; i < count; i++) {
        uint8_t hw_channel;
        if (i < (actual_cell_count - 1)) {
            hw_channel = i;
        } else {
            hw_channel = 4;
        }
        uint16_t adc_raw = raw_regs[hw_channel] & 0x3FFF;
        const float mv = adc_raw * bq_gain + bq_offset;
        voltages[i] = mv > 0 ? static_cast<uint16_t>(mv) : 0;
    }
    return true;
}

uint8_t BQ76920::getBalanceMaskForCell(uint8_t cell_idx) {
    if (cell_idx >= actual_cell_count) {
        return 0;
    }

    if (cell_idx < (actual_cell_count - 1)) {
        return (1 << cell_idx);
    } else {
        return (1 << 4);
    }
}

void BQ76920::setMOS(uint8_t chg, uint8_t dsg) {
    trySetMOS(chg, dsg);
}

bool BQ76920::trySetMOS(uint8_t chg, uint8_t dsg) {

    uint8_t control_reg;
    if (!readRegister(SYS_CTRL2_REG_ADDR, &control_reg)) {
        return false;
    }

    if (chg) {
        control_reg |= CHARGE_ENABLE_BIT;
    } else {
        control_reg &= ~CHARGE_ENABLE_BIT;
    }

    if (dsg) {
        control_reg |= DISCHARGE_ENABLE_BIT;
    } else {
        control_reg &= ~DISCHARGE_ENABLE_BIT;
    }

    bool actualCharge, actualDischarge;
    return writeRegister(SYS_CTRL2_REG_ADDR, control_reg) && getMOS(actualCharge, actualDischarge) &&
           actualCharge == bool(chg) && actualDischarge == bool(dsg);
}

bool BQ76920::getMOS(bool& isCHG, bool& isDSG) {
    uint8_t control_reg = 0;

    if (!readRegister(SYS_CTRL2_REG_ADDR, &control_reg)) {
        return false;
    }

    isCHG = (control_reg & CHARGE_ENABLE_BIT) != 0;

    isDSG = (control_reg & DISCHARGE_ENABLE_BIT) != 0;

    return true;
}

void BQ76920::setCurrentZeroDrift(int16_t drift) {
    current_zero_drift = drift;
}

void BQ76920::calibrateCurrentZero() {
    uint16_t raw_word = 0;

    if (readRegisterWord(CURRENT_REG_HIGH, &raw_word)) {

        const auto offset = static_cast<int16_t>(raw_word);
        if (offset < -3 || offset > 3) return;
        current_zero_drift = offset;
        DBG.printf("BQ76920: Current zero drift calibrated to %d\n", current_zero_drift);
    }
}
int16_t BQ76920::getCurrent_mA() {
    uint16_t raw_word = 0;

    if (!readRegisterWord(CURRENT_REG_HIGH, &raw_word)) {
        return -32768;
    }

    int16_t cc_raw = (int16_t)raw_word;

    int32_t corrected_raw = int32_t(cc_raw) - current_zero_drift;

    float current_ma = (float)corrected_raw * CURRENT_SCALE_FACTOR;

    if (current_ma > 32767.0f) return 32767;
    if (current_ma < -32767.0f) return -32767;

    return (int16_t)current_ma;
}

float BQ76920::getTempCelsius() {
    uint16_t adc_raw_word = 0;

    if (!readRegisterWord(TEMP_REG_HIGH, &adc_raw_word)) {
        return INVALID_TEMPERATURE;
    }

    uint16_t adc_value = adc_raw_word & 0x3FFF;

    if (TEMP_TABLE_SIZE < 2) {
        return INVALID_TEMPERATURE;
    }

    if (adc_value == 0x3FFF || adc_value == 0x0000) {
        return INVALID_TEMPERATURE;
    }

    if (adc_value >= TEMP_LOOKUP_TABLE[0]) {
        return (float)TEMP_TABLE_START;
    }

    if (adc_value <= TEMP_LOOKUP_TABLE[TEMP_TABLE_SIZE - 1]) {
        return (float)TEMP_TABLE_END;
    }

    int left = 0;
    int right = (int)TEMP_TABLE_SIZE - 1;
    int mid;

    while (left < right - 1) {
        mid = left + (right - left) / 2;

        if (TEMP_LOOKUP_TABLE[mid] == adc_value) {

            return (float)(TEMP_TABLE_START + mid);
        } else if (TEMP_LOOKUP_TABLE[mid] > adc_value) {

            left = mid;
        } else {

            right = mid;
        }
    }

    uint16_t adc_high = TEMP_LOOKUP_TABLE[left];
    uint16_t adc_low  = TEMP_LOOKUP_TABLE[right];

    float adc_range = (float)(adc_high - adc_low);

    if (adc_range == 0.0f) {
        return (float)(TEMP_TABLE_START + left);
    }

    float ratio = (float)(adc_high - adc_value) / adc_range;

    return (float)TEMP_TABLE_START + (float)left + ratio;
}

uint8_t BQ76920::findClosestOCDThreshold(float target_mV, bool &rsnsBit) {
    float bestErr = 1000.0;
    uint8_t bestIdx = 0;
    rsnsBit = true;

   for (int i = 0; i <= 0xF; i++) {
        float err = std::abs(BQ76920_OCD_THRESH_HIGH[i] - target_mV);
        if (err < bestErr) {
            bestErr = err;
            bestIdx = i;
        }
    }

    float highRangeErr = bestErr;
    uint8_t highRangeIdx = bestIdx;

    if (target_mV < 17.0) {
        rsnsBit = false;
        bestErr = 1000.0;
        bestIdx = 0;
        for (int i = 0; i <= 0xF; i++) {
            float err = std::abs(BQ76920_OCD_THRESH_LOW[i] - target_mV);
            if (err < bestErr) {
                bestErr = err;
                bestIdx = i;
            }
        }
    }

    if (bestErr < highRangeErr) {
        rsnsBit = false;
        return bestIdx;
    } else {
        rsnsBit = true;
        return highRangeIdx;
    }
}

uint8_t BQ76920::findClosestSCDThreshold(float target_mV, bool &rsnsBit) {
    float bestErr = 1000.0;
    uint8_t bestIdx = 0;
    bool bestRsns = true;

    for (int i = 0; i < 8; i++) {
        float err = std::abs(BQ76920_SCD_THRESH_HIGH[i] - target_mV);
        if (err < bestErr) {
            bestErr = err;
            bestIdx = i;
            bestRsns = true;
        }
    }

    for (int i = 0; i < 8; i++) {
        float err = std::abs(BQ76920_SCD_THRESH_LOW[i] - target_mV);
        if (err < bestErr) {
            bestErr = err;
            bestIdx = i;
            bestRsns = false;
        }
    }

    rsnsBit = bestRsns;
    return bestIdx;
}

bool BQ76920::setOVThreshold(uint16_t voltage_mV) {
    uint8_t regVal;
    if (!power_logic::trip(voltage_mV,bq_gain,bq_offset,true,regVal)) return false;
    return writeRegister(OV_TRIP_REG_ADDR, regVal);
}

bool BQ76920::setUVThreshold(uint16_t voltage_mV) {
    uint8_t regVal;
    if (!power_logic::trip(voltage_mV,bq_gain,bq_offset,false,regVal)) return false;
    return writeRegister(UV_TRIP_REG_ADDR, regVal);
}

float BQ76920::getOVThreshold() {
    uint8_t regVal = 0;
    if (!readRegister(OV_TRIP_REG_ADDR, &regVal)) return 0.0f;
    uint16_t fullAdc = ((uint16_t)regVal << 4) | 0x08;
    fullAdc |= 0x2000;
    float voltage_mV = (fullAdc * bq_gain) + bq_offset;
    return voltage_mV / 1000.0;
}

float BQ76920::getUVThreshold() {
    uint8_t regVal = 0;
    if (!readRegister(UV_TRIP_REG_ADDR, &regVal)) return 0.0f;
    uint16_t fullAdc = ((uint16_t)regVal << 4);
    fullAdc |= 0x1000;
    float voltage_mV = (fullAdc * bq_gain) + bq_offset;
    return voltage_mV / 1000.0;
}

bool BQ76920::setOVUVDelay(BMS_OVDelay_t ovDelay, BMS_UVDelay_t uvDelay) {
    uint8_t protect3 = ((uvDelay & 0x03) << 6) | ((ovDelay & 0x03) << 4);
    return writeRegister(PROTECT3_REG_ADDR, protect3);
}

bool BQ76920::setOCDSCDProtection(float ocd_threshold_mV, BMS_OCDDelay_t ocd_delay,
                                   float scd_threshold_mV, BMS_SCDDelay_t scd_delay) {
    bool ocd_rsns = false, scd_rsns = false;
    uint8_t ocd_thresh_idx = findClosestOCDThreshold(ocd_threshold_mV, ocd_rsns);
    uint8_t scd_thresh_idx = findClosestSCDThreshold(scd_threshold_mV, scd_rsns);

    bool rsns = ocd_rsns || scd_rsns;

    if (rsns && !ocd_rsns) {
        float bestErr = 1000.0f;
        uint8_t bestIdx = 0;
        for (int i = 0; i <= 0xF; i++) {
            float err = fabsf(BQ76920_OCD_THRESH_HIGH[i] - ocd_threshold_mV);
            if (err < bestErr) {
                bestErr = err;
                bestIdx = i;
            }
        }
        ocd_thresh_idx = bestIdx;
    }

    if (rsns && !scd_rsns) {
        float bestErr = 1000.0f;
        uint8_t bestIdx = 0;
        for (int i = 0; i < 8; i++) {
            float err = fabsf(BQ76920_SCD_THRESH_HIGH[i] - scd_threshold_mV);
            if (err < bestErr) {
                bestErr = err;
                bestIdx = i;
            }
        }
        scd_thresh_idx = bestIdx;
    }

    uint8_t p1 = 0;
    if (rsns) p1 |= 0x80;
    p1 |= ((scd_delay & 0x03) << 3);
    p1 |= (scd_thresh_idx & 0x07);

    uint8_t p2 = ((ocd_delay & 0x07) << 4) | (ocd_thresh_idx & 0x0F);

    if (!writeRegister(PROTECT1_REG_ADDR, p1)) {
        return false;
    }
    return writeRegister(PROTECT2_REG_ADDR, p2);
}

static float getOCDThresholdFromIndex(uint8_t index, bool rsnsHigh) {
    if (index > 0xF) return 0.0f;

     return rsnsHigh ? BQ76920_OCD_THRESH_HIGH[index] : BQ76920_OCD_THRESH_LOW[index];
}

static float getSCDThresholdFromIndex(uint8_t index, bool rsnsHigh) {
    if (index > 0x7) return 0.0f;

     return rsnsHigh ? BQ76920_SCD_THRESH_HIGH[index] : BQ76920_SCD_THRESH_LOW[index];
}

static uint16_t getOCDDelayMs(uint8_t regVal) {
    if (regVal > 7) return 0;
    return BQ76920_OCD_DELAY_MS[regVal];
}

static uint16_t getSCDDelayUs(uint8_t regVal) {
    if (regVal > 3) return 0;
    return BQ76920_SCD_DELAY_US[regVal];
}

bool BQ76920::getOCDProtection(float* threshold_mV, uint16_t* delay_ms) {
    if (!threshold_mV || !delay_ms) return false;

    uint8_t protect1 = 0;
    uint8_t protect2 = 0;

    if (!readRegister(PROTECT1_REG_ADDR, &protect1)) return false;
    if (!readRegister(PROTECT2_REG_ADDR, &protect2)) return false;

    bool rsnsHigh = (protect1 & 0x80) != 0;

    uint8_t threshIdx = protect2 & 0x0F;

    uint8_t delayIdx = (protect2 >> 4) & 0x07;

    *threshold_mV = getOCDThresholdFromIndex(threshIdx, rsnsHigh);
    *delay_ms = getOCDDelayMs(delayIdx);

    return true;
}

bool BQ76920::getSCDProtection(float* threshold_mV, uint16_t* delay_us) {
    if (!threshold_mV || !delay_us) return false;

    uint8_t protect1 = 0;

    if (!readRegister(PROTECT1_REG_ADDR, &protect1)) return false;

    bool rsnsHigh = (protect1 & 0x80) != 0;

    uint8_t threshIdx = protect1 & 0x07;

    uint8_t delayIdx = (protect1 >> 3) & 0x03;

    *threshold_mV = getSCDThresholdFromIndex(threshIdx, rsnsHigh);
    *delay_us = getSCDDelayUs(delayIdx);

    return true;
}

uint8_t BQ76920::getFaultStatus() {
    uint8_t status = 0;
    readRegister(STATUS_REG_ADDR, &status);
    return status;
}

bool BQ76920::clearFaults(uint8_t mask) {

    return writeRegister(STATUS_REG_ADDR, mask);
}

bool BQ76920::setCellBalance(uint8_t cellMask) {

    uint8_t hwBalanceMask = 0;
    for (uint8_t i = 0; i < actual_cell_count; i++) {
        if (cellMask & (1 << i)) {
            hwBalanceMask |= getBalanceMaskForCell(i);
        }
    }

    if (hwBalanceMask & (hwBalanceMask << 1)) {
        DBG.println("Warning: Adjacent cells balanced simultaneously!");
    }

    return writeRegister(CELL_BALANCE_REG_ADDR, hwBalanceMask);
}

bool BQ76920::isLoadPresent() {
    uint8_t sys_ctrl1 = 0;
    if (readRegister(SYS_CTRL1_REG_ADDR, &sys_ctrl1)) {
        return (sys_ctrl1 & LOAD_PRESENT_BIT) != 0;
    }
    return false;
}

bool BQ76920::enterShipMode() {

    if (!writeRegister(SYS_CTRL1_REG_ADDR, 0x01)) return false;
    delay(1);

    if (!writeRegister(SYS_CTRL1_REG_ADDR, 0x02)) return false;

    return true;
}

bool BQ76920::isCoulombCounterReady() {
    uint8_t status = 0;
    if (readRegister(STATUS_REG_ADDR, &status)) {
        return (status & STAT_CC_READY) != 0;
    }
    return false;
}

bool BQ76920::clearCoulombCounterFlag() {
    return writeRegister(STATUS_REG_ADDR, STAT_CC_READY);
}

bool BQ76920::readCoulombCounterRaw(int16_t &rawValue) {
    uint16_t wordValue;

    if (readRegisterWord(CURRENT_REG_HIGH, &wordValue)) {

        rawValue = static_cast<int16_t>(wordValue);
        return true;
    }
    return false;
}

void BQ76920::printRegisters() {
    const uint8_t registers[] = {
        0x01,
        0x04,
        0x05,
        0x06,
        0x07,
        0x08,
        0x09,
        0x0A,
        0x0B
    };

    const char* regNames[] = {
        "CELL_BALANCE (0x01)",
        "SYS_CTRL1    (0x04)",
        "SYS_CTRL2    (0x05)",
        "PROTECT1     (0x06)",
        "PROTECT2     (0x07)",
        "PROTECT3     (0x08)",
        "OV_TRIP      (0x09)",
        "UV_TRIP      (0x0A)",
        "CC_CFG       (0x0B)"
    };

    DBG.println("=== BQ76920 Register Dump ===");

    for (int i = 0; i < 9; i++) {
        uint8_t value = 0;
        if (readRegister(registers[i], &value)) {
            DBG.printf("%s: 0x%02X (%03d)\r\n", regNames[i], value, value);
        } else {
            DBG.printf("%s: READ FAILED\r\n", regNames[i]);
        }
    }

    DBG.println("===============================");
}

uint16_t BQ76920::getTotalVoltage_mV() {
    uint16_t adc_raw_word = 0;

    if (!readRegisterWord(VOLTAGE_ALL_ADDR, &adc_raw_word)) {

        return 0;
    }

    const uint16_t adc_raw = adc_raw_word & 0xFFFF;

    const uint16_t voltage_mv = static_cast<uint16_t>((static_cast<uint32_t>(adc_raw) * 1532UL) / 1000UL);

    return voltage_mv;
}

bool BQ76920::readAllRegisters(uint8_t* values) {
    if (i2c == nullptr || values == nullptr) {
        return false;
    }

    const uint8_t registers[] = {
        STATUS_REG_ADDR,
        CELL_BALANCE_REG_ADDR,
        SYS_CTRL1_REG_ADDR,
        SYS_CTRL2_REG_ADDR,
        PROTECT1_REG_ADDR,
        PROTECT2_REG_ADDR,
        PROTECT3_REG_ADDR,
        OV_TRIP_REG_ADDR,
        UV_TRIP_REG_ADDR,
        CC_CFG_REG_ADDR
    };

    const int num_registers = sizeof(registers) / sizeof(registers[0]);

    for (int i = 0; i < num_registers; i++) {
        if (!readRegister(registers[i], &values[i])) {
            DBG.printf("BQ76920: Failed to read register 0x%02X\n", registers[i]);
            return false;
        }
    }

    values[num_registers] = static_cast<uint8_t>(bq_gain * 1000.0f - 365.0f);
    values[num_registers + 1] = static_cast<uint8_t>(bq_offset);

    return true;
}
