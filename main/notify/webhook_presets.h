#pragma once

#include <stdint.h>
#include "webhook_types.h"
#include "i18n.h"

#define WH_PRESET_FLAG_RESOLVE_VOLTAGE 0x01

enum WebhookPresetId : uint8_t {
    WH_P_SOC_LOW = 0,
    WH_P_SOC_CRIT,
    WH_P_SOH_LOW,
    WH_P_SOH_CRIT,
    WH_P_TEMP_HIGH,
    WH_P_TEMP_CRIT,
    WH_P_TEMP_LOW,
    WH_P_TEMP_LOW_CRIT,
    WH_P_BOARD_HIGH,
    WH_P_BOARD_CRIT,
    WH_P_DISCHG_HIGH,
    WH_P_DISCHG_CRIT,
    WH_P_CHG_HIGH,
    WH_P_CHG_CRIT,
    WH_P_IN_LOW,
    WH_P_IN_LOW_CRIT,
    WH_P_IN_HIGH,
    WH_P_IN_HIGH_CRIT,
    WH_P_OV,
    WH_P_OV_CRIT,
    WH_P_UV,
    WH_P_UV_CRIT,
    WH_P_AC_OFF,
    WH_P_AC_ON,
    WH_P_BMS_FAULT,
    WH_P_PWR_FAULT,
    WH_P_EMERGENCY,
    WH_P_SYS_CRIT,
    WH_P_SYS_WARN,
    WH_P_PMODE,
    WH_P_CHARGER,
    WH_P_BALANCE,
    WH_P_COUNT
};

typedef struct {
    uint8_t  id;
    uint8_t  trigger_type;
    uint8_t  source;
    uint8_t  compare_op;
    float    threshold;
    uint8_t  alert_level;
    uint16_t title_id;
    const char* dedup_key;
    uint8_t  flags;
} WebhookPreset_t;

uint8_t getWebhookPresetCount(void);
const WebhookPreset_t* getWebhookPreset(uint8_t id);

float resolvePresetThreshold(const WebhookPreset_t* p, uint8_t cell_count, uint8_t chemistry);

void applyPreset(WebhookTrigger_t& trig, uint8_t presetId, uint8_t cellCount, uint8_t chemistry);
