#pragma once

#include "SHTC3_Protocol.h"
#include "driver/i2c_slave.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

inline constexpr uint16_t SHTC3_I2C_ADDR = 0x70;

class SHTC3_Simulator {
public:
    bool begin(i2c_port_num_t port, int sdaPin, int sclPin);
    void setTemperature(float tempC);
    void setHumidity(float rhPercent);
    void setValues(float tempC, float rhPercent);
    void cleanup();
    void update() {}

private:
    static bool onReceive(i2c_slave_dev_handle_t, const i2c_slave_rx_done_event_data_t*, void*);
    static bool onRequest(i2c_slave_dev_handle_t, const i2c_slave_request_event_data_t*, void*);
    static void worker(void*);
    i2c_slave_dev_handle_t device_ = nullptr;
    QueueHandle_t queue_ = nullptr;
    SemaphoreHandle_t stopped_ = nullptr;
    bool running_ = false;
    float temperature_ = 20.f;
    float humidity_ = 70.f;
    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    shtc3_sim::Responses responses_{};
    shtc3_sim::Reply reply_{};
};
