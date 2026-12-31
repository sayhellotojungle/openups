#ifndef MIOT_BEACON_H
#define MIOT_BEACON_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MB_OBJ_EV_CONNECT     0x0001
#define MB_OBJ_EV_NEAR        0x0003
#define MB_OBJ_MOTION_LIGHT   0x000F
#define MB_OBJ_BUTTON         0x1001
#define MB_OBJ_TEMP_I16       0x1004
#define MB_OBJ_HUM_U16        0x1006
#define MB_OBJ_BATTERY        0x100A
#define MB_OBJ_HCHO_U16       0x1010
#define MB_OBJ_SWITCH         0x1012
#define MB_OBJ_MARGIN         0x1013
#define MB_OBJ_LEAK           0x1014
#define MB_OBJ_NO_MOTION      0x1017
#define MB_OBJ_LIGHT          0x1018
#define MB_OBJ_DOOR           0x1019
#define MB_OBJ_TEMP_F32       0x4C01
#define MB_OBJ_HUM_U8         0x4C02
#define MB_OBJ_BATT_U8_48     0x4803

#define MB_OBJ_BATT_U8_50     0x5003

#define MB_OBJ_TEMP_F32_5C    0x5C01
#define MB_OBJ_HUM_U8_5C      0x5C02
#define MB_OBJ_CO2_U16        0x601D

#define MB_OBJ_BTN_CLICK      0x4E0C
#define MB_OBJ_BTN_DOUBLE     0x4E0D
#define MB_OBJ_BTN_HOLD       0x4E0E

#define MB_OBJ_ILLUM_U24      0x1007
#define MB_OBJ_SOIL_MOIST_U8  0x1008
#define MB_OBJ_SOIL_EC_U16    0x1009

typedef struct miot_beacon_cfg {
    uint16_t pid;
    uint8_t  mac_air[6];
    uint8_t  beacon_key[16];
} miot_beacon_cfg_t;

size_t miot_beacon_obj_u8(uint8_t *p, uint16_t obj_id, uint8_t v);
size_t miot_beacon_obj_u16(uint8_t *p, uint16_t obj_id, uint16_t v);

size_t miot_beacon_obj_u24(uint8_t *p, uint16_t obj_id, uint32_t v);
size_t miot_beacon_obj_i16(uint8_t *p, uint16_t obj_id, int16_t v);
size_t miot_beacon_obj_u32(uint8_t *p, uint16_t obj_id, uint32_t v);
size_t miot_beacon_obj_f32(uint8_t *p, uint16_t obj_id, float v);
size_t miot_beacon_obj_bytes(uint8_t *p, uint16_t obj_id, const uint8_t *v, size_t len);

int miot_beacon_frame_v5(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                         const uint8_t *objs, size_t objs_len,
                         uint8_t *out, size_t cap);

int miot_beacon_frame_v5_nomac(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                               const uint8_t *objs, size_t objs_len,
                               uint8_t *out, size_t cap);

int miot_beacon_frame_unbound(uint16_t pid, const uint8_t mac_air[6],
                              uint8_t fc0, uint8_t fc1, uint8_t capability,
                              uint8_t frame_cnt, uint8_t *out, size_t cap);

typedef struct miot_adv_form {
    uint8_t       fc0;
    uint8_t       fc1;
    uint8_t       capability;
    const char   *desc;
} miot_adv_form_t;

const miot_adv_form_t *miot_adv_probe_forms(size_t *count);

typedef struct miot_adv_info {
    uint16_t       frctrl;
    uint8_t        version;
    uint8_t        encrypted;
    uint8_t        mac_include;
    uint8_t        cap_include;
    uint8_t        mesh;
    uint8_t        registered;
    uint8_t        auth_mode;
    uint16_t       pid;
    uint8_t        frame_cnt;
    const uint8_t *mac;
    const uint8_t *capability;
    const uint8_t *objs;
    size_t         objs_len;
} miot_adv_info_t;

int miot_adv_parse(const uint8_t *sd, size_t len, miot_adv_info_t *out);

int miot_beacon_frame_hello(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                            uint8_t bond_ability, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
