#include "runtime.h"
#include "../../main/event_bus.h"
#include <cassert>
#include <cmath>

#define I2C_INTERFACE_H
#define HARDWARE_INTERFACE_H
#define BMS_H

enum { BQ24780S_ACOK_PIN, POWER_LED_PIN, CHARGING_LED_PIN, BQ24780S_IADP_PIN, BQ24780S_IDCHG_PIN,
       BQ24780S_PMON_PIN, INPUT_VOLTAGE_PIN, BATTERY_VOLTAGE_PIN, LED_MODE_ON, LED_MODE_OFF };

struct I2CInterface {
    uint16_t reg[256]{};
    bool online = true;
    int fail = -1, ignore = -1;
    unsigned starts = 0;
    bool isDeviceConnected(uint8_t) { return online; }
    bool readRegisterWord(uint8_t, uint8_t index, uint16_t* out) {
        if (!online) return false;
        *out = reg[index];
        return true;
    }
    bool writeRegisterWord(uint8_t, uint8_t index, uint16_t value) {
        if (!online || index == fail) return false;
        if (index == ignore) return true;
        if (index == 0x12 && !(value & 1)) {
            assert(reg[0x14] && reg[0x15]);
            ++starts;
        }
        reg[index] = value;
        return true;
    }
    bool stopped() const { return (reg[0x12] & 1) && !reg[0x14]; }
};

struct HardwareInterface {
    I2CInterface bus;
    bool ac = true;
    I2CInterface& getI2CInterface() { return bus; }
    bool readGPIO(int) { return ac; }
    void setLED(int, int) {}
    uint16_t readVoltage(int, float = 1) { return 0; }
    void readAllTemperatures(float& board, float& env) { board = env = 25; }
};

#include "../../main/power/bq24780s.cpp"
#include "../../main/power/power_management.cpp"
PowerManagement* powerManagement;

const ChemistryLimits& getChemistryLimits(BatteryChemistry_t chemistry) {
    assert(chemistry == CHEM_LFP);
    static const ChemistryLimits limits{.valid_cell_min_mV = 2000, .valid_cell_max_mV = 4000,
                                        .recommended_ov_mV = 3650};
    return limits;
}

struct Fixture {
    HardwareInterface hw;
    System_Global_State state{};
    Power_Config_t config = PowerManagement::getDefaultConfig();
    PowerManagement pm;
    Fixture() : pm(settings(), hw) {
        powerManagement = &pm;
        pm.setChargePathReady(true);
        now_ms = 0;
        timestamp = 0;
        state.bms.is_connected = true;
        state.bms.soc = 20;
        state.bms.current = 400;
        state.bms.temperature = 25;
        hw.bus.reg[0x14] = 1024;
        hw.bus.reg[0x15] = 16000;
    }
    Power_Config_t settings() {
        config.charging_window_count = 0;
        config.ac_stable_delay_ms = 0;
        return config;
    }
    void tick(unsigned ms) { now_ms += ms; pm.update(state); }
    void uv() {
        state.bms.chemistry = CHEM_LFP;
        state.bms.soc = state.bms.soc_error_est = 50;
        state.bms.soc_provisional = true;
        state.bms.cell_voltage_min = 2400;
        state.bms.cell_voltage_max = 3200;
        state.bms.fault_type = BMS_FAULT_UNDER_VOLTAGE;
        state.bms.current = 64;
    }
    void stopped() {
        assert(hw.bus.stopped() && !state.power.charger_enabled);
    }
    void start() {
        assert(!pm.acSampleReady());
        assert(pm.begin() && pm.acSampleReady() && hw.bus.stopped() && !hw.bus.reg[0x15]);
        tick(0);
        assert(state.power.ac_present);
        tick(10000);
        assert(state.power.charger_enabled && hw.bus.starts == 1);
    }
};

void uvRecovery() {
    for (int clock = 0; clock < 3; ++clock) {
        Fixture f;
        f.uv();
        if (clock) {
            f.config.max_charge_current = 64;
            f.config.charging_window_count = 1;
            f.config.charging_windows[0] = {0x7f, 0, 24};
            assert(f.pm.applyNewConfig(f.config));
            if (clock == 2) timestamp = 1800000000;
        }
        f.start();
        assert(f.hw.bus.reg[0x14] == 64);
        f.state.bms.soc = 50.2f;
        f.tick(5000);
        assert(f.state.power.charger_enabled && f.hw.bus.starts == 1 && f.hw.bus.reg[0x14] == 64);
        f.state.bms.fault_type = BMS_FAULT_NONE;
        f.state.bms.cell_voltage_min = 2850;
        f.tick(1);
        f.stopped();
        f.tick(61000);
        f.stopped();
        assert(f.hw.bus.starts == 1);
    }
    for (int fault = 0; fault < 16; ++fault) {
        Fixture f;
        f.uv();
        switch (fault) {
            case 0: f.state.bms.chemistry = CHEM_NCM; break;
            case 1: f.state.bms.soc_provisional = false; break;
            case 2: f.state.bms.fault_type = BMS_FAULT_NONE; break;
            case 3: f.state.bms.cell_voltage_min = 1999; break;
            case 4: f.state.bms.cell_voltage_max = 3650; break;
            case 5: f.state.bms.cell_voltage_max = 2300; break;
            case 6: f.state.bms.temperature = 0; break;
            case 7: f.pm.setChargePathReady(false); break;
            case 8: f.state.over_current_protection = true; break;
            case 9: f.state.short_circuit_protection = true; break;
            case 10: f.state.power.fault_type = POWER_FAULT_INPUT_UNDERVOLTAGE; break;
            case 11: f.state.bms.soc = NAN; break;
            case 12: f.state.bms.soc = 80; break;
            case 13: f.state.bms.fault_type = BMS_FAULT_OVER_VOLTAGE; break;
            case 14: f.state.bms.soc_error_est = NAN; break;
            case 15:
                f.config.charging_window_count = 1;
                f.config.charging_windows[0].day_mask = 0;
                timestamp = 1800000000;
                assert(f.pm.applyNewConfig(f.config));
                break;
        }
        assert(f.pm.begin());
        f.tick(10000);
        f.stopped();
        assert(!f.hw.bus.starts);
    }
    for (int fault = 0; fault < 7; ++fault) {
        Fixture f;
        f.uv();
        f.start();
        switch (fault) {
            case 0: f.state.bms.cell_voltage_min = 1999; break;
            case 1: f.state.bms.soc = 80; break;
            case 2: f.state.bms.soc_provisional = false; break;
            case 3: f.pm.setChargePathReady(false); break;
            case 4: f.state.bms.temperature = 60; break;
            case 5: f.state.emergency_shutdown = true; break;
            case 6: f.hw.ac = false; break;
        }
        f.tick(1);
        f.stopped();
    }
    {
        Fixture f;
        f.uv();
        f.config.charge_timeout_ms = 5000;
        assert(f.pm.applyNewConfig(f.config));
        f.start();
        f.tick(5000);
        f.stopped();
        f.tick(1000);
        f.stopped();
        assert(f.hw.bus.starts == 1);
    }
    {
        Fixture f;
        f.uv();
        f.config.charge_soc_stop = 50;
        assert(f.pm.applyNewConfig(f.config));
        assert(f.pm.begin());
        f.tick(10000);
        f.stopped();
        assert(!f.hw.bus.starts);
    }
    {
        Fixture f;
        f.uv();
        f.start();
        f.hw.bus.online = false;
        f.state.bms.cell_voltage_min = 1900;
        f.tick(1);
        // J1 语义：芯片整体不在（写败+探测读败双确认）→ 停机就地完结，
        // 只报 connected=false，不置 I2C 通信故障（悬挂故障会永久拒启充电）
        assert(!f.state.power.bq24780s_connected && !f.state.power.charger_enabled &&
               f.state.power.fault_type == POWER_FAULT_NONE);
        f.hw.bus.online = true;
        f.tick(5000);
        // 重插后经 retryInitialization 恢复：无残留故障位即无自锁
        assert(f.state.power.bq24780s_connected && f.state.power.fault_type == POWER_FAULT_NONE);
        f.stopped();
        assert(!f.pm.setChargingCurrent(500));
    }
    {
        Fixture f;
        f.start();
        f.uv();
        f.tick(1);
        assert(f.hw.bus.reg[0x14] == 64 && f.hw.bus.starts == 1);
        f.state.bms.current = 0;
        for (int i = 0; i < 3; ++i) f.tick(5000);
        f.stopped();
    }
}

int main() {
    uvRecovery();
    for (int limit : {64, 100, 127, 128, 500}) {
        Fixture f;
        f.config.charging_window_count = 1;
        f.config.charging_windows[0] = {0x7f, 0, 24};
        f.config.max_charge_current = limit;
        assert(f.pm.applyNewConfig(f.config));
        if (limit == 500) timestamp = 1800000000;
        f.start();
        assert(f.hw.bus.reg[0x14] == (limit == 500 ? 448 : 64));
        timestamp = 0;
        f.state.bms.soc = 40;
        f.tick(1000);
        assert(f.hw.bus.reg[0x14] == (limit == 500 ? 192 : 64) && f.hw.bus.starts == 1);
        f.state.bms.soc = 50;
        f.tick(1000);
        f.stopped();
    }
    for (int failed : {0x14, 0x15, 0x3b, 0x38, 0x3e}) {
        Fixture f;
        f.hw.bus.reg[0xff] = 0x38;
        f.hw.bus.fail = failed;
        assert(f.pm.begin() && f.pm.acSampleReady());
        f.tick(10000);
        assert(f.state.power.ac_present && !f.state.power.bq24780s_connected && !f.hw.bus.starts);
        f.hw.ac = false;
        EVENT_BUS.publishBool(EVT_HW_ACOK_CHANGED, false);
        assert(!f.state.power.ac_present);
        f.hw.bus.fail = -1;
        f.tick(5000);
        assert(f.state.power.bq24780s_connected && f.hw.bus.stopped());
    }
    for (int fault = 0; fault < 9; ++fault) {
        Fixture f;
        f.start();
        switch (fault) {
            case 0: f.state.bms.soc = 80; break;
            case 1: f.state.bms.soc = NAN; break;
            case 2: f.state.bms.is_connected = false; break;
            case 3: f.hw.ac = false; break;
            case 4: f.state.bms.temperature = NAN; break;
            case 5: f.state.emergency_shutdown = true; break;
            case 6: f.state.system.board_temperature = NAN; break;
            case 7: f.state.bms.fault_type = BMS_FAULT_OVER_VOLTAGE; break;
            case 8: f.pm.setChargePathReady(false); break;
        }
        f.tick(1);
        assert(f.hw.bus.stopped() && !f.state.power.charger_enabled);
    }
    {
        Fixture f;
        f.start();
        f.pm.setChargeVoltageHardMax(12003);
        assert(f.hw.bus.reg[0x15] == 12000);
        f.hw.bus.ignore = 0x15;
        f.pm.setChargeVoltageHardMax(11900);
        assert(f.hw.bus.stopped() && !f.state.power.bq24780s_connected);
        f.hw.bus.ignore = -1;
        f.tick(5000);
        assert(f.state.power.bq24780s_connected);
    }
    {
        Fixture f;
        f.start();
        f.config.charge_voltage_limit = 11800;
        f.hw.bus.ignore = 0x15;
        assert(f.pm.applyNewConfig(f.config));
        f.tick(1);
        assert(f.hw.bus.stopped() && !f.state.power.bq24780s_connected);
        f.hw.bus.ignore = -1;
        f.tick(5000);
        f.tick(61000);
        assert(f.hw.bus.reg[0x15] == 11792 && f.state.power.charger_enabled);
    }
    {
        Fixture f;
        f.start();
        f.hw.bus.online = false;
        f.pm.inhibitForRestart();
        f.hw.bus.online = true;
        f.tick(5000);
        f.tick(120000);
        assert(f.hw.bus.stopped() && !f.pm.setChargingCurrent(500) && f.hw.bus.starts == 1);
    }
}
