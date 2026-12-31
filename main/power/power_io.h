#pragma once
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <driver/rmt_tx.h>
#include <driver/rmt_encoder.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_adc/adc_cali.h>
#include <esp_attr.h>
#include <soc/soc_caps.h>

class PowerIo {
public:
    struct PwmStatus {
        bool bound = false;
        uint32_t duty = 0;
        unsigned high = 0;
        unsigned samples = 0;
    };

private:
    adc_oneshot_unit_handle_t unit_{};
    adc_cali_handle_t calibration_[SOC_ADC_MAX_CHANNEL_NUM]{};
    ledc_channel_t pwm_channels_[GPIO_NUM_MAX]{};
    unsigned failures_ = 0;
    rmt_channel_handle_t strip_{};
    rmt_encoder_handle_t encoder_{};
    uint8_t grb_[3]{};
    bool rgb_ready_ = false;
    bool setupStrip();
public:
    bool begin(const uint8_t* inputs, size_t count, const uint8_t* leds, size_t ledCount, bool rgb);
    bool listen(uint8_t pin, gpio_int_type_t edge, gpio_isr_t handler);
    bool millivolts(uint8_t pin, uint32_t& value);
    void pwm(uint8_t pin, uint32_t duty);
    PwmStatus pwmStatus(uint8_t pin);
    unsigned pwmErrors() const { return failures_; }
    bool stripReady() const { return rgb_ready_; }
    void show(uint8_t red, uint8_t green, uint8_t blue, uint8_t brightness);
};
