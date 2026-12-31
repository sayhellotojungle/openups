#include "SHTC3_Simulator.h"
#include "debug.h"
#include "freertos/task.h"

bool SHTC3_Simulator::begin(i2c_port_num_t port, int sdaPin, int sclPin) {
    if (running_) return true;
    setValues(temperature_, humidity_);
    reply_ = {};
    i2c_slave_config_t cfg{};
    cfg.i2c_port = port;
    cfg.sda_io_num = static_cast<gpio_num_t>(sdaPin);
    cfg.scl_io_num = static_cast<gpio_num_t>(sclPin);
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.slave_addr = SHTC3_I2C_ADDR;
    cfg.addr_bit_len = I2C_ADDR_BIT_LEN_7;
    cfg.send_buf_depth = 128;
    cfg.receive_buf_depth = 128;
    if (i2c_new_slave_device(&cfg, &device_) != ESP_OK) return false;
    queue_ = xQueueCreate(1, sizeof(shtc3_sim::Reply));
    stopped_ = xSemaphoreCreateBinary();
    if (!queue_ || !stopped_ || xTaskCreate(worker, "shtc3-slave", 3072, this,
            configMAX_PRIORITIES - 3, nullptr) != pdPASS) {
        cleanup();
        return false;
    }
    running_ = true;
    i2c_slave_event_callbacks_t callbacks{};
    callbacks.on_receive = onReceive;
    callbacks.on_request = onRequest;
    if (i2c_slave_register_event_callbacks(device_, &callbacks, this) != ESP_OK) {
        cleanup();
        return false;
    }
    return true;
}

void SHTC3_Simulator::cleanup() {
    if (device_) {
        i2c_slave_event_callbacks_t callbacks{};
        i2c_slave_register_event_callbacks(device_, &callbacks, nullptr);
    }
    if (running_) {
        shtc3_sim::Reply stop{};
        stop.length = 0xff;
        xQueueOverwrite(queue_, &stop);
        xSemaphoreTake(stopped_, portMAX_DELAY);
        running_ = false;
    }
    if (device_) i2c_del_slave_device(device_);
    if (queue_) vQueueDelete(queue_);
    if (stopped_) vSemaphoreDelete(stopped_);
    device_ = nullptr;
    queue_ = nullptr;
    stopped_ = nullptr;
}

void SHTC3_Simulator::setTemperature(float tempC) { setValues(tempC, humidity_); }
void SHTC3_Simulator::setHumidity(float rhPercent) { setValues(temperature_, rhPercent); }

void SHTC3_Simulator::setValues(float tempC, float rhPercent) {
    if (std::isfinite(tempC)) temperature_ = tempC;
    if (std::isfinite(rhPercent)) humidity_ = rhPercent;
    const auto next = shtc3_sim::encode(temperature_, humidity_);
    portENTER_CRITICAL(&mux_);
    responses_ = next;
    portEXIT_CRITICAL(&mux_);
}

bool SHTC3_Simulator::onReceive(i2c_slave_dev_handle_t, const i2c_slave_rx_done_event_data_t* event, void* arg) {
    if (event->length < 2) return false;
    auto& self = *static_cast<SHTC3_Simulator*>(arg);
    const uint16_t cmd = (event->buffer[0] << 8) | event->buffer[1];
    portENTER_CRITICAL_ISR(&self.mux_);
    self.reply_ = self.responses_.select(cmd);
    portEXIT_CRITICAL_ISR(&self.mux_);
    return false;
}

bool SHTC3_Simulator::onRequest(i2c_slave_dev_handle_t, const i2c_slave_request_event_data_t*, void* arg) {
    auto& self = *static_cast<SHTC3_Simulator*>(arg);
    BaseType_t wake = pdFALSE;
    xQueueOverwriteFromISR(self.queue_, &self.reply_, &wake);
    return wake == pdTRUE;
}

void SHTC3_Simulator::worker(void* arg) {
    auto& self = *static_cast<SHTC3_Simulator*>(arg);
    shtc3_sim::Reply reply;
    while (xQueueReceive(self.queue_, &reply, portMAX_DELAY) == pdTRUE) {
        if (reply.length == 0xff) break;
        uint32_t written = 0;
        if (i2c_slave_write(self.device_, reply.bytes, reply.length, &written, 20) != ESP_OK || written != reply.length)
            DBG.println("SHTC3: slave write failed");
    }
    xSemaphoreGive(self.stopped_);
    vTaskDelete(nullptr);
}
