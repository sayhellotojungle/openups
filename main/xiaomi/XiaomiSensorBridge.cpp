#include "XiaomiSensorBridge.h"
#include "debug.h"
#include "runtime.h"
#include "driver/gpio.h"

static constexpr auto powerPin = static_cast<gpio_num_t>(XIAOMI_POWER_PIN);

XiaomiSensorBridge::XiaomiSensorBridge() : config_(nullptr), initialized_(false), lastUpdateTime_(0) {}

XiaomiSensorBridge::~XiaomiSensorBridge() {
    if (initialized_) gpio_set_level(powerPin, 0);
    shtc3_.cleanup();
}

void XiaomiSensorBridge::setConfig(Configuration* config) { config_ = config; }

bool XiaomiSensorBridge::begin() {
    if (initialized_) return true;
    if (gpio_set_level(powerPin, 0) != ESP_OK || gpio_set_direction(powerPin, GPIO_MODE_OUTPUT) != ESP_OK) return false;
    shtc3_.setValues(20.f, 70.f);
    if (!shtc3_.begin(I2C_NUM_1, XIAOMI_SDA_PIN, XIAOMI_SCL_PIN)) return false;
    if (gpio_set_level(powerPin, 1) != ESP_OK) {
        shtc3_.cleanup();
        return false;
    }
    initialized_ = true;
    DBG.println("XiaomiBridge: Init complete");
    return true;
}

void XiaomiSensorBridge::update(const System_Global_State& state) {
    if (!initialized_) return;
    const auto now = millis();
    if (now - lastUpdateTime_ < 3000) return;
    shtc3_.setValues(state.bms.temperature, state.bms.soc);
    lastUpdateTime_ = now;
}
