#include "../../main/power/power_logic.h"
#include "../../main/power/fet_action.h"
#include "../../main/power/protection.h"
#include <cassert>
#include <cmath>
#include <thread>

using namespace power_logic;

static void chemistry() {
    assert(ncmSoc(2999) == 0 && ncmSoc(4201) == 100);
    assert(ncmSoc(3608) == 26 + 15 / 7.0f);
    for (int mv = 2500; mv < 4500; ++mv) assert(ncmSoc(mv) <= ncmSoc(mv + 1));
    assert(lfpSoc(2500) == 0 && lfpSoc(3650) == 100);
    assert(lfpSoc(3250) == 22 && lfpSoc(3350) == 87);
    for (int mv = 3251; mv < 3350; ++mv) assert(lfpSoc(mv) == -1);
    assert(lfpSoc(3240) == 19.5f);
    uint32_t start = 0;
    assert(!lfpFull(3450, 3400, 50, 100, 50, start) && !start);
    assert(!lfpFull(3451, 3400, 50, 100, 100, start));
    assert(!lfpFull(3451, 3400, 50, 100, 60099, start));
    assert(lfpFull(3451, 3400, 50, 100, 60100, start));
    assert(!lfpFull(3451, 3399, 50, 100, 60101, start) && !start);
    assert(!lfpFull(3451, 3400, 100, 100, 60102, start) && !start);
    assert(!lfpFull(3451, 3400, 50, 100, UINT32_MAX - 999, start));
    assert(lfpFull(3451, 3400, 50, 100, 59000, start));
}

static void temperatures() {
    constexpr uint16_t table[] = {583, 607, 632};
    assert(ntc(583, table, 3) == -10 && ntc(632, table, 3) == -8);
    assert(ntc(595, table, 3) == -9.5f);
    assert(std::isnan(ntc(582, table, 3)) && std::isnan(ntc(633, table, 3)));
    for (float t : {NAN, INFINITY, -51.0f, 151.0f}) {
        const auto state = thermalState(t, 25, 75, 65);
        assert(state.sensorFault && state.overTemperature && !state.recovered);
        assert(thermalState(25, t, 75, 65).overTemperature);
    }
    assert(thermalState(76, 25, 75, 65).overTemperature);
    assert(!thermalState(75, 25, 75, 65).overTemperature);
    assert(!thermalState(25, 66, 75, 65).recovered);
    assert(thermalState(65, 65, 75, 65).recovered);
}

static void chargeWindows() {
    struct Window { uint8_t day_mask, start_hour, end_hour; };
    constexpr Window windows[] = {{1 << 6, 22, 6}, {2, 8, 18}, {4, 12, 12}};
    for (int day = 0; day < 7; ++day) {
        for (int h = 0; h < 24; ++h) {
            bool expected = (day == 6 && h >= 22) || (day == 0 && h < 6) ||
                            (day == 1 && h >= 8 && h < 18) || day == 2;
            assert(withinWindow(day, h, windows, 3) == expected);
            assert(withinWindow(day, h, windows, 0));
        }
    }
    assert(withinWindow(7, 10, windows, 3) && withinWindow(3, 24, windows, 3));
}

static void crcFrames() {
    const uint8_t check[] = "123456789";
    assert(crc8(check, 9) == 0xf4);
    const uint8_t first[] = {0x11, 0x12};
    uint8_t bytes[] = {0x12, crc8(first, 2), 0x34, 0, 0x56, 0, 0x78, 0};
    for (int i = 2; i < 8; i += 2) bytes[i + 1] = crc8(bytes + i, 1);
    uint16_t words[2]{};
    assert(decodeWords(8, bytes, words, 2));
    assert(words[0] == 0x1234 && words[1] == 0x5678);
    assert(!decodeWords(9, bytes, words, 2));
    for (auto& byte : bytes) {
        byte ^= 1;
        assert(!decodeWords(8, bytes, words, 2));
        byte ^= 1;
    }
}

#include "power/trip.h"
static void fetPriority() {
    uint8_t code;
    assert(!trip(3500,0.38f,0,false,code));
    assert(!trip(3000,0,0,false,code));
    for (int mv=2000;mv<=4500;mv++) {
        const bool over=mv>=3200;
        if (!trip(mv,0.38f,0,over,code)) continue;
        float decoded=((over?8200:4096)+16*code)*0.38f;
        assert(std::abs(decoded-mv)<6.09f);
        assert(over ? decoded<=mv+0.001f : decoded>=mv-0.001f);
    }
    System_Global_State state{};
    assert(chargingBlocked(state));
    state.bms.is_connected=true;
    assert(chargingBlocked(state));
    state.power.bq24780s_connected=true;
    assert(!chargingBlocked(state));
    for (auto fault : {BMS_FAULT_OVER_TEMP, BMS_FAULT_OVER_CURRENT, BMS_FAULT_SHORT_CIRCUIT, BMS_FAULT_OVER_VOLTAGE, BMS_FAULT_CHIP_ERROR, BMS_FAULT_PASSIVE_SHUTDOWN}) {
        state.bms.fault_type = fault;
        assert(chargingBlocked(state));
    }
    state.bms.fault_type = BMS_FAULT_NONE;
    for (auto fault : {POWER_FAULT_OVER_TEMPERATURE, POWER_FAULT_OVER_CURRENT, POWER_FAULT_SHORT_CIRCUIT}) {
        state.power.fault_type = fault;
        assert(chargingBlocked(state));
    }
    state.power.fault_type = POWER_FAULT_NONE;
    state.over_temp_protection = true;
    assert(chargingBlocked(state));
    std::atomic<PendingFETAction> slot{FET_ACTION_NONE};
    for (auto protection : {FET_ACTION_DISABLE_DISCHARGE, FET_ACTION_DISABLE_CHARGE,
                            FET_ACTION_DISABLE_BOTH, FET_ACTION_ENTER_SHIP_MODE, FET_ACTION_EMERGENCY_SHUTDOWN}) {
        for (auto recovery : {FET_ACTION_ENABLE_CHARGE, FET_ACTION_ENABLE_DISCHARGE}) {
            slot = FET_ACTION_NONE;
            assert(enqueueFet(slot, recovery));
            assert(enqueueFet(slot, protection));
            assert(!enqueueFet(slot, recovery) && slot == protection);
            assert(enqueueFet(slot, protection) && slot == protection);
        }
    }
    assert(!enqueueFet(slot, FET_ACTION_ENTER_SHIP_MODE));
    slot = FET_ACTION_DISABLE_CHARGE;
    assert(enqueueFet(slot, FET_ACTION_DISABLE_DISCHARGE) && slot == FET_ACTION_DISABLE_BOTH);
    auto processing = slot.load();
    assert(enqueueFet(slot, FET_ACTION_EMERGENCY_SHUTDOWN));
    assert(!slot.compare_exchange_strong(processing, FET_ACTION_NONE));
    assert(slot == FET_ACTION_EMERGENCY_SHUTDOWN);
    slot = FET_ACTION_NONE;
    auto repeat = [&](PendingFETAction action) {
        for (int i = 0; i < 10000; ++i) enqueueFet(slot, action);
    };
    std::thread a(repeat, FET_ACTION_ENABLE_DISCHARGE);
    std::thread b(repeat, FET_ACTION_DISABLE_BOTH);
    std::thread c(repeat, FET_ACTION_EMERGENCY_SHUTDOWN);
    a.join();
    b.join();
    c.join();
    assert(slot == FET_ACTION_EMERGENCY_SHUTDOWN);
}

int main() {
    fetPriority();
    chemistry();
    temperatures();
    chargeWindows();
    crcFrames();
}
