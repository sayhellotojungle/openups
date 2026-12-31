#include "power_logic.h"
#include "hardware_interface.h"
#include "utils.h"
#include "runtime.h"
#include <cstring>
#include <algorithm>
#include <cmath>
#include <esp_rom_sys.h>

#include <math.h>
#include "debug.h"

static HardwareInterface* g_hardware_instance = nullptr;

HardwareInterface::HardwareInterface(uint8_t led_brightness, uint8_t buzzer_volume, bool buzzer_enabled, bool init_rgb)
    : init_rgb_(init_rgb), system_status_(0), rgb_mode_(RGB_MODE_OFF), rgb_color_{},
      buzzer_mode_(BUZZER_MODE_OFF), buzzer_last_time_(0), buzzer_beep_count_(0),
      buzzer_beep_on_(false), buzzer_state_(false), last_update_time_(0), last_led_update_time_(0),
      button_press_start_time_(0), flag_acok_changed_(false), flag_prochot_alert_(false),
      prochot_low_latched_(false), flag_tbstat_changed_(false), flag_bms_alert_(false),
      flag_button_pressed_(false), last_acok_state_(false), last_prochot_state_(false),
      last_tbstat_state_(false), button_state_(BTN_IDLE) {
    led_brightness_ = Utils::applyGammaMapping(std::min(led_brightness, (uint8_t)100), 80);
    buzzer_volume_ = Utils::applyGammaMapping(std::min(buzzer_volume, (uint8_t)100), 150);
    buzzer_enabled_ = buzzer_enabled;

    memset(led_modes_, LED_MODE_OFF, sizeof(led_modes_));

    memset(adc_calibration_, ADC_CAL_DEFAULT_VALUE, sizeof(adc_calibration_));

    adc_cal_preferences_.open(ADC_CAL_NVS_NAMESPACE);

    g_hardware_instance = this;

    DBG.printf("HW: brightness=%u%%->%u, volume=%u%%->%u, enabled=%s\n",
                   std::min(led_brightness, (uint8_t)100), led_brightness_,
                   std::min(buzzer_volume, (uint8_t)100), buzzer_volume_,
                   buzzer_enabled_ ? "yes" : "no");
}

HardwareInterface::HardwareInterface(const Configuration& config, bool init_rgb)
    : HardwareInterface(config.led_brightness, config.buzzer_volume, config.buzzer_enabled, init_rgb) {}

bool HardwareInterface::begin() {
    DBG.println("HW: Initializing...");

    if (!initGPIOs()) return false;

    if (!i2cInterface_.initialize(I2C_SDA_PIN, I2C_SCL_PIN, 100000)) {
        DBG.println("HW: I2C init failed");
        return false;
    }

    esp_err_t result = gpio_install_isr_service(0);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return false;
    if (!io_.listen(BQ24780S_ACOK_PIN, GPIO_INTR_ANYEDGE, handleAcokInterrupt) ||
        !io_.listen(BQ24780S_PROCHOT_PIN, GPIO_INTR_ANYEDGE, handleProchotInterrupt) ||
        !io_.listen(BQ24780S_TBSTAT_PIN, GPIO_INTR_ANYEDGE, handleTbstatInterrupt) ||
        !io_.listen(BQ76920_ALERT_PIN, GPIO_INTR_POSEDGE, handleBmsAlertInterrupt) ||
        !io_.listen(RESET_BUTTON_PIN, GPIO_INTR_NEGEDGE, handleButtonInterrupt)) return false;
    initADCCalibration();

    DBG.println("HW: Init complete");
    return true;
}

void HardwareInterface::initADCCalibration() {
    DBG.println("HW: Loading ADC calibration from NVS...");
    bool any_loaded = false;

    for (uint8_t i = 0; i < ADC_CAL_PIN_COUNT; i++) {
        char key[16];
        snprintf(key, sizeof(key), "pin_%u", ADC_CAL_PINS[i]);

        uint32_t cal_value = adc_cal_preferences_.getUInt(key, ADC_CAL_DEFAULT_VALUE);
        if (cal_value >= ADC_CAL_MIN_VALUE && cal_value <= ADC_CAL_MAX_VALUE) {
            adc_calibration_[i] = (uint8_t)cal_value;
            any_loaded = true;
            DBG.printf("HW: ADC cal pin %u -> %u (%.2fx)\n",
                           ADC_CAL_PINS[i], adc_calibration_[i], adc_calibration_[i] / 100.0f);
        }
    }

    if (any_loaded) {
        DBG.println("HW: ADC calibration loaded from NVS");
    } else {
        DBG.println("HW: No valid ADC calibration found, using defaults");
    }
}

bool HardwareInterface::initGPIOs() {
    return io_.begin(ADC_CAL_PINS, ADC_CAL_PIN_COUNT, LED_PINS, LED_COUNT, init_rgb_);
}

void HardwareInterface::syncInitialState() {
    DBG.println("HW: Syncing states...");

    bool acok_state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_ACOK_PIN));
    bool prochot_state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_PROCHOT_PIN));
    bool tbstat_state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_TBSTAT_PIN));

    DBG.printf("States - ACOK:%d PROCHOT:%d TBSTAT:%d\n",
                   acok_state, prochot_state, tbstat_state);

    last_acok_state_ = acok_state;
    last_prochot_state_ = prochot_state;
    last_tbstat_state_ = tbstat_state;

    EventBus::getInstance().publish(EVT_HW_ACOK_CHANGED, &acok_state);
    EventBus::getInstance().publish(EVT_HW_PROCHOT_ALERT, &prochot_state);
    EventBus::getInstance().publish(EVT_HW_TBSTAT_CHANGED, &tbstat_state);
}

void HardwareInterface::update() {
    unsigned long current_time = millis();

    if (current_time - last_led_update_time_ >= 50) {
        updateLEDs();
        updateRGBLED();
        updateBuzzer();
        last_led_update_time_ = current_time;
    }

    processInterruptFlags();
    processButtonLogic();
}

bool HardwareInterface::readGPIO(uint8_t pin) {
    return gpio_get_level(static_cast<gpio_num_t>(pin)) == 1;
}

void HardwareInterface::writeGPIO(uint8_t pin, bool value) {
    gpio_set_level(static_cast<gpio_num_t>(pin), value);
}

uint16_t HardwareInterface::readVoltage(uint8_t pin, float divider_ratio) {
    const auto value = filterADCRead(pin);
    return value == UINT32_MAX ? 0 : (uint16_t)(value * divider_ratio);
}

float HardwareInterface::readNTCTemperature(uint8_t pin, const uint16_t* table, size_t table_size) {
    uint32_t adc_val = filterADCRead(pin);
    if (adc_val == UINT32_MAX) return NAN;

    return power_logic::ntc(adc_val, table, table_size);
}

uint32_t HardwareInterface::filterADCRead(uint8_t pin) {
    uint32_t sum = 0;
    unsigned valid = 0;
    for (unsigned i = 0; i < 10; ++i) {
        uint32_t mv;
        if (io_.millivolts(pin, mv)) {
            sum += mv;
            ++valid;
        }
    }
    if (valid < 6) return UINT32_MAX;
    uint32_t raw_value = sum / valid;

    int8_t idx = findCalibrationIndex(pin);
    if (idx >= 0) {

        raw_value = (raw_value * adc_calibration_[idx]) / 100;
    }

    return raw_value;
}

int8_t HardwareInterface::findCalibrationIndex(uint8_t pin) const {
    for (uint8_t i = 0; i < ADC_CAL_PIN_COUNT; i++) {
        if (ADC_CAL_PINS[i] == pin) {
            return i;
        }
    }
    return -1;
}

void HardwareInterface::setADCCalibration(uint8_t pin, uint8_t coefficient) {

    if (coefficient < ADC_CAL_MIN_VALUE) coefficient = ADC_CAL_MIN_VALUE;

    int8_t idx = findCalibrationIndex(pin);
    if (idx < 0) {
        DBG.printf("HW: Warning - pin %u is not a calibratable ADC pin\n", pin);
        return;
    }

    adc_calibration_[idx] = coefficient;

    char key[16];
    snprintf(key, sizeof(key), "pin_%u", pin);
    adc_cal_preferences_.putUInt(key, coefficient);

    DBG.printf("HW: ADC cal pin %u -> %u (%.2fx) saved\n",
                   pin, coefficient, coefficient / 100.0f);
}

void HardwareInterface::handleAcokInterrupt(void*) {
    if (g_hardware_instance) g_hardware_instance->flag_acok_changed_ = true;
}

void HardwareInterface::handleProchotInterrupt(void*) {
    if (g_hardware_instance) {

        if (gpio_get_level(static_cast<gpio_num_t>(BQ24780S_PROCHOT_PIN)) == 0) {
            g_hardware_instance->prochot_low_latched_ = true;
        }
        g_hardware_instance->flag_prochot_alert_ = true;
    }
}

void HardwareInterface::handleTbstatInterrupt(void*) {
    if (g_hardware_instance) g_hardware_instance->flag_tbstat_changed_ = true;
}

void HardwareInterface::handleBmsAlertInterrupt(void*) {
    if (g_hardware_instance) g_hardware_instance->flag_bms_alert_ = true;
}

void HardwareInterface::handleButtonInterrupt(void*) {
    if (g_hardware_instance) g_hardware_instance->flag_button_pressed_ = true;
}

void HardwareInterface::processInterruptFlags() {
    if (flag_acok_changed_) {
        flag_acok_changed_ = false;
        bool state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_ACOK_PIN));
        last_acok_state_ = state;
        EventBus::getInstance().publish(EVT_HW_ACOK_CHANGED, &state);
    }

    if (flag_prochot_alert_) {
        flag_prochot_alert_ = false;
        bool state;
        if (prochot_low_latched_) {

            state = false;
            prochot_low_latched_ = false;
        } else {
            state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_PROCHOT_PIN));
        }
        last_prochot_state_ = state;
        EventBus::getInstance().publish(EVT_HW_PROCHOT_ALERT, &state);
    }

    if (flag_tbstat_changed_) {
        flag_tbstat_changed_ = false;
        bool state = gpio_get_level(static_cast<gpio_num_t>(BQ24780S_TBSTAT_PIN));
        last_tbstat_state_ = state;
        EventBus::getInstance().publish(EVT_HW_TBSTAT_CHANGED, &state);
    }

    if (flag_bms_alert_) {
        flag_bms_alert_ = false;
        EventBus::getInstance().publish(EVT_BMS_ALARM_INTERRUPT, nullptr);
    }

    if (flag_button_pressed_) {
        flag_button_pressed_ = false;
    }
}

void HardwareInterface::processButtonLogic() {
    unsigned long current_time = millis();
    bool button_pressed = !gpio_get_level(static_cast<gpio_num_t>(RESET_BUTTON_PIN));

    switch (button_state_) {
        case BTN_IDLE:
            if (button_pressed) {
                button_state_ = BTN_DEBOUNCING;
                button_press_start_time_ = current_time;
            }
            break;

        case BTN_DEBOUNCING:
            if (current_time - button_press_start_time_ >= 50) {
                button_state_ = button_pressed ? BTN_PRESSED : BTN_IDLE;
                if (button_pressed) button_press_start_time_ = current_time;
            }
            break;

        case BTN_PRESSED:
            if (!button_pressed) {
                unsigned long duration = current_time - button_press_start_time_;
                if (duration >= 3000) {
                    EventBus::getInstance().publish(EVT_BTN_LONG_PRESS, nullptr);
                    DBG.println("[BTN] Long press");
                } else if (duration >= 50) {
                    EventBus::getInstance().publish(EVT_BTN_SHORT_PRESS, nullptr);
                    DBG.println("[BTN] Short press");
                }
                button_state_ = BTN_WAITING_RELEASE;
            } else if (current_time - button_press_start_time_ >= 3000) {
                EventBus::getInstance().publish(EVT_BTN_LONG_PRESS, nullptr);
                DBG.println("[BTN] Long hold");
                button_state_ = BTN_WAITING_RELEASE;
            }
            break;

        case BTN_WAITING_RELEASE:
            if (!button_pressed) button_state_ = BTN_IDLE;
            break;
    }
}

float HardwareInterface::readBoardTemperature() {
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 1);
    esp_rom_delay_us(1000);
    float temp = readNTCTemperature(BOARD_TEMP_PIN, NTC_TEMP_TABLE_BOARD,
                                    sizeof(NTC_TEMP_TABLE_BOARD) / sizeof(NTC_TEMP_TABLE_BOARD[0]));
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 0);
    return temp;
}

float HardwareInterface::readEnvironmentTemperature() {
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 1);
    esp_rom_delay_us(1000);
    float temp = readNTCTemperature(ENVIRONMENT_TEMP_PIN, NTC_TEMP_TABLE_SYS,
                                    sizeof(NTC_TEMP_TABLE_SYS) / sizeof(NTC_TEMP_TABLE_SYS[0]));
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 0);
    return temp;
}

void HardwareInterface::readAllTemperatures(float& board_temp, float& env_temp) {
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 1);
    esp_rom_delay_us(1000);
    board_temp = readNTCTemperature(BOARD_TEMP_PIN, NTC_TEMP_TABLE_BOARD,
                                    sizeof(NTC_TEMP_TABLE_BOARD) / sizeof(NTC_TEMP_TABLE_BOARD[0]));
    env_temp = readNTCTemperature(ENVIRONMENT_TEMP_PIN, NTC_TEMP_TABLE_SYS,
                                  sizeof(NTC_TEMP_TABLE_SYS) / sizeof(NTC_TEMP_TABLE_SYS[0]));
    gpio_set_level(static_cast<gpio_num_t>(TEMP_POWER_PIN), 0);
}

void HardwareInterface::setLED(uint8_t pin, LED_Mode_t mode) {
    int8_t index = pinToIndex(pin);
    if (index >= 0) led_modes_[index] = mode;
}

uint8_t HardwareInterface::ledMode(uint8_t pin) {
    const auto index = pinToIndex(pin);
    return index < 0 ? 0xFF : led_modes_[index];
}

PowerIo::PwmStatus HardwareInterface::ledStatus(uint8_t pin) { return io_.pwmStatus(pin); }

bool HardwareInterface::rgbReady() const { return init_rgb_ && io_.stripReady(); }

unsigned HardwareInterface::pwmErrors() const { return io_.pwmErrors(); }

void HardwareInterface::setLEDBrightness(uint8_t brightness) {
    brightness = std::min(brightness, (uint8_t)100);
    led_brightness_ = Utils::applyGammaMapping(brightness, 80);

    DBG.printf("[HW] LED Brightness: %u%% -> %u\n", brightness, led_brightness_);
}

void HardwareInterface::setBuzzerVolume(uint8_t volume) {
    volume = std::min(volume, (uint8_t)100);
    buzzer_volume_ = Utils::applyGammaMapping(volume, 150);
    if (buzzer_mode_ != BUZZER_MODE_OFF && buzzer_enabled_) {
        io_.pwm(BUZZER_PIN, buzzer_volume_);
    }
    DBG.printf("[HW] Buzzer Volume: %u%% -> %u\n", volume, buzzer_volume_);
}

void HardwareInterface::setBuzzerEnabled(bool enabled) {
    buzzer_enabled_ = enabled;
    DBG.printf("HW: Buzzer %s\n", enabled ? "enabled" : "disabled");
    if (!enabled && buzzer_mode_ != BUZZER_MODE_OFF) {
        io_.pwm(BUZZER_PIN, 0);
        buzzer_mode_ = BUZZER_MODE_OFF;
    }
}

void HardwareInterface::setRGBLED(RGB_Mode_t mode, RGB_Color_t color) {
    if (!init_rgb_) return;
    rgb_mode_ = mode;
    rgb_color_ = color;
}

void HardwareInterface::setBuzzer(Buzzer_Mode_t mode) {
    if (!buzzer_enabled_ && mode != BUZZER_MODE_OFF) {
        return;
    }

    if (mode == BUZZER_MODE_OFF && buzzer_beep_on_ &&
        (buzzer_mode_ == BUZZER_MODE_BEEP_ONCE || buzzer_mode_ == BUZZER_MODE_BEEP_DOUBLE)) {
        return;
    }

    if (buzzer_mode_ == mode) {
        return;
    }

    buzzer_last_time_ = 0;
    buzzer_beep_count_ = 0;
    buzzer_beep_on_ = false;
    buzzer_state_ = false;
    buzzer_mode_ = mode;

    if (mode == BUZZER_MODE_CONTINUOUS) {
        io_.pwm(BUZZER_PIN, buzzer_volume_);
    } else if (mode == BUZZER_MODE_OFF) {
        io_.pwm(BUZZER_PIN, 0);
    } else {
        io_.pwm(BUZZER_PIN, 0);
    }
}

void HardwareInterface::updateLEDs() {
    unsigned long current_time = millis();
    for (uint8_t i = 0; i < LED_COUNT; i++) {
        updateLED(LED_PINS[i], led_modes_[i], current_time);
    }
}

void HardwareInterface::updateRGBLED() {
    if (!init_rgb_) return;
    static uint8_t breath_step = 0;
    static unsigned long last_blink_time = 0;
    static bool blink_state = false;
    static uint8_t rainbow_step = 0;

    switch (rgb_mode_) {
        case RGB_MODE_OFF:
            pixel_ = {};
            break;

        case RGB_MODE_ON:

            pixel_ = rgb_color_;
            break;

        case RGB_MODE_BREATHING: {
            uint8_t intensity = (sin(breath_step * 0.1f) + 1.0f) * 127.5f;

            pixel_ = {uint8_t((rgb_color_.r * intensity) >> 8),
                      uint8_t((rgb_color_.g * intensity) >> 8),
                      uint8_t((rgb_color_.b * intensity) >> 8)};
            breath_step++;
            break;
        }

        case RGB_MODE_BLINKING: {
            unsigned long current_time = millis();
            if (current_time - last_blink_time >= 500) {
                blink_state = !blink_state;
                if (blink_state) {

                    pixel_ = rgb_color_;
                } else {
                    pixel_ = {};
                }
                last_blink_time = current_time;
            }
            break;
        }

        case RGB_MODE_RAINBOW: {
            uint8_t r, g, b;
            if (rainbow_step < 85) {
                r = 255 - rainbow_step * 3;
                g = rainbow_step * 3;
                b = 0;
            } else if (rainbow_step < 170) {
                r = 0;
                g = 255 - (rainbow_step - 85) * 3;
                b = (rainbow_step - 85) * 3;
            } else {
                r = (rainbow_step - 170) * 3;
                g = 0;
                b = 255 - (rainbow_step - 170) * 3;
            }

            pixel_ = {r, g, b};
            rainbow_step++;
            break;
        }

        default:
            pixel_ = {};
            break;
    }
    io_.show(pixel_.r, pixel_.g, pixel_.b, led_brightness_);
}

void HardwareInterface::updateBuzzer() {
    unsigned long current_time = millis();

    switch(buzzer_mode_) {
        case BUZZER_MODE_OFF:
            io_.pwm(BUZZER_PIN, 0);
            break;

        case BUZZER_MODE_BEEP_ONCE:
            if (!buzzer_beep_on_) {
                buzzer_beep_on_ = true;
                buzzer_last_time_ = current_time;
                io_.pwm(BUZZER_PIN, buzzer_volume_);
            } else if (current_time - buzzer_last_time_ >= 200) {
                buzzer_mode_ = BUZZER_MODE_OFF;
                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_beep_count_ = 0;
            } else {
                io_.pwm(BUZZER_PIN, buzzer_volume_);
            }
            break;

        case BUZZER_MODE_BEEP_DOUBLE:

            if (buzzer_beep_count_ == 0) {
                io_.pwm(BUZZER_PIN, buzzer_volume_);
                buzzer_beep_on_ = true;
                buzzer_beep_count_ = 1;
                buzzer_last_time_ = current_time;
            } else if (buzzer_beep_on_ && current_time - buzzer_last_time_ >= 200) {
                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_last_time_ = current_time;
            } else if (!buzzer_beep_on_ && current_time - buzzer_last_time_ >= 400) {
                buzzer_beep_count_++;
                if (buzzer_beep_count_ > 2) {
                    io_.pwm(BUZZER_PIN, 0);
                    buzzer_mode_ = BUZZER_MODE_OFF;
                    buzzer_beep_count_ = 0;
                    buzzer_beep_on_ = false;
                } else {
                    io_.pwm(BUZZER_PIN, buzzer_volume_);
                    buzzer_beep_on_ = true;
                    buzzer_last_time_ = current_time;
                }
            }
            break;

        case BUZZER_MODE_BEEP_TRIPLE:
            if (buzzer_beep_count_ == 0) {
                io_.pwm(BUZZER_PIN, buzzer_volume_);
                buzzer_beep_on_ = true;
                buzzer_beep_count_ = 1;
                buzzer_last_time_ = current_time;
            } else if (buzzer_beep_on_ && current_time - buzzer_last_time_ >= 200) {
                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_last_time_ = current_time;
            } else if (!buzzer_beep_on_ && current_time - buzzer_last_time_ >= 400) {
                buzzer_beep_count_++;
                if (buzzer_beep_count_ > 3) {
                    io_.pwm(BUZZER_PIN, 0);
                    buzzer_mode_ = BUZZER_MODE_OFF;
                    buzzer_beep_count_ = 0;
                    buzzer_beep_on_ = false;
                } else {
                    io_.pwm(BUZZER_PIN, buzzer_volume_);
                    buzzer_beep_on_ = true;
                    buzzer_last_time_ = current_time;
                }
            }
            break;

        case BUZZER_MODE_CONTINUOUS:
            io_.pwm(BUZZER_PIN, buzzer_volume_);
            break;

        case BUZZER_MODE_ALARM:
            if (!buzzer_beep_on_ && current_time - buzzer_last_time_ >= 1500) {

                io_.pwm(BUZZER_PIN, buzzer_volume_);
                buzzer_beep_on_ = true;
                buzzer_last_time_ = current_time;
            } else if (buzzer_beep_on_ && current_time - buzzer_last_time_ >= 500) {

                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_last_time_ = current_time;
            }
            break;

        case BUZZER_MODE_SLOW_BEEP:
            if (!buzzer_beep_on_ && current_time - buzzer_last_time_ >= 2000) {

                io_.pwm(BUZZER_PIN, buzzer_volume_);
                buzzer_beep_on_ = true;
                buzzer_last_time_ = current_time;
            } else if (buzzer_beep_on_ && current_time - buzzer_last_time_ >= 400) {

                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_last_time_ = current_time;
            }
            break;

        case BUZZER_MODE_WARNING_BEEP:
            if (!buzzer_beep_on_ && current_time - buzzer_last_time_ >= 5000) {

                io_.pwm(BUZZER_PIN, buzzer_volume_);
                buzzer_beep_on_ = true;
                buzzer_last_time_ = current_time;
            } else if (buzzer_beep_on_ && current_time - buzzer_last_time_ >= 400) {

                io_.pwm(BUZZER_PIN, 0);
                buzzer_beep_on_ = false;
                buzzer_last_time_ = current_time;
            }
            break;
    }
}

void HardwareInterface::updateLED(uint8_t pin, LED_Mode_t mode, unsigned long current_time) {
    static unsigned long last_blink_times[LED_COUNT] = {0};
    static bool blink_states[LED_COUNT] = {false};
    static uint8_t pulse_steps[LED_COUNT] = {0};

    int8_t index = pinToIndex(pin);
    if (index < 0) return;

    uint32_t pwm_value = (uint32_t)led_brightness_ * 1023 / 255;

    switch(mode) {
        case LED_MODE_OFF:
            io_.pwm(pin, 0);
            blink_states[index] = false;
            break;

        case LED_MODE_ON:
            io_.pwm(pin, pwm_value);
            blink_states[index] = true;
            break;

        case LED_MODE_BLINK_SLOW:
            if (current_time - last_blink_times[index] >= 500) {
                blink_states[index] = !blink_states[index];
                io_.pwm(pin, blink_states[index] ? pwm_value : 0);
                last_blink_times[index] = current_time;
            }
            break;

        case LED_MODE_BLINK_FAST:
            if (current_time - last_blink_times[index] >= 100) {
                blink_states[index] = !blink_states[index];
                io_.pwm(pin, blink_states[index] ? pwm_value : 0);
                last_blink_times[index] = current_time;
            }
            break;

        case LED_MODE_PULSE: {
            uint8_t intensity = (sin(pulse_steps[index] * 0.1f) + 1.0f) * 127.5f;
            io_.pwm(pin, (intensity * led_brightness_) >> 8);
            pulse_steps[index]++;
            break;
        }
    }
}

int8_t HardwareInterface::pinToIndex(uint8_t pin) {
    for (uint8_t i = 0; i < LED_COUNT; i++) {
        if (LED_PINS[i] == pin) return i;
    }
    return -1;
}
