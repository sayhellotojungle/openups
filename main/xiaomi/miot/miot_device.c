#include "miot_device.h"
#include "miot_crypto.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

static void dev_log(miot_device_t *d, int lv, const char *fmt, ...)
{
    if (!d->port || !d->port->log) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    d->port->log(d->port->user, lv, "miot", "%s", buf);
}

static void ag2_send_cb(void *user, const uint8_t *frame, size_t len)
{
    miot_device_t *d = (miot_device_t *)user;
    if (d->port && d->port->send_notify) d->port->send_notify(d->port->user, frame, len);
}

static void ag2_frame_cb(void *user, const uint8_t *k61, size_t n)
{
    miot_device_t *d = (miot_device_t *)user;
    if (!d->session_ok || n < 6) return;

    uint16_t seq = (uint16_t)(k61[0] | (k61[1] << 8));
    size_t ct_len = n - 2 - 4;

    static uint8_t pt[512];
    if (ct_len > sizeof(pt)) {
        dev_log(d, MIOT_LOG_WARN, "spec req DROP seq=%u ct=%u > cap %u",
                seq, (unsigned)ct_len, (unsigned)sizeof(pt));
        return;
    }
    if (miot_spec_frame_decrypt(d->keys + 16, d->keys + 36, seq, k61 + 2, ct_len, pt)) {
        dev_log(d, MIOT_LOG_WARN, "spec decrypt fail seq=%u", seq);
        return;
    }
    dev_log(d, MIOT_LOG_INFO, "spec req seq=%u pt=%uB", seq, (unsigned)ct_len);

    static int n_dump;
    if (n_dump < 4) {
        n_dump++;

        static char hx[3 * 40 + 4];
        for (size_t off = 0; off < ct_len; off += 40) {
            size_t dn = ct_len - off;
            if (dn > 40) dn = 40;
            size_t o = 0;
            for (size_t i = 0; i < dn; i++) {
                if (o + 4 > sizeof(hx)) break;   // snprintf 截断时返回“应写长度”，不设防则 o 越过末尾后 size_t 下溢
                o += (size_t)snprintf(hx + o, sizeof(hx) - o, "%02X ", pt[off + i]);
            }
            hx[o] = 0;
            dev_log(d, MIOT_LOG_INFO, "  pt[%03u] %s", (unsigned)off, hx);
        }
    }
    miot_device_dispatch_plain(d, pt, ct_len);
}

static int spec_reply(miot_device_t *d, const uint8_t *pt, size_t pt_len)
{
    if (!d->session_ok) return -1;
    if (pt_len > 300) return -2;

    uint8_t out[2 + 300 + 4];
    if (miot_spec_frame_encrypt(d->keys, d->keys + 32, d->tx_seq, pt, pt_len, out + 2)) {

        static int warned;
        if (!warned++) {
            dev_log(d, MIOT_LOG_ERROR,
                    "spec encrypt fail — crypto backend registered? see miot_crypto_set_ops / port/esp32");
        }
        return -3;
    }

    static uint32_t n_reply;
    if (n_reply < 40) {
        char hex[3 * 40 + 4];
        size_t n = pt_len > 40 ? 40 : pt_len, o = 0;
        for (size_t i = 0; i < n; i++) {
            if (o + 4 > sizeof(hex)) break;
            o += (size_t)snprintf(hex + o, sizeof(hex) - o, "%02X ", pt[i]);
        }
        hex[o] = 0;
        dev_log(d, MIOT_LOG_INFO, "tx#%lu pt=%uB wire=%uB: %s%s",
                (unsigned long)++n_reply, (unsigned)pt_len, (unsigned)(pt_len + 6),
                hex, pt_len > 40 ? "..." : "");
    }
    out[0] = (uint8_t)(d->tx_seq & 0xFF);
    out[1] = (uint8_t)(d->tx_seq >> 8);
    d->tx_seq++;
    miot_ag2_send(&d->ag2, out, pt_len + 6);
    return 0;
}

void miot_device_init(miot_device_t *d, miot_port_t *port)
{
    memset(d, 0, sizeof(*d));
    d->port = port;
    d->tid = 0;
    miot_ag2_init(&d->ag2);
    d->ag2.send = ag2_send_cb;
    d->ag2.on_frame = ag2_frame_cb;
    d->ag2.user = d;
}

void miot_device_attach(miot_device_t *d, miot_prop_t *tbl, size_t cnt,
                        miot_get_fn get, miot_set_fn set, void *user)
{
    d->props = tbl;
    d->prop_cnt = cnt;
    d->on_get = get;
    d->on_set = set;
    d->user = user;
}

void miot_device_set_session_keys(miot_device_t *d, const uint8_t keys[MIOT_KEYS_LEN])
{
    memcpy(d->keys, keys, MIOT_KEYS_LEN);
    d->tx_seq = 0;
    d->session_ok = 1;
    dev_log(d, MIOT_LOG_INFO, "spec session ready (keys set)");
}

void miot_device_session_reset(miot_device_t *d)
{
    d->session_ok = 0;
    memset(d->keys, 0, sizeof(d->keys));
    miot_ag2_init(&d->ag2);
    d->ag2.send = ag2_send_cb;
    d->ag2.on_frame = ag2_frame_cb;
    d->ag2.user = d;
}

void miot_device_on_rx(miot_device_t *d, const uint8_t *data, size_t len)
{

    static uint32_t n_rx;
    if (len >= 4 && len <= 64 && n_rx < 400) {
        char hex[3 * 32 + 4];
        size_t n = len > 32 ? 32 : len, o = 0;
        for (size_t i = 0; i < n; i++) {
            if (o + 4 > sizeof(hex)) break;
            o += (size_t)snprintf(hex + o, sizeof(hex) - o, "%02X ", data[i]);
        }
        hex[o] = 0;
        dev_log(d, MIOT_LOG_INFO, "rx#%lu len=%u: %s%s",
                (unsigned long)++n_rx, (unsigned)len, hex,
                len > 32 ? "..." : "");
    }
    miot_ag2_rx(&d->ag2, data, len);
}

static void fill_value(miot_spec_value_t *v, uint8_t siid, uint16_t piid,
                       uint8_t type, uint16_t result, const void *src)
{
    memset(v, 0, sizeof(*v));
    v->siid = siid;
    v->piid = piid;
    v->type = type;
    v->result = result;
    if (!src) return;
    switch (type) {
    case MIOT_TYPE_BOOL:
    case MIOT_TYPE_U8:
    case MIOT_TYPE_I8:    memcpy(&v->val.u8, src, sizeof(v->val.u8)); break;
    case MIOT_TYPE_U16:
    case MIOT_TYPE_I16:   memcpy(&v->val.u16, src, sizeof(v->val.u16)); break;
    case MIOT_TYPE_U32:
    case MIOT_TYPE_I32:   memcpy(&v->val.u32, src, sizeof(v->val.u32)); break;
    case MIOT_TYPE_FLOAT: memcpy(&v->val.f, src, sizeof(v->val.f)); break;
    default: break;
    }
}

static void handle_get(miot_device_t *d, const miot_spec_packet_t *pkt)
{
    miot_spec_value_t *vals = d->reply_values;
    for (int i = 0; i < pkt->argc; i++) {
        uint8_t siid = pkt->args[i].siid;
        uint16_t piid = pkt->args[i].piid;
        memset(&vals[i], 0, sizeof(vals[i]));

        miot_prop_t *mp = miot_props_find(d->props, d->prop_cnt, siid, piid);
        if (mp) {

            if (mp->type == MIOT_TYPE_FLOAT && mp->size == 4) {
                float fv = 0.0f;
                memcpy(&fv, mp->ptr, sizeof(fv));
                fill_value(&vals[i], siid, piid, mp->type, 0, &fv);
            } else {
                uint32_t raw = 0;
                if (mp->size == 1) {
                    uint8_t u8 = 0;
                    memcpy(&u8, mp->ptr, sizeof(u8));
                    raw = u8;
                } else if (mp->size == 2) {
                    uint16_t u16 = 0;
                    memcpy(&u16, mp->ptr, sizeof(u16));
                    raw = u16;
                } else {
                    memcpy(&raw, mp->ptr, sizeof(raw));
                }
                fill_value(&vals[i], siid, piid, mp->type, 0, &raw);
            }
            continue;
        }
        if (d->on_get && d->on_get(d->user, siid, piid, &vals[i])) {
            vals[i].siid = siid;
            vals[i].piid = piid;
            vals[i].result = 0;
            continue;
        }
        fill_value(&vals[i], siid, piid, 0, 1, NULL);
    }
    uint8_t pt[192];

    char trace[160];
    int tn = 0;
    trace[0] = 0;
    for (int i = 0; i < pkt->argc; i++) {
        if (tn < (int)sizeof(trace) - 20) {
            tn += snprintf(trace + tn, sizeof(trace) - (size_t)tn, "%s%u.%u=%s",
                           i ? " " : "", pkt->args[i].siid, pkt->args[i].piid,
                           vals[i].result ? "ERR" : "ok");
        }
    }
    dev_log(d, MIOT_LOG_INFO, "spec GET %s", trace);
    int n = miot_spec_build_get_reply(pkt->tid, vals, pkt->argc, pt, sizeof(pt));
    if (n > 0) spec_reply(d, pt, (size_t)n);
}

static void handle_set(miot_device_t *d, const miot_spec_packet_t *pkt)
{
    miot_spec_value_t *res = d->reply_values;
    for (int i = 0; i < pkt->argc; i++) {
        const miot_spec_value_t *in = &pkt->args[i];
        uint16_t result = 1;
        miot_prop_t *mp = miot_props_find(d->props, d->prop_cnt, in->siid, in->piid);
        if (mp) {
            uint8_t raw[8];
            size_t rl = 0;
            switch (in->type) {
            case MIOT_TYPE_BOOL:
            case MIOT_TYPE_U8:    raw[0] = in->val.u8; rl = 1; break;
            case MIOT_TYPE_U16:   raw[0] = (uint8_t)in->val.u16; raw[1] = (uint8_t)(in->val.u16 >> 8); rl = 2; break;
            case MIOT_TYPE_U32:
            case MIOT_TYPE_I32:   memcpy(raw, &in->val.u32, 4); rl = 4; break;
            case MIOT_TYPE_FLOAT: memcpy(raw, &in->val.f, 4); rl = 4; break;
            default: break;
            }
            if (rl && miot_props_apply(mp, in->type, raw, (uint8_t)rl)) result = 0;
        } else if (d->on_set && d->on_set(d->user, in->siid, in->piid, in)) {
            result = 0;
        }
        dev_log(d, MIOT_LOG_INFO, "spec SET %u.%u type=%u val=%u%s",
                in->siid, in->piid, in->type,
                in->type == MIOT_TYPE_STRING ? 0u : (unsigned)in->val.u32,
                result ? " -> ERR" : "");
        memset(&res[i], 0, sizeof(res[i]));
        res[i].siid = in->siid;
        res[i].piid = in->piid;
        res[i].result = result;
    }
    uint8_t pt[6 + MIOT_SPEC_MAX_ARGS * 5];
    int n = miot_spec_build_set_reply(pkt->tid, res, pkt->argc, pt, sizeof(pt));
    if (n > 0) spec_reply(d, pt, (size_t)n);
}

__attribute__((weak)) void miot_demo_app_action_hook(uint8_t siid, uint16_t aiid)
{
    (void)siid; (void)aiid;
}

__attribute__((weak)) void miot_demo_action_args_hook(uint8_t siid, uint16_t aiid,
                                                      const miot_spec_value_t *args, int argc)
{
    (void)siid; (void)aiid; (void)args; (void)argc;
}

__attribute__((weak)) int miot_device_action_out(uint8_t siid, uint16_t aiid,
                                                 miot_spec_value_t *outs, int max)
{
    (void)siid; (void)aiid; (void)outs; (void)max;
    return 0;
}

static void dump_hex(miot_device_t *d, const uint8_t *p, size_t len)
{
    char line[16 * 3 + 4];
    for (size_t off = 0; off < len; off += 16) {
        size_t n = len - off;
        if (n > 16) n = 16;
        int k = 0;
        for (size_t i = 0; i < n; i++) {
            if (k + 4 > (int)sizeof(line)) break;
            k += snprintf(line + k, sizeof(line) - (size_t)k, "%02X ", p[off + i]);
        }
        dev_log(d, MIOT_LOG_WARN, "  pt[%02u] %s", (unsigned)off, line);
    }
}

void miot_device_dispatch_plain(miot_device_t *d, const uint8_t *pt, size_t len)
{
    miot_spec_packet_t pkt;
    int rc = miot_spec_parse(pt, len, &pkt);
    if (rc != 0) {
        dev_log(d, MIOT_LOG_WARN, "spec parse fail rc=%d len=%uB op=%02x tid=%u",
                rc, (unsigned)len, len > 4 ? pt[4] : 0, len > 3 ? (unsigned)(pt[2] | (pt[3] << 8)) : 0);
        dump_hex(d, pt, len > 128 ? 128 : len);
        return;
    }
    switch (pkt.op) {
    case MIOT_OP_VERSION_XCH: {
        uint8_t r[5];
        int n = miot_spec_build_version_reply(pkt.tid, r, sizeof(r));
        if (n > 0) spec_reply(d, r, (size_t)n);
        dev_log(d, MIOT_LOG_INFO, "spec version exchange done (dev ver=2)");
        break;
    }
    case MIOT_OP_ACTION: {
        miot_demo_app_action_hook(pkt.siid, pkt.piid);

        for (int i = 0; i < pkt.argc; i++) {
            const miot_spec_value_t *a = &pkt.args[i];
            if (a->type == MIOT_TYPE_STRING)
                dev_log(d, MIOT_LOG_INFO, "  act in[%d] piid=%u str(%u)B: %.96s",
                        i, a->piid, (unsigned)strlen(a->val.str), a->val.str);
            else if (a->type == MIOT_TYPE_U32 || a->type == MIOT_TYPE_I32 ||
                     a->type == MIOT_TYPE_U64 || a->type == MIOT_TYPE_I64)
                dev_log(d, MIOT_LOG_INFO, "  act in[%d] piid=%u u32=%u",
                        i, a->piid, (unsigned)a->val.u32);
            else
                dev_log(d, MIOT_LOG_INFO, "  act in[%d] piid=%u t=%u val=%u",
                        i, a->piid, a->type, (unsigned)a->val.u32);
        }
        miot_demo_action_args_hook(pkt.siid, pkt.piid, pkt.args, (int)pkt.argc);

        uint8_t r[192];
        miot_spec_value_t *outs = d->reply_values;
        memset(outs, 0, sizeof(d->reply_values));
        int no = miot_device_action_out(pkt.siid, pkt.piid, outs, (int)MIOT_SPEC_MAX_ARGS);
        int n = (no > 0)
              ? miot_spec_build_action_reply_ex(pkt.tid, 0, outs, (size_t)no, r, sizeof(r))
              : miot_spec_build_action_reply(pkt.tid, 0, r, sizeof(r));
        if (n > 0) spec_reply(d, r, (size_t)n);
        dev_log(d, MIOT_LOG_WARN, "spec ACTION siid=%u aiid=%u argc=%u -> respCode=0 outs=%d",
                pkt.siid, pkt.piid, pkt.argc, no);
        break;
    }
    case MIOT_OP_GET:
        handle_get(d, &pkt);
        break;
    case MIOT_OP_SET:
        handle_set(d, &pkt);
        break;
    default:
        dev_log(d, MIOT_LOG_WARN, "spec op=0x%02x unsupported", pkt.op);
        break;
    }
}

int miot_device_send_event(miot_device_t *d, uint8_t siid, uint16_t eiid,
                           const miot_spec_value_t *args, size_t argc)
{
    if (!d->session_ok) return -1;

    uint8_t pt[256];
    uint16_t tid = d->tid++;
    int n = miot_spec_build_event(tid, siid, eiid, args, argc, pt, sizeof(pt));
    if (n <= 0) return n;
    spec_reply(d, pt, (size_t)n);
    return n;
}

int miot_device_send_props_changed(miot_device_t *d,
                                   const miot_spec_value_t *props, size_t count)
{
    if (!d->session_ok) return -1;
    uint8_t pt[256];
    uint16_t tid = d->tid++;
    int n = miot_spec_build_props_changed(tid, props, count, pt, sizeof(pt));
    if (n <= 0) return n;
    spec_reply(d, pt, (size_t)n);
    return n;
}

int miot_device_send_action_reply(miot_device_t *d, uint16_t tid, uint16_t resp_code)
{
    uint8_t r[7];
    int n = miot_spec_build_action_reply(tid, resp_code, r, sizeof(r));
    if (n <= 0) return n;
    return spec_reply(d, r, (size_t)n);
}

int miot_device_send_version_reply(miot_device_t *d, uint16_t tid)
{
    uint8_t r[5];
    int n = miot_spec_build_version_reply(tid, r, sizeof(r));
    if (n <= 0) return n;
    return spec_reply(d, r, (size_t)n);
}
