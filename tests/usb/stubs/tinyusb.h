#pragma once
#include "tusb.h"
constexpr int ESP_OK = 0;
inline const char* esp_err_to_name(int) { return "error"; }
struct tinyusb_config_t {
    struct {
        const tusb_desc_device_t* device;
        const char** string;
        int string_count;
        const uint8_t* full_speed_config;
    } descriptor;
};
inline tinyusb_config_t installedConfig{};
inline bool failInstall = false;
inline int tinyusb_driver_install(const tinyusb_config_t* cfg) {
    assert(!installed);
    if (failInstall) return -1;
    installed = true;
    installedConfig = *cfg;
    return ESP_OK;
}
inline int tinyusb_driver_uninstall() {
    assert(installed && !mounted);
    installed = false;
    return ESP_OK;
}
