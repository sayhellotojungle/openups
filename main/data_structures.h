#ifndef DATA_STRUCTURES_H
#define DATA_STRUCTURES_H

#include <stdint.h>
#include <stdbool.h>

extern char FIRMWARE_ID_TAG[];

#define OVERALL_STATUS_NORMAL    0
#define OVERALL_STATUS_WARNING   1
#define OVERALL_STATUS_FAULT     2

#define POWER_MODE_AC        0
#define POWER_MODE_BATTERY   1
#define POWER_MODE_HYBRID    2
#define POWER_MODE_CHARGING  3

typedef enum {
    BMS_FAULT_NONE = 0,
    BMS_FAULT_OVER_VOLTAGE,
    BMS_FAULT_UNDER_VOLTAGE,
    BMS_FAULT_OVER_CURRENT,
    BMS_FAULT_SHORT_CIRCUIT,
    BMS_FAULT_OVER_TEMP,
    BMS_FAULT_CHIP_ERROR,
    BMS_FAULT_PASSIVE_SHUTDOWN,
} BMS_Fault_t;

typedef enum {
    POWER_FAULT_NONE = 0,
    POWER_FAULT_CHIP_ERROR,
    POWER_FAULT_OVER_CURRENT,
    POWER_FAULT_OVER_TEMPERATURE,
    POWER_FAULT_INPUT_OVERVOLTAGE,
    POWER_FAULT_INPUT_UNDERVOLTAGE,
    POWER_FAULT_BATTERY_OVERVOLTAGE,
    POWER_FAULT_BATTERY_UNDERVOLTAGE,
    POWER_FAULT_SHORT_CIRCUIT,
    POWER_FAULT_CHARGE_TIMEOUT,
    POWER_FAULT_I2C_COMMUNICATION
} Power_Fault_Type_t;

typedef struct {

    float soc;
    float soh;
    uint16_t voltage;
    int16_t current;
    float temperature;

    uint16_t cell_voltages[5];
    uint16_t cell_voltage_min;
    uint16_t cell_voltage_max;
    uint16_t cell_voltage_avg;

    uint32_t cycle_count;
    uint32_t capacity_full;
    uint32_t capacity_remaining;
    bool balancing_active;
    uint8_t balance_mask;
    float temporary_soh;

    uint16_t balancing_events_total;
    uint16_t cell_balancing_count[5];

    BMS_Fault_t fault_type;
    bool is_connected;
    uint8_t bms_mode;

    float cell_internal_resistance[5];
    uint8_t ir_sample_count;

    uint8_t bq76920_registers[12];

    uint32_t last_update_time;
    uint8_t chemistry;
    bool soc_provisional;
    float soc_error_est;
} BMS_State;

typedef struct {

    uint16_t input_voltage;
    uint16_t input_current;
    bool ac_present;

    uint32_t output_power;

    uint16_t battery_voltage;
    uint16_t battery_current;
    bool charger_enabled;

    bool hybrid_mode;

    Power_Fault_Type_t fault_type;

    bool bq24780s_connected;
    uint8_t bq24780s_status;
    bool prochot_status;
    bool tbstat_status;
    uint8_t chip_variant;

    uint16_t bq24780s_registers[12];

    uint32_t last_update_time;
} Power_State;

typedef struct {

    uint32_t uptime;
    uint32_t current_time;

    bool wifi_connected;
    char wifi_ssid[32];
    int8_t wifi_rssi;
    uint8_t wifi_status;

    float board_temperature;
    float environment_temperature;
    uint8_t led_brightness;
    bool buzzer_enabled;
    uint8_t buzzer_volume;

    char firmware_version[16];
    char hardware_version[16];

    uint32_t last_update_time;

    float board_temperature_sht;
    float board_humidity;
} System_Info;

#define SYSTEM_TIPS_MAX     5
#define SYSTEM_TIP_MAX_LEN  96

typedef struct {
    uint32_t timestamp;
    char message[SYSTEM_TIP_MAX_LEN];
} System_Tip;

typedef struct __attribute__((packed)) {
    uint32_t timestamp;
    uint16_t voltage_mV;
    int16_t  current_mA;
    uint8_t  soc_pct;
    int8_t   temperature;
    uint16_t cell_mv[5];
    int32_t  cc_raw;
} RawSample;

typedef struct __attribute__((packed)) {
    uint32_t timestamp_before;
    uint32_t timestamp_after;
    int16_t  current_before;
    int16_t  current_after;
    uint16_t voltage_before;
    uint16_t voltage_after;
    uint16_t cell_before[5];
    uint16_t cell_after[5];
} BurstSample;

typedef struct {
    BMS_State bms;
    Power_State power;
    System_Info system;

    uint8_t overall_status;
    bool emergency_shutdown;
    uint32_t timestamp;

    uint8_t power_mode;

    bool over_current_protection;
    bool over_temp_protection;
    bool short_circuit_protection;

    System_Tip tips[SYSTEM_TIPS_MAX];
    uint8_t tip_count;
    uint8_t tip_index;

    float    self_consumption_mA;
    uint8_t  sc_segment_count;
    uint8_t  sc_total_segments;
    uint32_t sc_last_update;
    uint32_t sc_last_check;
} System_Global_State;

struct Configuration {
    char identifier[5];
    char wifi_ssid[50];
    char wifi_pass[50];

    bool use_static_ip;
    char static_ip[16];
    char static_gateway[16];
    char static_subnet[16];
    char static_dns[16];

    char ntp_server[50];

    uint8_t led_brightness;
    uint8_t buzzer_volume;
    bool buzzer_enabled;
    bool hid_enabled;
    uint8_t hid_report_mode;

    char mqtt_broker[64];
    uint16_t mqtt_port;
    char mqtt_username[64];
    char mqtt_password[64];

    bool xiaomi_sensor_enabled;
};

#endif
