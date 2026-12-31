#include "bms.h"
#include <cstdio>
#include <memory>

constexpr int CHG = CHARGE_ENABLE_BIT, DSG = DISCHARGE_ENABLE_BIT, BOTH = CHG | DSG;

struct Fixture {
    I2CInterface bus;
    System_Global_State state{};
    std::unique_ptr<BMS> bms;
    int mv;

    explicit Fixture(BatteryChemistry_t chem, int initial = 0)
        : bms(BMS::create(chem, bus, BMS::getDefaultConfig(4, chem))),
          mv(chem == CHEM_NCM ? 3800 : 3400) {
        nowMs = 1000;
        powered = false;
        state.power.ac_present = false;
        bus.reg[SYS_CTRL2_REG_ADDR] = initial;
        bus.reg[GAIN_REG1_ADDR] = 0x04;
        bus.reg[GAIN_REG2_ADDR] = 0xe0;
        bus.word(TEMP_REG_HIGH, 4319);
        for (int channel : {0, 1, 2, 4}) cell(channel, mv);
    }
    void cell(int channel, int value) {
        bus.word(VOLTAGE_BASE_ADDR + channel * 2, (value * 1000 + 379) / 380);
    }
    int fets() const { return bus.reg[SYS_CTRL2_REG_ADDR] & BOTH; }
    void tick(unsigned ms = 1000) {
        delay(ms);
        bms->update(state);
        bms->reconcileFets(true, false);
    }
    void normal() {
        assert(bms->begin());
        tick(0);
        assert(state.bms.is_connected && state.bms.fault_type == BMS_FAULT_NONE);
        assert(state.bms.cell_voltage_min == mv && state.bms.cell_voltage_max == mv);
        assert(state.bms.temperature == 25 && state.bms.voltage == 4 * mv);
        assert(!(fets() & DSG));
        tick();
        assert(bms->socReady() && fets() == BOTH);
    }
};

void batteryBoot(BatteryChemistry_t chem) {
    Fixture f(chem, BOTH);
    f.bus.word(CURRENT_REG_HIGH, -300);
    assert(f.bms->begin());
    assert(f.fets() == DSG && !f.bus.fetWrites.empty());
    for (int v : f.bus.fetWrites) assert(v == DSG);
    f.tick(0);
    f.tick();
    assert(f.state.bms.current < -400 && !f.bms->socReady());
    for (int v : f.bus.fetWrites) assert(v & DSG);
    f.bms->reconcileFets(true, true);
    assert(!(f.fets() & DSG));
}

void waitingSoc(BatteryChemistry_t chem) {
    Fixture f(chem);
    assert(f.bms->begin());
    f.bus.word(CURRENT_REG_HIGH, -300);
    f.tick(0);
    assert(!(f.fets() & DSG));
    f.tick();
    assert(!f.bms->socReady() && f.fets() == BOTH);
    assert(f.state.bms.soc_provisional);
    assert(f.bms->saveToStorage());
    assert(f.bms->preferences_.getFloat(PREFS_KEY_REMAINING_CAP, 0) < 0);
    f.bus.word(CURRENT_REG_HIGH, 0);
    for (int i = 0; i < 70; ++i) f.tick();
    if (chem == CHEM_NCM) assert(f.bms->socReady());
    assert(f.fets() == BOTH);
}

void uvCharge(BatteryChemistry_t chem) {
    for (bool shorted : {false, true}) {
        Fixture f(chem);
        assert(f.bms->begin());
        f.cell(1, getChemistryLimits(chem).recommended_uv_mV - 10);
        f.bus.reg[STATUS_REG_ADDR] = STAT_UV;
        f.tick(0);
        assert(f.state.bms.fault_type == BMS_FAULT_UNDER_VOLTAGE && f.fets() == 0);
        if (shorted) f.bus.reg[STATUS_REG_ADDR] |= STAT_SCD;
        f.bms->reconcileFets(false, true, true);
        assert(f.fets() == (shorted ? 0 : CHG));
        f.tick();
        f.bms->reconcileFets(false, true, true);
        assert(f.fets() == (shorted ? 0 : CHG));
        assert(f.bms->chargePathReady() == !shorted);
        for (int v : f.bus.fetWrites) assert(!(v & DSG));
    }
}

void recovery(BatteryChemistry_t chem) {
    Fixture f(chem);
    f.normal();
    f.bms->reconcileFets(true, true);
    assert(f.fets() == CHG);
    f.bus.reg[SYS_CTRL2_REG_ADDR] |= DSG;
    delay(1100);
    f.bms->reconcileFets(true, true);
    assert(f.fets() == CHG);
    f.tick();
    assert(f.fets() == BOTH);
    for (int bad : {0, 1500, 4800}) {
        f.cell(4, bad);
        f.tick();
        assert(!f.state.bms.is_connected && !f.bms->socReady());
        // M2b 去抖：单次无效样本继承上一轮故障、不切 FET，连续 3 次才判 CHIP_ERROR
        assert(f.state.bms.fault_type == BMS_FAULT_NONE && f.fets() == BOTH);
        f.tick();
        assert(f.state.bms.fault_type == BMS_FAULT_NONE && f.fets() == BOTH);
        f.tick();
        assert(f.state.bms.fault_type == BMS_FAULT_CHIP_ERROR && f.fets() == 0);
        f.cell(4, f.mv);
        f.tick();
        assert(f.state.bms.is_connected && f.fets() == BOTH);
    }
    f.bus.failRead = STATUS_REG_ADDR;
    f.tick();
    // M2a：状态读失败本身不切 FET（回归原固件语义），去抖满 3 次才保护
    assert(f.bus.failures && !f.state.bms.is_connected && f.fets() == BOTH);
    f.tick();
    f.tick();
    assert(f.state.bms.fault_type == BMS_FAULT_CHIP_ERROR && f.fets() == 0);
    f.bus.failRead = -1;
    f.tick();
    assert(f.fets() == BOTH);
}

void voltageFaults(BatteryChemistry_t chem) {
    Fixture f(chem);
    f.normal();
    auto cfg = BMS::getDefaultConfig(4, chem);
    f.cell(1, cfg.cell_ov_threshold + 10);
    f.tick();
    assert(f.state.bms.fault_type == BMS_FAULT_OVER_VOLTAGE && f.fets() == DSG);
    f.cell(1, f.mv);
    f.tick();
    assert(f.fets() == BOTH);
    f.cell(2, cfg.cell_uv_threshold - 10);
    f.tick();
    assert(f.state.bms.fault_type == BMS_FAULT_UNDER_VOLTAGE && !(f.fets() & DSG));
    f.cell(2, cfg.cell_uv_threshold + 10);
    f.tick();
    assert(!(f.fets() & DSG));
    f.cell(2, f.mv);
    f.tick();
    assert(f.fets() == BOTH);
}

void shortCircuit(BatteryChemistry_t chem) {
    {
        Fixture boot(chem, BOTH);
        boot.bus.reg[STATUS_REG_ADDR] = STAT_SCD;
        assert(boot.bms->begin());
        boot.tick();
        assert(boot.fets() == 0 && boot.state.bms.fault_type == BMS_FAULT_SHORT_CIRCUIT);
        assert(boot.bus.reg[STATUS_REG_ADDR] & STAT_SCD);
    }
    Fixture f(chem);
    f.normal();
    f.bus.reg[STATUS_REG_ADDR] = STAT_SCD | STAT_CC_READY;
    EventBus::getInstance().publish(EVT_BMS_ALARM_INTERRUPT, nullptr);
    f.bus.reg[STATUS_REG_ADDR] = 0;
    f.bus.fetWrites.clear();
    f.tick();
    assert(f.state.bms.fault_type == BMS_FAULT_SHORT_CIRCUIT && f.fets() == 0);
    assert(!f.bms->clearFault() && !f.bms->enableDischarge() && !f.bms->enableCharge());
    f.tick(31000);
    assert(f.state.bms.fault_type == BMS_FAULT_SHORT_CIRCUIT && f.fets() == 0);
    for (int v : f.bus.fetWrites) assert(v == 0);
}

void configFailure(BatteryChemistry_t chem) {
    Fixture f(chem);
    f.normal();
    auto cfg = BMS::getDefaultConfig(4, chem);
    cfg.cell_ov_threshold -= 20;
    auto old = f.bus.reg[OV_TRIP_REG_ADDR];
    f.bus.failWrite = OV_TRIP_REG_ADDR;
    assert(f.bms->applyNewConfig(cfg));
    f.tick();
    assert(f.bus.failures && f.bus.reg[OV_TRIP_REG_ADDR] == old);
    assert(!f.state.bms.is_connected && !f.bms->socReady() && f.fets() == 0);
    f.bus.failWrite = -1;
    f.tick();
    assert(!f.state.bms.is_connected && f.fets() == 0);
    f.tick(30000);
    assert(f.bus.reg[OV_TRIP_REG_ADDR] != old && f.state.bms.is_connected);
    f.tick(4000);
    assert(f.bms->socReady() && f.fets() == BOTH);
}

void balance(BatteryChemistry_t chem) {
    Fixture f(chem);
    f.bms->preferences_.putUChar(PREFS_KEY_DATA_CHEM, chem);
    f.bms->preferences_.putULong64(PREFS_KEY_BAL_EVENTS, (uint64_t{16383}<<50) | (uint64_t{1023}<<20) | 255);
    f.normal();
    f.cell(0,f.mv+40);
    f.cell(2,f.mv+40);
    f.tick();
    assert(f.bms->startBalancing(f.state.bms));
    assert(f.bus.reg[CELL_BALANCE_REG_ADDR]==5);
    assert(f.bms->saveToStorage());
    const auto counts=f.bms->preferences_.getULong64(PREFS_KEY_BAL_EVENTS,0);
    assert((counts&1023)==256 && ((counts>>20)&1023)==1023 && (counts>>50)==16383);
    f.cell(1,getChemistryLimits(chem).recommended_uv_mV-10);
    f.tick();
    assert(!f.state.bms.balancing_active && !f.bus.reg[CELL_BALANCE_REG_ADDR]);
}

void storedCapacity(BatteryChemistry_t chem) {
    Fixture f(chem);
    f.bms->preferences_.putUChar(PREFS_KEY_DATA_CHEM, chem);
    f.bms->preferences_.putFloat(PREFS_KEY_REMAINING_CAP, 500);
    f.normal();
    assert(f.state.bms.soc > 24 && f.state.bms.soc < 26);
}

int main() {
    for (auto chem : {CHEM_NCM, CHEM_LFP}) {
        batteryBoot(chem);
        waitingSoc(chem);
        uvCharge(chem);
        recovery(chem);
        voltageFaults(chem);
        shortCircuit(chem);
        configFailure(chem);
        balance(chem);
        storedCapacity(chem);
        std::printf("%s: BMS host tests passed\n", getChemistryLimits(chem).name);
    }
}
