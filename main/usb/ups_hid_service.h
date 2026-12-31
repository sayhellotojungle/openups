#pragma once

#include <atomic>
#include <stdint.h>
#include "data_structures.h"
#include "event_types.h"

#define HID_PD_IPRODUCT 0x01
#define HID_PD_SERIAL 0x02
#define HID_PD_MANUFACTURER 0x03
#define HID_PD_CYCLECOUNT 0x04
#define HID_PD_RECHARGEABLE 0x06
#define HID_PD_PRESENTSTATUS 0x07
#define HID_PD_CONFIGVOLTAGE 0x0A
#define HID_PD_VOLTAGE 0x0B
#define HID_PD_REMAININGCAPACITY 0x0C
#define HID_PD_RUNTIMETOEMPTY 0x0D
#define HID_PD_FULLCHRGECAPACITY 0x0E
#define HID_PD_WARNCAPACITYLIMIT 0x0F
#define HID_PD_CPCTYGRANULARITY1 0x10
#define HID_PD_REMNCAPACITYLIMIT 0x11
#define HID_PD_CAPACITYMODE 0x16
#define HID_PD_DESIGNCAPACITY 0x17
#define HID_PD_CPCTYGRANULARITY2 0x18

class UPS_HID_Service {
public:
    UPS_HID_Service() = default;
    ~UPS_HID_Service();
    UPS_HID_Service(const UPS_HID_Service&) = delete;
    UPS_HID_Service& operator=(const UPS_HID_Service&) = delete;

    bool begin();
    void update(const System_Global_State& globalState);
    bool isConnected() const;
    void end();
    void setBatteryConfig(uint8_t series_count, uint16_t nominal_voltage_mV, uint32_t design_capacity_mAh);
    void setCapacityMode(uint8_t mode);
    void setDefaultSOH(float soh);
    void setDeviceIdentifier(const char* identifier);

private:
    struct Config {
        uint8_t series = 3;
        uint16_t nominal = 3700;
        uint32_t design = 2000;
        uint8_t mode = 0;
        float defaultSoh = 100;
        char identifier[5] = "0000";
    } config;

    static void onHidConfigChanged(EventType, void* param);
    bool install();
    void refresh();
    struct Sample {
        float soc = 0;
        float soh = 0;
        float temperature = 0;
        uint32_t remaining = 0;
        uint16_t voltage = 0;
        int16_t current = 0;
        bool battery = false;
        bool ac = false;
    } sample;
    uint32_t lastFill = 0;
    uint32_t lastReport = 0;
    uint32_t stoppedAt = 0;
    uint16_t cycles = 1;
    uint8_t nextReport = 0;
    bool statusPending = false;
    bool initialized = false;
    bool restartPending = false;
    bool restarting = false;
    std::atomic<bool> connected{false};
};
