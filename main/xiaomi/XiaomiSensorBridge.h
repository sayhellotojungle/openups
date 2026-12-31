#ifndef XIAOMI_SENSOR_BRIDGE_H
#define XIAOMI_SENSOR_BRIDGE_H

#include "SHTC3_Simulator.h"
#include "data_structures.h"
#include "pins_config.h"

class XiaomiSensorBridge {
public:
    XiaomiSensorBridge();
    ~XiaomiSensorBridge();

    bool begin();
    void update(const System_Global_State& state);
    void setConfig(Configuration* config);

private:
    SHTC3_Simulator shtc3_;

    Configuration* config_;
    bool initialized_;

    uint32_t lastUpdateTime_;
};

#endif
