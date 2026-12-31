#include "power_io.h"
#include "pins_config.h"
#include <esp_adc/adc_cali_scheme.h>
#include <esp_rom_sys.h>
#include <algorithm>
#include <iterator>

bool PowerIo::begin(const uint8_t* inputs, size_t count, const uint8_t* leds, size_t ledCount, bool rgb) {
    gpio_config_t outputs{};
    outputs.mode = GPIO_MODE_OUTPUT;
    outputs.pin_bit_mask = (1ULL << BQ76920_I2CVCC_PIN) | (1ULL << TEMP_POWER_PIN);
    if (gpio_config(&outputs) != ESP_OK ||
        gpio_set_level(gpio_num_t(BQ76920_I2CVCC_PIN), 0) != ESP_OK ||
        gpio_set_level(gpio_num_t(TEMP_POWER_PIN), 0) != ESP_OK) return false;

    adc_oneshot_unit_init_cfg_t init{};
    init.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&init, &unit_) != ESP_OK) return false;
    adc_oneshot_chan_cfg_t channel{};
    channel.atten = ADC_ATTEN_DB_12;
    channel.bitwidth = ADC_BITWIDTH_12;
    for (size_t i = 0; i < count; ++i) {
        adc_unit_t unit;
        adc_channel_t ch;
        if (adc_oneshot_io_to_channel(inputs[i], &unit, &ch) != ESP_OK || unit != ADC_UNIT_1 ||
            adc_oneshot_config_channel(unit_, ch, &channel) != ESP_OK) return false;
        adc_cali_curve_fitting_config_t config{};
        config.unit_id = unit;
        config.chan = ch;
        config.atten = channel.atten;
        config.bitwidth = channel.bitwidth;
        if (adc_cali_create_scheme_curve_fitting(&config, &calibration_[ch]) != ESP_OK) return false;
    }

    ledc_timer_config_t timer{};
    timer.speed_mode = LEDC_LOW_SPEED_MODE;
    timer.duty_resolution = LEDC_TIMER_8_BIT;
    timer.timer_num = LEDC_TIMER_0;
    timer.freq_hz = 1000;
    timer.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&timer) != ESP_OK || ledCount >= LEDC_CHANNEL_MAX) return false;
    std::fill(std::begin(pwm_channels_), std::end(pwm_channels_), LEDC_CHANNEL_MAX);
    for (size_t i = 0; i <= ledCount; ++i) {
        uint8_t pin = i == ledCount ? BUZZER_PIN : leds[i];
        ledc_channel_config_t cfg{};
        cfg.gpio_num = pin;
        cfg.speed_mode = timer.speed_mode;
        cfg.channel = static_cast<ledc_channel_t>(i);
        cfg.timer_sel = timer.timer_num;
        if (ledc_channel_config(&cfg) != ESP_OK) return false;
        pwm_channels_[pin] = cfg.channel;
    }
    rgb_ready_ = rgb && setupStrip();
    return true;
}

bool PowerIo::listen(uint8_t pin, gpio_int_type_t edge, gpio_isr_t handler) {
    gpio_config_t cfg{};
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.pull_up_en = pin == RESET_BUTTON_PIN ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    cfg.intr_type = edge;
    return gpio_config(&cfg) == ESP_OK && gpio_isr_handler_add(gpio_num_t(pin), handler, nullptr) == ESP_OK;
}

bool PowerIo::millivolts(uint8_t pin, uint32_t& value) {
    adc_unit_t unit;
    adc_channel_t ch;
    int raw, mv;
    if (adc_oneshot_io_to_channel(pin, &unit, &ch) != ESP_OK || unit != ADC_UNIT_1 || !calibration_[ch] ||
        adc_oneshot_read(unit_, ch, &raw) != ESP_OK ||
        adc_cali_raw_to_voltage(calibration_[ch], raw, &mv) != ESP_OK || mv < 0) return false;
    value = mv;
    return true;
}

void PowerIo::pwm(uint8_t pin, uint32_t duty) {
    if (pin >= GPIO_NUM_MAX || pwm_channels_[pin] == LEDC_CHANNEL_MAX) return;
    const auto channel = pwm_channels_[pin];
    const uint32_t value = duty >= 255 ? 256 : duty;
    if (ledc_set_duty(LEDC_LOW_SPEED_MODE, channel, value) != ESP_OK ||
        ledc_update_duty(LEDC_LOW_SPEED_MODE, channel) != ESP_OK) ++failures_;
}

PowerIo::PwmStatus PowerIo::pwmStatus(uint8_t pin) {
    PwmStatus status;
    if (pin >= GPIO_NUM_MAX || pwm_channels_[pin] == LEDC_CHANNEL_MAX) return status;
    status.bound = true;
    status.duty = ledc_get_duty(LEDC_LOW_SPEED_MODE, pwm_channels_[pin]);
    constexpr unsigned count = 16;
    for (unsigned i = 0; i < count; ++i) {
        if (gpio_get_level(gpio_num_t(pin))) status.high++;
        esp_rom_delay_us(1337);
    }
    status.samples = count;
    return status;
}

bool PowerIo::setupStrip() {
    rmt_tx_channel_config_t tx{};
    tx.gpio_num = gpio_num_t(RGB_LED_PIN);
    tx.clk_src = RMT_CLK_SRC_DEFAULT;
    tx.resolution_hz = 10000000;
    tx.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
    tx.trans_queue_depth = 1;
    if (rmt_new_tx_channel(&tx, &strip_) != ESP_OK) return false;
    rmt_bytes_encoder_config_t bytes{};
    bytes.bit0.level0 = bytes.bit1.level0 = 1;
    bytes.bit0.duration0 = 4;
    bytes.bit0.duration1 = 8;
    bytes.bit1.duration0 = 8;
    bytes.bit1.duration1 = 4;
    bytes.flags.msb_first = true;
    if (rmt_new_bytes_encoder(&bytes, &encoder_) == ESP_OK && rmt_enable(strip_) == ESP_OK) return true;
    if (encoder_) rmt_del_encoder(encoder_);
    rmt_del_channel(strip_);
    encoder_ = nullptr;
    strip_ = nullptr;
    return false;
}

void PowerIo::show(uint8_t red, uint8_t green, uint8_t blue, uint8_t brightness) {
    if (!rgb_ready_) return;
    auto scale = [brightness](uint8_t c) { return uint8_t((c * (brightness + 1)) >> 8); };
    grb_[0] = scale(green);
    grb_[1] = scale(red);
    grb_[2] = scale(blue);
    rmt_transmit_config_t cfg{};
    rgb_ready_ = rmt_transmit(strip_, encoder_, grb_, sizeof(grb_), &cfg) == ESP_OK &&
                 rmt_tx_wait_all_done(strip_, 20) == ESP_OK;
}
