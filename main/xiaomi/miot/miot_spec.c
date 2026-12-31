#include "miot_spec.h"
#include <string.h>

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static size_t hdr_begin(uint8_t *out, uint16_t tid, uint8_t op)
{
    out[0] = 0; out[1] = 0;
    put16(out + 2, tid);
    out[4] = op;
    return 5;
}

static void hdr_finish(uint8_t *out, size_t n)
{
    uint16_t v = (uint16_t)((MIOT_SPEC_VER << 12) | (n & 0x0FFF));
    put16(out, v);
}

size_t miot_spec_encode_value(const miot_spec_value_t *v, uint8_t *out, size_t cap)
{
    uint8_t buf[8];
    uint8_t vlen = 0;

    switch (v->type) {
    case MIOT_TYPE_BOOL:
        buf[0] = v->val.u8 ? 1 : 0; vlen = 1; break;
    case MIOT_TYPE_U8:
    case MIOT_TYPE_I8:
        buf[0] = v->val.u8; vlen = 1; break;
    case MIOT_TYPE_U16:
    case MIOT_TYPE_I16:
        put16(buf, v->val.u16); vlen = 2; break;
    case MIOT_TYPE_U32:
    case MIOT_TYPE_I32:
        memcpy(buf, &v->val.u32, 4); vlen = 4; break;
    case MIOT_TYPE_FLOAT:
        memcpy(buf, &v->val.f, 4); vlen = 4; break;
    case MIOT_TYPE_STRING: {
        size_t sl = strlen(v->val.str);
        if (sl > MIOT_SPEC_MAX_STR) sl = MIOT_SPEC_MAX_STR;
        if (2 + sl > cap) return 0;
        put16(out, (uint16_t)((v->type << 12) | sl));
        memcpy(out + 2, v->val.str, sl);
        return 2 + (size_t)sl;
    }
    default:
        return 0;
    }
    if (2 + (size_t)vlen > cap) return 0;
    put16(out, (uint16_t)((v->type << 12) | vlen));
    memcpy(out + 2, buf, vlen);
    return 2 + (size_t)vlen;
}

int miot_spec_build_set_reply(uint16_t tid, const miot_spec_value_t *res, size_t count,
                              uint8_t *out, size_t cap)
{
    if (count > MIOT_SPEC_MAX_ARGS || cap < 6 + count * 5) return -1;
    size_t n = hdr_begin(out, tid, MIOT_OP_SET_REPLY);
    out[n++] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) {
        out[n++] = res[i].siid;
        put16(out + n, res[i].piid); n += 2;
        put16(out + n, res[i].result); n += 2;
    }
    hdr_finish(out, n);
    return (int)n;
}

int miot_spec_build_get_reply(uint16_t tid, const miot_spec_value_t *vals, size_t count,
                              uint8_t *out, size_t cap)
{
    if (count > MIOT_SPEC_MAX_ARGS || cap < 6 + count * 15) return -1;
    size_t n = hdr_begin(out, tid, MIOT_OP_GET_REPLY);
    out[n++] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) {
        uint8_t enc[MIOT_SPEC_MAX_STR + 2];
        size_t en;
        if (vals[i].result != 0) {
            en = 0;
        } else {
            en = miot_spec_encode_value(&vals[i], enc, sizeof(enc));
            if (en == 0) return -2;
        }
        if (n + 5 + en > cap) return -3;
        out[n++] = vals[i].siid;
        put16(out + n, vals[i].piid); n += 2;
        put16(out + n, vals[i].result); n += 2;
        if (en) { memcpy(out + n, enc, en); n += en; }
    }
    hdr_finish(out, n);
    return (int)n;
}

int miot_spec_build_props_changed(uint16_t tid, const miot_spec_value_t *props, size_t count,
                                  uint8_t *out, size_t cap)
{
    if (count > MIOT_SPEC_MAX_ARGS || cap < 6 + count * 15) return -1;
    size_t n = hdr_begin(out, tid, MIOT_OP_PROP_CHANGED);
    out[n++] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) {
        uint8_t enc[MIOT_SPEC_MAX_STR + 2];
        size_t en = miot_spec_encode_value(&props[i], enc, sizeof(enc));
        if (en == 0) return -2;
        if (n + 3 + en > cap) return -3;
        out[n++] = props[i].siid;
        put16(out + n, props[i].piid); n += 2;
        memcpy(out + n, enc, en); n += en;
    }
    hdr_finish(out, n);
    return (int)n;
}

int miot_spec_build_action_reply(uint16_t tid, uint16_t resp_code,
                                 uint8_t *out, size_t cap)
{
    return miot_spec_build_action_reply_ex(tid, resp_code, NULL, 0, out, cap);
}

int miot_spec_build_action_reply_ex(uint16_t tid, uint16_t resp_code,
                                    const miot_spec_value_t *outs, size_t count,
                                    uint8_t *out, size_t cap)
{
    if (cap < 9) return -1;
    if (count > MIOT_SPEC_MAX_ARGS) return -2;
    size_t n = hdr_begin(out, tid, MIOT_OP_ACTION_REPLY);
    put16(out + n, resp_code); n += 2;
    out[n++] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) {
        uint8_t enc[MIOT_SPEC_MAX_STR + 2];
        size_t en = miot_spec_encode_value(&outs[i], enc, sizeof(enc));
        if (en == 0) return -3;
        if (n + 2 + en > cap) return -3;
        out[n++] = (uint8_t)(outs[i].piid & 0xFF);
        memcpy(out + n, enc, en); n += en;
    }
    hdr_finish(out, n);
    return (int)n;
}

int miot_spec_build_event(uint16_t tid, uint8_t siid, uint16_t eiid,
                          const miot_spec_value_t *args, size_t argc,
                          uint8_t *out, size_t cap)
{

    if (argc > MIOT_SPEC_MAX_ARGS || cap < 8) return -1;
    size_t n = hdr_begin(out, tid, MIOT_OP_EVENT);
    out[n++] = siid;
    put16(out + n, eiid); n += 2;
    out[n++] = (uint8_t)argc;
    for (size_t i = 0; i < argc; i++) {
        uint8_t enc[MIOT_SPEC_MAX_STR + 2];
        size_t en = miot_spec_encode_value(&args[i], enc, sizeof(enc));
        if (en == 0) return -2;
        if (n + 2 + en > cap) return -3;
        put16(out + n, args[i].piid); n += 2;
        memcpy(out + n, enc, en); n += en;
    }
    hdr_finish(out, n);
    return (int)n;
}

int miot_spec_build_version_reply(uint16_t tid, uint8_t *out, size_t cap)
{
    if (cap < 5) return -1;
    size_t n = hdr_begin(out, tid, MIOT_OP_VERSION_XCH);
    hdr_finish(out, n);
    return (int)n;
}

static int parse_input(const uint8_t *p, size_t remain, uint8_t siid, miot_spec_value_t *v)
{
    if (remain < 4) return -1;
    v->siid = siid;
    v->piid = get16(p);
    uint16_t t16 = get16(p + 2);
    uint8_t vtype = (uint8_t)(t16 >> 12);
    size_t vlen = t16 & 0x0FFF;
    if (remain < 4 + vlen) return -1;
    const uint8_t *val = p + 4;
    v->type = vtype;
    switch (vtype) {
    case MIOT_TYPE_BOOL:
    case MIOT_TYPE_U8:
    case MIOT_TYPE_I8:
        if (vlen < 1) return -1;
        v->val.u8 = val[0];
        break;
    case MIOT_TYPE_U16:
    case MIOT_TYPE_I16:
        if (vlen < 2) return -1;
        v->val.u16 = get16(val);
        break;
    case MIOT_TYPE_U32:
    case MIOT_TYPE_I32:
    case MIOT_TYPE_U64:
    case MIOT_TYPE_I64:
        if (vlen > 0) memcpy(&v->val.u32, val, vlen >= 4 ? 4 : vlen);
        break;
    case MIOT_TYPE_FLOAT:
        if (vlen < 4) return -1;
        memcpy(&v->val.f, val, 4);
        break;
    case MIOT_TYPE_STRING: {
        size_t n = vlen > MIOT_SPEC_MAX_STR ? MIOT_SPEC_MAX_STR : vlen;
        memcpy(v->val.str, val, n);
        v->val.str[n] = 0;
        break;
    }
    default:
        memset(&v->val, 0, sizeof(v->val.str));
        break;
    }
    return (int)(4 + vlen);
}

static int parse_object(const uint8_t *p, size_t remain, miot_spec_value_t *v)
{
    if (remain < 5) return -1;
    v->siid = p[0];
    v->piid = get16(p + 1);

    uint16_t rawt = get16(p + 3);
    uint8_t vtype;
    size_t vlen;
    const uint8_t *val;
    size_t adv;
    size_t newlen = 5 + (rawt & 0x0FFF);
    if ((rawt >> 12) != 0 || remain == newlen) {
        vtype = (uint8_t)(rawt >> 12);
        vlen  = rawt & 0x0FFF;
        val   = p + 5;
        adv   = newlen;
    } else if (remain >= 6) {
        vtype = (uint8_t)rawt;
        vlen  = p[5];
        val   = p + 6;
        adv   = 6 + vlen;
    } else {
        return -1;
    }
    if (remain < adv) return -1;
    v->type = vtype;

    switch (vtype) {
    case MIOT_TYPE_BOOL:
    case MIOT_TYPE_U8:
    case MIOT_TYPE_I8:
        if (vlen < 1) return -1;
        v->val.u8 = val[0];
        break;
    case MIOT_TYPE_U16:
    case MIOT_TYPE_I16:
        if (vlen < 2) return -1;
        v->val.u16 = get16(val);
        break;
    case MIOT_TYPE_U32:
    case MIOT_TYPE_I32:
    case MIOT_TYPE_U64:
    case MIOT_TYPE_I64:
        if (vlen < 4) return -1;
        memcpy(&v->val.u32, val, 4);
        break;
    case MIOT_TYPE_FLOAT:
        if (vlen < 4) return -1;
        memcpy(&v->val.f, val, 4);
        break;
    case MIOT_TYPE_STRING: {

        size_t n = vlen > MIOT_SPEC_MAX_STR ? MIOT_SPEC_MAX_STR : vlen;
        memcpy(v->val.str, val, n);
        v->val.str[n] = 0;
        break;
    }
    default:

        memset(&v->val, 0, sizeof(v->val.str));
        break;
    }
    return (int)adv;
}

int miot_spec_parse(const uint8_t *in, size_t len, miot_spec_packet_t *out)
{
    if (len < 5) return -1;
    uint16_t hdr = get16(in);
    if ((hdr >> 12) != MIOT_SPEC_VER) return -2;
    memset(out, 0, sizeof(*out));
    out->tid = get16(in + 2);
    out->op  = in[4];

    const uint8_t *p = in + 5;
    size_t remain = len - 5;

    switch (out->op) {
    case MIOT_OP_VERSION_XCH:
        return 0;
    case MIOT_OP_GET:
        if (remain < 1) return -3;
        out->argc = p[0];
        p++; remain--;
        for (int i = 0; i < out->argc && i < MIOT_SPEC_MAX_ARGS; i++) {
            if (remain < 3) return -3;
            out->args[i].siid = p[0];
            out->args[i].piid = get16(p + 1);
            p += 3; remain -= 3;
        }

        if (out->argc > MIOT_SPEC_MAX_ARGS) out->argc = MIOT_SPEC_MAX_ARGS;
        return 0;
    case MIOT_OP_SET:
        if (remain < 1) return -3;
        out->argc = p[0];
        p++; remain--;
        for (int i = 0; i < out->argc && i < MIOT_SPEC_MAX_ARGS; i++) {
            int c = parse_object(p, remain, &out->args[i]);
            if (c < 0) return -4;
            p += c; remain -= (size_t)c;
        }
        if (out->argc > MIOT_SPEC_MAX_ARGS) out->argc = MIOT_SPEC_MAX_ARGS;
        return 0;
    case MIOT_OP_ACTION:

        if (remain < 3) return -3;
        out->siid = p[0];
        out->piid = p[1];
        {
            uint8_t acnt = p[2];
            if (acnt > MIOT_SPEC_MAX_ARGS) acnt = MIOT_SPEC_MAX_ARGS;
            out->argc = acnt;
        }
        p += 3; remain -= 3;
        for (int i = 0; i < out->argc; i++) {
            int c = parse_input(p, remain, out->siid, &out->args[i]);
            if (c < 0) return -4;
            p += c; remain -= (size_t)c;
        }
        return 0;
    case MIOT_OP_ACTION_REPLY:
        if (remain < 2) return -3;
        out->resp_code = get16(p);
        return 0;
    default:
        return -5;
    }
}
