#include "miot_beacon.h"
#include "miot_crypto.h"
#include <string.h>

size_t miot_beacon_obj_u8(uint8_t *p, uint16_t obj_id, uint8_t v)
{
    p[0] = (uint8_t)(obj_id & 0xFF); p[1] = (uint8_t)(obj_id >> 8);
    p[2] = 1; p[3] = v;
    return 4;
}

size_t miot_beacon_obj_u16(uint8_t *p, uint16_t obj_id, uint16_t v)
{
    p[0] = (uint8_t)(obj_id & 0xFF); p[1] = (uint8_t)(obj_id >> 8);
    p[2] = 2;
    p[3] = (uint8_t)(v & 0xFF); p[4] = (uint8_t)(v >> 8);
    return 5;
}

size_t miot_beacon_obj_u24(uint8_t *p, uint16_t obj_id, uint32_t v)
{
    p[0] = (uint8_t)(obj_id & 0xFF); p[1] = (uint8_t)(obj_id >> 8);
    p[2] = 3;
    p[3] = (uint8_t)(v & 0xFF);
    p[4] = (uint8_t)((v >> 8) & 0xFF);
    p[5] = (uint8_t)((v >> 16) & 0xFF);
    return 6;
}

size_t miot_beacon_obj_i16(uint8_t *p, uint16_t obj_id, int16_t v)
{
    return miot_beacon_obj_u16(p, obj_id, (uint16_t)v);
}

size_t miot_beacon_obj_u32(uint8_t *p, uint16_t obj_id, uint32_t v)
{
    p[0] = (uint8_t)(obj_id & 0xFF); p[1] = (uint8_t)(obj_id >> 8);
    p[2] = 4;
    p[3] = (uint8_t)(v & 0xFF);         p[4] = (uint8_t)((v >> 8) & 0xFF);
    p[5] = (uint8_t)((v >> 16) & 0xFF); p[6] = (uint8_t)((v >> 24) & 0xFF);
    return 7;
}

size_t miot_beacon_obj_f32(uint8_t *p, uint16_t obj_id, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return miot_beacon_obj_u32(p, obj_id, bits);
}

size_t miot_beacon_obj_bytes(uint8_t *p, uint16_t obj_id, const uint8_t *v, size_t len)
{
    p[0] = (uint8_t)(obj_id & 0xFF); p[1] = (uint8_t)(obj_id >> 8);
    p[2] = (uint8_t)len;
    memcpy(p + 3, v, len);
    return 3 + len;
}

int miot_beacon_frame_hello(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                            uint8_t bond_ability, uint8_t *out, size_t cap)
{
    if (cap < 16) return -3;

    out[0] = 0x70;

    out[1] = 0x28;
    out[2] = (uint8_t)(cfg->pid & 0xFF);
    out[3] = (uint8_t)(cfg->pid >> 8);
    out[4] = (uint8_t)(frame_cnt & 0xFF);
    memcpy(out + 5, cfg->mac_air, 6);
    out[11] = (uint8_t)(0x01 | ((bond_ability & 0x03) << 3));

    out[12] = 0x11;
    out[13] = 0x10;
    out[14] = 0x01;
    out[15] = 0x00;
    return 16;
}

int miot_beacon_frame_v5(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                         const uint8_t *objs, size_t objs_len,
                         uint8_t *out, size_t cap)
{
    if (objs_len > 13) return -2;
    const size_t total = 12 + objs_len + 3 + 4;
    if (cap < total) return -3;

    uint8_t nonce[12];
    memcpy(nonce, cfg->mac_air, 6);
    nonce[6] = (uint8_t)(cfg->pid & 0xFF);
    nonce[7] = (uint8_t)(cfg->pid >> 8);
    nonce[8]  = (uint8_t)(frame_cnt & 0xFF);
    nonce[9]  = (uint8_t)((frame_cnt >> 8) & 0xFF);
    nonce[10] = (uint8_t)((frame_cnt >> 16) & 0xFF);
    nonce[11] = (uint8_t)((frame_cnt >> 24) & 0xFF);

    int n = 0;
    out[n++] = 0x58;
    out[n++] = 0x59;
    out[n++] = nonce[6];
    out[n++] = nonce[7];
    out[n++] = nonce[8];
    memcpy(out + n, cfg->mac_air, 6);
    n += 6;

    uint8_t aad = 0x11;
    uint8_t tmp[13 + 4];
    if (objs_len > sizeof(tmp) - 4) return -2;
    if (miot_ccm_encrypt(cfg->beacon_key, nonce, &aad, 1,
                         objs, objs_len, tmp) != 0)
        return -1;
    memcpy(out + n, tmp, objs_len);
    n += (int)objs_len;

    out[n++] = nonce[9];
    out[n++] = nonce[10];
    out[n++] = nonce[11];
    memcpy(out + n, tmp + objs_len, 4);
    n += 4;
    return n;
}

int miot_beacon_frame_v5_nomac(const miot_beacon_cfg_t *cfg, uint32_t frame_cnt,
                               const uint8_t *objs, size_t objs_len,
                               uint8_t *out, size_t cap)
{
    if (objs_len > 7) return -2;
    const size_t total = 6 + objs_len + 3 + 4;
    if (cap < total) return -3;

    uint8_t nonce[12];
    memcpy(nonce, cfg->mac_air, 6);
    nonce[6] = (uint8_t)(cfg->pid & 0xFF);
    nonce[7] = (uint8_t)(cfg->pid >> 8);
    nonce[8]  = (uint8_t)(frame_cnt & 0xFF);
    nonce[9]  = (uint8_t)((frame_cnt >> 8) & 0xFF);
    nonce[10] = (uint8_t)((frame_cnt >> 16) & 0xFF);
    nonce[11] = (uint8_t)((frame_cnt >> 24) & 0xFF);

    int n = 0;
    out[n++] = 0x48;
    out[n++] = 0x59;
    out[n++] = nonce[6];
    out[n++] = nonce[7];
    out[n++] = nonce[8];

    uint8_t aad = 0x11;
    uint8_t tmp[7 + 4];
    if (miot_ccm_encrypt(cfg->beacon_key, nonce, &aad, 1,
                         objs, objs_len, tmp) != 0)
        return -1;
    memcpy(out + n, tmp, objs_len);
    n += (int)objs_len;

    out[n++] = nonce[9];
    out[n++] = nonce[10];
    out[n++] = nonce[11];
    memcpy(out + n, tmp + objs_len, 4);
    n += 4;
    return n;
}

int miot_beacon_frame_unbound(uint16_t pid, const uint8_t mac_air[6],
                              uint8_t fc0, uint8_t fc1, uint8_t capability,
                              uint8_t frame_cnt, uint8_t *out, size_t cap)
{
    if (cap < 12) return -3;
    out[0] = fc0;
    out[1] = fc1;
    out[2] = (uint8_t)(pid & 0xFF);
    out[3] = (uint8_t)(pid >> 8);
    out[4] = frame_cnt;
    memcpy(out + 5, mac_air, 6);
    out[11] = capability;
    return 12;
}

static const miot_adv_form_t PROBE_FORMS[] = {
    { 0x30, 0x58, 0x10, "v5 authMode=2 cap=10 (std baseline)" },
    { 0x30, 0x48, 0x10, "v4 authMode=2 cap=10 (legacy beacon)" },
    { 0x30, 0x54, 0x10, "v5 authMode=1 cap=10" },
    { 0x30, 0x50, 0x10, "v5 authMode=0 cap=10" },
    { 0x30, 0x5C, 0x10, "v5 authMode=3 cap=10" },
    { 0x30, 0x58, 0x08, "v5 authMode=2 cap=08 (BondAbility=1)" },
    { 0x30, 0x58, 0x00, "v5 authMode=2 cap=00" },
};

const miot_adv_form_t *miot_adv_probe_forms(size_t *count)
{
    if (count)
        *count = sizeof(PROBE_FORMS) / sizeof(PROBE_FORMS[0]);
    return PROBE_FORMS;
}

int miot_adv_parse(const uint8_t *sd, size_t len, miot_adv_info_t *out)
{
    if (len < 4) return -1;
    memset(out, 0, sizeof(*out));

    uint16_t frctrl = (uint16_t)(sd[0] | (sd[1] << 8));
    out->frctrl     = frctrl;
    out->version    = (uint8_t)(frctrl >> 12);
    out->encrypted  = (uint8_t)((frctrl >> 3) & 1);
    out->mac_include= (uint8_t)((frctrl >> 4) & 1);
    out->cap_include= (uint8_t)((frctrl >> 5) & 1);
    out->mesh       = (uint8_t)((frctrl >> 7) & 1);
    out->registered = (uint8_t)((frctrl >> 8) & 1);
    out->auth_mode  = (uint8_t)((frctrl >> 10) & 3);
    out->pid        = (uint16_t)(sd[2] | (sd[3] << 8));

    size_t off = 4;
    if (len < 5) return -2;
    out->frame_cnt = sd[off++];

    if (out->mac_include) {
        if (len < off + 6) return -3;
        out->mac = sd + off;
        off += 6;
    }
    if (out->cap_include) {
        if (len < off + 1) return -3;
        out->capability = sd + off;
        off += 1;
    }
    out->objs = sd + off;
    out->objs_len = len - off;
    return 0;
}
