#pragma once

#include <stdint.h>

typedef enum : uint8_t {
    WH_TRIGGER_VALUE = 0,
    WH_TRIGGER_STATE,
} WebhookTriggerType_t;

typedef enum : uint8_t {
    WH_VALUE_TEMPERATURE = 0,
    WH_VALUE_CURRENT,
    WH_VALUE_VOLTAGE,
    WH_VALUE_SOC,
    WH_VALUE_SOH,
    WH_VALUE_INPUT_VOLTAGE,
    WH_VALUE_BOARD_TEMP,
    WH_VALUE_SOURCE_MAX
} WebhookValueSource_t;

typedef enum : uint8_t {
    WH_STATE_AC_POWER = 0,
    WH_STATE_CHARGER,
    WH_STATE_BMS_FAULT,
    WH_STATE_POWER_FAULT,
    WH_STATE_FSM_STATE,
    WH_STATE_POWER_MODE,
    WH_STATE_EMERGENCY,
    WH_STATE_BALANCING,
    WH_STATE_SOURCE_MAX
} WebhookStateSource_t;

typedef enum : uint8_t {
    WH_CMP_GT = 0,
    WH_CMP_LT,
    WH_CMP_EQ,
    WH_CMP_CHANGE,
    WH_CMP_NE,
} WebhookCompareOp_t;

typedef enum : uint8_t {
    WH_LEVEL_INFO = 0,
    WH_LEVEL_WARNING,
    WH_LEVEL_CRITICAL,
} WebhookAlertLevel_t;

typedef enum : uint8_t {
    WH_METHOD_POST = 0,
    WH_METHOD_GET,
} WebhookMethod_t;

#define WH_MAX_ENDPOINTS        5
#define WH_MAX_TRIGGERS         3
#define WH_QUEUE_SIZE           8
#define WH_TASK_STACK_SIZE      12288
#define WH_TASK_PRIORITY        3
#define WH_DEFAULT_COOLDOWN     60000
#define WH_HTTP_TIMEOUT         10000
#define WH_MAX_RETRIES          3
#define WH_RESEND_BACKOFF_MS    5000
#define WH_JSON_DOC_SIZE        8192

#define WH_HYSTERESIS_TEMP      2.0f
#define WH_HYSTERESIS_MV        50
#define WH_HYSTERESIS_MA        100
#define WH_HYSTERESIS_PCT       2.0f

#define WH_NAME_MAX_LEN         32
#define WH_URL_MAX_LEN          80
#define WH_TOKEN_MAX_LEN        48
#define WH_KEY_MAX_LEN          40
#define WH_TITLE_MAX_LEN        48
#define WH_DESC_MAX_LEN         64
#define WH_TEMPLATE_MAX_LEN     96
#define WH_HEADER_MAX_LEN       40

#define WH_CONFIG_VERSION       1

typedef struct __attribute__((packed)) {
    uint8_t trigger_type;
    uint8_t source;
    uint8_t compare_op;
    uint8_t reserved;
    float threshold;
} WebhookCondition_t;

typedef struct __attribute__((packed)) {
    bool enabled;
    uint8_t alert_level;
    WebhookCondition_t condition;
    char dedup_key[WH_KEY_MAX_LEN];
    char title[WH_TITLE_MAX_LEN];
    char description[WH_DESC_MAX_LEN];
    bool fired;
    uint8_t reserved[2];
} WebhookTrigger_t;

typedef struct __attribute__((packed)) {
    bool enabled;
    bool verify_tls;
    uint8_t method;
    char name[WH_NAME_MAX_LEN];
    char url[WH_URL_MAX_LEN];
    char auth_token[WH_TOKEN_MAX_LEN];
    char device_key[WH_KEY_MAX_LEN];
    char auth_header[WH_HEADER_MAX_LEN];
    uint32_t cooldown_ms;
    char message_template[WH_TEMPLATE_MAX_LEN];
    uint8_t trigger_count;
    WebhookTrigger_t triggers[WH_MAX_TRIGGERS];
} WebhookEndpoint_t;

typedef struct __attribute__((packed)) {
    uint16_t config_version;
    bool global_enabled;
    uint8_t endpoint_count;
    WebhookEndpoint_t endpoints[WH_MAX_ENDPOINTS];
} WebhookConfig_t;

typedef struct {
    uint8_t endpoint_index;
    uint8_t trigger_index;
    uint8_t action;
    uint8_t alert_level;
    uint32_t generation;
    uint32_t timestamp;
    char dedup_key[WH_KEY_MAX_LEN];
    char title[WH_TITLE_MAX_LEN];
    char message[WH_DESC_MAX_LEN];
} WebhookQueueItem_t;

typedef struct {
    float soc;
    float soh;
    float temperature;
    int16_t current;
    uint16_t voltage;
    bool ac_present;
} WebhookTelemetry_t;

typedef struct {
    uint32_t total_sent;
    uint32_t total_failed;
    uint32_t total_resolved;
    uint32_t last_sent_ms;
    uint32_t last_trigger_ms;
    bool last_success;
} WebhookEndpointStats_t;
