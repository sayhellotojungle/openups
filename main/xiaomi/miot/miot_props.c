#include "miot_props.h"
#include <string.h>

miot_prop_t *miot_props_find(miot_prop_t *tbl, size_t cnt, uint8_t siid, uint16_t piid)
{
    for (size_t i = 0; i < cnt; i++) {
        if (tbl[i].siid == siid && tbl[i].piid == piid) return &tbl[i];
    }
    return NULL;
}

size_t miot_props_encode(const miot_prop_t *p, uint8_t *out, size_t cap)
{
    if (cap < 6) return 0;
    uint8_t v[4], vlen;
    if (p->type == MIOT_TYPE_FLOAT && p->size == 4) {
        memcpy(v, p->ptr, 4);
        vlen = 4;
    } else {

        int32_t iv = 0;
        if (p->size == 1) {
            uint8_t u8 = 0;
            memcpy(&u8, p->ptr, sizeof(u8));
            iv = (int32_t)u8;
        } else if (p->size == 2) {
            uint16_t u16 = 0;
            memcpy(&u16, p->ptr, sizeof(u16));
            iv = (int32_t)u16;
        } else {
            memcpy(&iv, p->ptr, sizeof(iv));
        }

        switch (p->type) {
        case MIOT_TYPE_BOOL:  v[0] = iv ? 1 : 0; vlen = 1; break;
        case MIOT_TYPE_U8:
        case MIOT_TYPE_I8:    v[0] = (uint8_t)iv; vlen = 1; break;
        case MIOT_TYPE_U16:
        case MIOT_TYPE_I16:   v[0] = (uint8_t)iv; v[1] = (uint8_t)(iv >> 8); vlen = 2; break;
        case MIOT_TYPE_U32:
        case MIOT_TYPE_I32:   memcpy(v, &iv, 4); vlen = 4; break;
        case MIOT_TYPE_FLOAT: { float f = (float)iv; memcpy(v, &f, 4); vlen = 4; } break;
        default: return 0;
        }
    }
    uint16_t tl = (uint16_t)((p->type << 12) | vlen);
    out[0] = (uint8_t)(tl & 0xFF);
    out[1] = (uint8_t)(tl >> 8);
    memcpy(out + 2, v, vlen);
    return 2 + (size_t)vlen;
}

bool miot_props_apply(miot_prop_t *p, uint8_t vtype, const uint8_t *v, uint8_t vlen)
{
    if (p->rw != MIOT_PROP_RW) return false;

    if (p->type == MIOT_TYPE_FLOAT && p->size == 4) {
        float fv;
        if (vtype == MIOT_TYPE_FLOAT && vlen >= 4) {
            memcpy(&fv, v, 4);
        } else if (vlen == 1) {
            fv = (float)v[0];
        } else if (vlen == 2) {
            fv = (float)(int16_t)(uint16_t)(v[0] | (v[1] << 8));
        } else if (vlen >= 4) {
            int32_t iv = (int32_t)((uint32_t)v[0] | ((uint32_t)v[1] << 8) |
                                   ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
            fv = (float)iv;
        } else {
            return false;
        }
        if (p->max > p->min) {
            if (fv < (float)p->min) fv = (float)p->min;
            if (fv > (float)p->max) fv = (float)p->max;
        }
        memcpy(p->ptr, &fv, sizeof(fv));
        if (p->on_set) p->on_set(p);
        return true;
    }

    int32_t iv;
    if (vtype == MIOT_TYPE_FLOAT && vlen >= 4) {
        float f; memcpy(&f, v, 4); iv = (int32_t)f;
    } else if (vlen == 1) {
        iv = v[0];
    } else if (vlen == 2) {
        iv = (int16_t)(uint16_t)(v[0] | (v[1] << 8));
    } else if (vlen >= 4) {
        iv = (int32_t)((uint32_t)v[0] | ((uint32_t)v[1] << 8) |
                       ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24));
    } else {
        return false;
    }
    if (p->max > p->min) {
        if (iv < p->min) iv = p->min;
        if (iv > p->max) iv = p->max;
    }
    if (p->type == MIOT_TYPE_BOOL) iv = iv ? 1 : 0;

    if (p->size == 1) {
        uint8_t u8 = (uint8_t)iv;
        memcpy(p->ptr, &u8, sizeof(u8));
    } else if (p->size == 2) {
        uint16_t u16 = (uint16_t)iv;
        memcpy(p->ptr, &u16, sizeof(u16));
    } else {
        memcpy(p->ptr, &iv, sizeof(iv));
    }

    if (p->on_set) p->on_set(p);
    return true;
}
