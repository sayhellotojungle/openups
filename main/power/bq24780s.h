#ifndef BQ24780S_H
#define BQ24780S_H

#include <stdint.h>
#include <limits.h>
#include "i2c_interface.h"

class HardwareInterface;

namespace BQ24780SConst {

   constexpr uint8_t ADDRESS = 0x09;

    enum class ChipVariant : uint8_t {
        BQ24780S = 0,
        BQ24800 = 1
    };

    namespace Current {
       constexpr uint16_t SENSE_RESISTOR = 10;

       constexpr float CHARGE_CURRENT_STEP = 64.0f;
       constexpr float INPUT_CURRENT_STEP = 128.0f;
       constexpr float DISCHARGE_CURRENT_STEP = 512.0f;
       constexpr uint16_t CHARGE_CURRENT_MAX = 8128;
       constexpr uint16_t INPUT_CURRENT_MAX = 8064;
       constexpr uint16_t DISCHARGE_CURRENT_MAX = 20000;
    }

    enum class IadpGain : uint8_t {
        Gain20x = 0,
        Gain40x = 1
    };

    enum class IdchgGain : uint8_t {
        Gain8x = 0,
        Gain16x = 1
    };

    namespace Voltage {
       constexpr float CHARGE_VOLTAGE_STEP = 16.0f;
       constexpr uint16_t CHARGE_VOLTAGE_MAX = 18250;
       constexpr uint16_t VSYS_MIN_STEP = 256;
    }

    namespace Power {
       constexpr uint32_t PMON_RESISTANCE = 14300;
       constexpr uint32_t PMON_SCALE_FACTOR = 1;
    }

    namespace Registers {

       constexpr uint8_t CHARGE_OPTION0 = 0x12;

       constexpr uint8_t CHARGE_OPTION1 = 0x3B;

       constexpr uint8_t CHARGE_OPTION2 = 0x38;
       constexpr uint8_t CHARGE_OPTION3 = 0x37;

       constexpr uint8_t PROCHOT_OPTION0 = 0x3C;
       constexpr uint8_t PROCHOT_OPTION1 = 0x3D;
       constexpr uint8_t PROCHOT_STATUS = 0x3A;

       constexpr uint8_t CHARGE_CURRENT = 0x14;
       constexpr uint8_t CHARGE_VOLTAGE = 0x15;
       constexpr uint8_t DISCHARGE_CURRENT = 0x39;
       constexpr uint8_t INPUT_CURRENT = 0x3F;

       constexpr uint8_t VSYS_MIN = 0x3E;

       constexpr uint8_t CHARGE_OPTION2_EN_BATT_BOOST_BIT = 6;
       constexpr uint8_t CHARGE_OPTION2_VBOOST_BIT = 5;
    }
}

struct BQ24780SRegisters {

    uint16_t charge_option0 = 0;
    uint16_t charge_option1 = 0;
    uint16_t charge_option2 = 0;
    uint16_t charge_option3 = 0;
    uint16_t prochot_option0 = 0;
    uint16_t prochot_option1 = 0;
    uint16_t prochot_status = 0;

    uint16_t charge_current = 0;
    uint16_t charge_voltage = 0;
    uint16_t discharge_current = 0;
    uint16_t input_current = 0;

    unsigned long last_update = 0;
};

struct BQ24780SData {

    BQ24780SRegisters registers;

};

class BQ24780S {
public:

    BQ24780S(I2CInterface* i2c);

    bool begin();

    struct HardwareConfig {
        BQ24780SConst::IadpGain iadp_gain = BQ24780SConst::IadpGain::Gain20x;
        BQ24780SConst::IdchgGain idchg_gain = BQ24780SConst::IdchgGain::Gain16x;
        bool enable_idchg_monitor = true;
        bool enable_pmon_monitor = true;
        bool enable_discharge_regulation = true;
        bool enable_hybrid_boost = true;

        uint16_t input_current_limit = 20000;
        uint16_t discharge_current_max = 15000;
    };

    bool applyHardwareConfig(const HardwareConfig& config);

    bool readRegister(uint8_t reg, uint16_t *value);

    bool writeRegister(uint8_t reg, uint16_t value);

    bool setChargeCurrent(uint16_t current_mA);

    bool getChargeCurrent(uint16_t* current_mA);

    bool setChargeVoltage(uint16_t voltage_mV);

    bool getChargeVoltage(uint16_t* voltage_mV);

    bool setCharging(bool enable);

    bool isChargingEnabled();

    bool setInputCurrentLimit(uint16_t current_mA);

    bool getInputCurrentLimit(uint16_t* current_mA);

    bool setDischargeCurrentLimit(uint16_t current_mA);

    bool getDischargeCurrentLimit(uint16_t* current_mA);

    bool isConnected();

    bool setIadpGain(BQ24780SConst::IadpGain gain);

    bool setIdchgGain(BQ24780SConst::IdchgGain gain);

    BQ24780SConst::IadpGain getIadpGain() const { return current_iadp_gain_; }

    BQ24780SConst::IdchgGain getIdchgGain() const { return current_idchg_gain_; }

    uint16_t calculateIadpCurrent(uint16_t voltage_mV) const;

    uint16_t calculateIdchgCurrent(uint16_t voltage_mV) const;

    uint32_t calculatePmonPower(uint16_t voltage_mV) const;

    bool setHybridPowerBoost(bool enable);

    BQ24780SConst::ChipVariant getChipVariant() const { return chip_variant_; }

    bool setVsysMin(uint16_t voltage_mV);

    bool getVsysMin(uint16_t* voltage_mV);

    bool readProchotStatus(uint16_t* status);

    bool debugReadChargeRegisters();

    bool readAllRegisters(uint16_t* values);

private:
    I2CInterface* i2c;
    bool initialized_;
    BQ24780SConst::ChipVariant chip_variant_ = BQ24780SConst::ChipVariant::BQ24780S;

    BQ24780SConst::IadpGain current_iadp_gain_ = BQ24780SConst::IadpGain::Gain20x;
    BQ24780SConst::IdchgGain current_idchg_gain_ = BQ24780SConst::IdchgGain::Gain16x;

    bool last_connection_status_ = false;
    unsigned long last_connection_check_time_ = 0;

    bool configureMonitoringOutputs(bool enable_idchg, bool enable_pmon);
    bool configureDischargeRegulation(bool enable);

};

#endif
