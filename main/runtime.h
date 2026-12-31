#pragma once
#include <stdint.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

inline uint32_t millis() { return uint32_t(esp_timer_get_time() / 1000); }
inline uint32_t micros() { return uint32_t(esp_timer_get_time()); }
inline void delay(uint32_t ms) {
    auto ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks ? ticks : 1);
}
