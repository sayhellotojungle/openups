#include "miot_profiles.h"
#include <stdio.h>
#include <string.h>

static int send_event_str(miot_device_t *dev, uint8_t siid, uint16_t eiid,
                          uint16_t piid, const char *s)
{
    miot_spec_value_t a;
    memset(&a, 0, sizeof(a));
    a.piid = piid;
    a.type = MIOT_TYPE_STRING;
    snprintf(a.val.str, sizeof(a.val.str), "%s", s);
    return miot_device_send_event(dev, siid, eiid, &a, 1);
}

static uint8_t  s400_battery = 92;
static uint8_t  s400_unit    = 0;
static uint8_t  s400_mode    = 0;
static uint32_t s400_weight  = 0;
static uint32_t s400_imp     = 0;
static uint16_t s400_plugin_ver = 3;
static uint8_t  s400_time_flag  = 1;
static uint8_t  s400_offline_cnt = 0;
static uint32_t s400_now = 0;

static char s400_sn[24]  = "S400-0000001";
static char s400_mac[18] = "10:00:3B:CE:42:03";
static char s400_fw[20]  = "1.0.0";

void scale_s400_set_identity(const char *mac, const char *sn, const char *fw)
{
    if (mac) snprintf(s400_mac, sizeof(s400_mac), "%s", mac);
    if (sn)  snprintf(s400_sn,  sizeof(s400_sn),  "%s", sn);
    if (fw)  snprintf(s400_fw,  sizeof(s400_fw),  "%s", fw);
}

int scale_s400_action_out(uint8_t siid, uint8_t aiid,
                          miot_spec_value_t *outs, int max)
{
    if (siid != 13 || aiid != 1 || max < 5) return 0;
    memset(outs, 0, sizeof(*outs) * 5u);

    outs[0].piid = 6;  outs[0].type = MIOT_TYPE_U8;
    outs[0].val.u8 = s400_offline_cnt;
    outs[1].piid = 7;  outs[1].type = MIOT_TYPE_STRING;
    snprintf(outs[1].val.str, sizeof(outs[1].val.str), "%s", s400_sn);
    outs[2].piid = 8;  outs[2].type = MIOT_TYPE_STRING;
    snprintf(outs[2].val.str, sizeof(outs[2].val.str), "%s", s400_mac);
    outs[3].piid = 9;  outs[3].type = MIOT_TYPE_STRING;
    snprintf(outs[3].val.str, sizeof(outs[3].val.str), "%s", s400_fw);
    outs[4].piid = 10; outs[4].type = MIOT_TYPE_U8;
    outs[4].val.u8 = s400_battery;
    return 5;
}

static miot_prop_t s400_props[] = {
    { 3, 1003, MIOT_TYPE_U8,  MIOT_PROP_R,  1, &s400_battery, 0, 0,   NULL, "battery"   },
    { 3, 1004, MIOT_TYPE_U8,  MIOT_PROP_RW, 1, &s400_unit,    0, 1,   NULL, "unit"      },
    { 3, 1005, MIOT_TYPE_U32, MIOT_PROP_R,  4, &s400_weight,  0, 0,   NULL, "weight"    },
    { 3, 1006, MIOT_TYPE_U32, MIOT_PROP_R,  4, &s400_imp,     0, 0,   NULL, "impedance" },

    { 10, 1,   MIOT_TYPE_U8,  MIOT_PROP_RW, 1, &s400_mode,    0, 4,   NULL, "work-mode" },

    { 13, 1,   MIOT_TYPE_U16, MIOT_PROP_R,  2, &s400_plugin_ver, 0, 0xFFFF, NULL, "pluginversion" },
    { 13, 2,   MIOT_TYPE_U8,  MIOT_PROP_R,  1, &s400_unit,    0, 1,   NULL, "unit"      },
    { 13, 3,   MIOT_TYPE_BOOL,MIOT_PROP_R,  1, &s400_time_flag, 0, 1, NULL, "time-valid" },
    { 13, 4,   MIOT_TYPE_U32, MIOT_PROP_R,  4, &s400_now,     0, 0,   NULL, "current-time" },
    { 13, 6,   MIOT_TYPE_U8,  MIOT_PROP_R,  1, &s400_offline_cnt, 0, 0xFF, NULL, "offline-msg-cnt" },
    { 13, 10,  MIOT_TYPE_U8,  MIOT_PROP_R,  1, &s400_battery, 0, 100, NULL, "battery"   },
};

void scale_s400_set_now(uint32_t epoch) { s400_now = epoch; }

void scale_s400_push_status(miot_device_t *dev)
{
    miot_spec_value_t p[3];
    memset(p, 0, sizeof(p));
    p[0].siid = 3;  p[0].piid = 1005; p[0].type = MIOT_TYPE_U32; p[0].val.u32 = s400_weight;
    p[1].siid = 3;  p[1].piid = 1003; p[1].type = MIOT_TYPE_U8;  p[1].val.u8  = s400_battery;
    p[2].siid = 13; p[2].piid = 4;    p[2].type = MIOT_TYPE_U32; p[2].val.u32 = s400_now;
    miot_device_send_props_changed(dev, p, 3);
}

static bool s400_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if (siid == 2 && piid == 1001) { out->type = MIOT_TYPE_FLOAT; out->val.f = 0.0f; return true; }
    return false;
}

static bool s400_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user;

    if (siid == 10 && piid == 1) { s400_mode = in->val.u8; return true; }
    return false;
}

void scale_s400_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, s400_props, sizeof(s400_props) / sizeof(s400_props[0]),
                       s400_get, s400_set, NULL);
    if (tbl) *tbl = s400_props;
    if (cnt) *cnt = sizeof(s400_props) / sizeof(s400_props[0]);
}

static uint32_t s400_kg10(uint32_t grams) { return grams / 100u; }

void scale_s400_store_offline(uint32_t weight_01g, uint32_t impedance_01, uint32_t ts)
{
    (void)ts;
    s400_weight = s400_kg10(weight_01g);
    s400_imp    = impedance_01;

}

void scale_s400_offline_set_count(uint8_t n)
{
    s400_offline_cnt = n;
}

int scale_s400_report_step_ex(miot_device_t *dev, int step,
                              uint32_t weight_01g, uint32_t impedance_01, uint32_t ts,
                              uint8_t weight_done_status)
{
    char s[MIOT_SPEC_MAX_STR + 1];
    uint32_t w = s400_kg10(weight_01g);

    if (step < 0 || step >= SCALE_S400_STEPS) return -1;

    if (step <= 2) {
        s400_weight = w;
        s400_imp = impedance_01;

        switch (step) {
        case 0: strcpy(s, "0,0"); break;
        case 1: snprintf(s, sizeof(s), "%u,0", (unsigned)(w * 9 / 10)); break;
        default: snprintf(s, sizeof(s), "%u,1", (unsigned)w); break;
        }
        return send_event_str(dev, 8, 1, 1, s);
    }

    if (step == 3) {

        snprintf(s, sizeof(s),
                 "0,0,0,%u,0,%u,%u,185,275,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0",
                 (unsigned)w, (unsigned)weight_done_status, (unsigned)ts);
        return send_event_str(dev, 8, 2, 1, s);
    }

    if (step == 4) {

        return send_event_str(dev, 8, 1, 1, "0,6");
    }

    uint32_t metrics = (w & 0x7FF) | ((impedance_01 & 0x3FFF) << 18);

    if (step == 5) {

        miot_spec_value_t a3[3];
        memset(a3, 0, sizeof(a3));
        a3[0].piid = 1; a3[0].type = MIOT_TYPE_U8;  a3[0].val.u8  = 1;
        a3[1].piid = 2; a3[1].type = MIOT_TYPE_U32; a3[1].val.u32 = metrics;
        a3[2].piid = 3; a3[2].type = MIOT_TYPE_U32; a3[2].val.u32 = ts;
        return miot_device_send_event(dev, 11, 1022, a3, 3);
    }

    miot_spec_value_t pc[2];
    memset(pc, 0, sizeof(pc));
    pc[0].siid = 11; pc[0].piid = 2; pc[0].type = MIOT_TYPE_U32; pc[0].val.u32 = metrics;
    pc[1].siid = 11; pc[1].piid = 3; pc[1].type = MIOT_TYPE_U32; pc[1].val.u32 = ts;
    return miot_device_send_props_changed(dev, pc, 2);
}

int scale_s400_report_step(miot_device_t *dev, int step,
                           uint32_t weight_01g, uint32_t impedance_01, uint32_t ts)
{
    return scale_s400_report_step_ex(dev, step, weight_01g, impedance_01, ts, 0);
}

void scale_s400_report(miot_device_t *dev, uint32_t weight_01g,
                       uint32_t impedance_01, uint32_t ts)
{
    for (int i = 0; i < SCALE_S400_STEPS; i++)
        scale_s400_report_step(dev, i, weight_01g, impedance_01, ts);
}

void scale_s400_sweep(miot_device_t *dev, const char *s1, const char *s2)
{
    static const uint8_t siids[] = { 2, 3, 4, 5, 6, 7, 9, 10, 12, 14, 15, 16 };
    for (size_t i = 0; i < sizeof(siids); i++) {
        send_event_str(dev, siids[i], 1, 1, s1);
        send_event_str(dev, siids[i], 2, 1, s2);
    }
}

static float    th_temp  = 25.0f;
static float    th_hum   = 56.0f;
static uint8_t  th_hum_t9 = 56;
static uint8_t  th_battery = 88;

static miot_prop_t th_props[] = {

    { 2, 1003, MIOT_TYPE_U8, MIOT_PROP_R, 1, &th_battery, 0, 0, NULL, "battery" },

    { 3, 1003, MIOT_TYPE_U8, MIOT_PROP_R, 1, &th_battery, 0, 0, NULL, "battery" },
    { 3, 1002, MIOT_TYPE_U8, MIOT_PROP_R, 1, &th_hum_t9,  0, 0, NULL, "humidity" },
};

static bool th_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if ((siid == 2 && piid == 1001) || (siid == 3 && piid == 1001)) {
        out->type = MIOT_TYPE_FLOAT; out->val.f = th_temp; return true;
    }
    if (siid == 2 && piid == 1008) { out->type = MIOT_TYPE_FLOAT; out->val.f = th_hum; return true; }
    if (siid == 2 && piid == 1002) { out->type = MIOT_TYPE_FLOAT; out->val.f = th_hum; return true; }
    if (siid == 2 && piid == 3)    { out->type = MIOT_TYPE_U8;    out->val.u8 = th_battery; return true; }
    if (siid == 2 && piid == 1003) { out->type = MIOT_TYPE_U8; out->val.u8 = th_battery; return true; }
    if (siid == 2 && piid == 1)    { out->type = MIOT_TYPE_FLOAT; out->val.f = th_temp; return true; }
    if (siid == 2 && piid == 2)    { out->type = MIOT_TYPE_FLOAT; out->val.f = (float)th_hum_t9; return true; }
    if (siid == 3 && piid == 1)    { out->type = MIOT_TYPE_FLOAT; out->val.f = th_temp; return true; }
    return false;
}

static bool th_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user; (void)siid; (void)piid; (void)in;
    return false;
}

void thermometer_init(miot_device_t *dev, miot_port_t *port,
                      miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, th_props, sizeof(th_props) / sizeof(th_props[0]),
                       th_get, th_set, NULL);
    if (tbl) *tbl = th_props;
    if (cnt) *cnt = sizeof(th_props) / sizeof(th_props[0]);
}

void thermometer_report(miot_device_t *dev, float temp_c, float hum_pct, uint32_t ts)
{
    th_temp   = temp_c;
    th_hum    = hum_pct;
    th_hum_t9 = (uint8_t)(hum_pct + 0.5f);

    miot_spec_value_t pc[3];
    memset(pc, 0, sizeof(pc));
    pc[0].siid = 2; pc[0].piid = 1; pc[0].type = MIOT_TYPE_FLOAT; pc[0].val.f  = temp_c;
    pc[1].siid = 2; pc[1].piid = 2; pc[1].type = MIOT_TYPE_FLOAT; pc[1].val.f  = hum_pct;
    pc[2].siid = 2; pc[2].piid = 3; pc[2].type = MIOT_TYPE_U8;    pc[2].val.u8 = th_battery;
    miot_device_send_props_changed(dev, pc, 3);
    (void)ts;
}

static float    t3_temp = 25.0f;
static uint8_t  t3_hum  = 56;
static uint16_t t3_co2  = 480;
static uint8_t  t3_batt = 90;

static miot_prop_t t3_props[] = {
    { 7, 1001, MIOT_TYPE_FLOAT, MIOT_PROP_R, 4, &t3_temp, 0, 0, NULL, "temperature" },
    { 7, 1002, MIOT_TYPE_U8,    MIOT_PROP_R, 1, &t3_hum,  0, 0, NULL, "humidity" },
    { 8, 1029, MIOT_TYPE_U16,   MIOT_PROP_R, 2, &t3_co2,  0, 0, NULL, "co2" },
    { 4, 1003, MIOT_TYPE_U8,    MIOT_PROP_R, 1, &t3_batt, 0, 0, NULL, "battery" },
};

static bool t3_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if (siid == 7 && piid == 1001) { out->type = MIOT_TYPE_FLOAT; out->val.f  = t3_temp; return true; }
    if (siid == 7 && piid == 1002) { out->type = MIOT_TYPE_U8;    out->val.u8 = t3_hum;  return true; }
    if (siid == 8 && piid == 1029) { out->type = MIOT_TYPE_U16;   out->val.u16 = t3_co2; return true; }
    if (siid == 4 && piid == 1003) { out->type = MIOT_TYPE_U8;    out->val.u8 = t3_batt; return true; }
    return false;
}

static bool t3_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user; (void)siid; (void)piid; (void)in;
    return false;
}

void t3pro_init(miot_device_t *dev, miot_port_t *port,
                miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, t3_props, sizeof(t3_props) / sizeof(t3_props[0]),
                       t3_get, t3_set, NULL);
    if (tbl) *tbl = t3_props;
    if (cnt) *cnt = sizeof(t3_props) / sizeof(t3_props[0]);
}

void t3pro_update(float temp_c, uint8_t hum_pct, uint16_t co2_ppm, uint8_t batt)
{
    t3_temp = temp_c;
    t3_hum  = hum_pct;
    t3_co2  = co2_ppm;
    t3_batt = batt;
}

static uint8_t sw_on = 0;

static void sw_on_set(const struct miot_prop *p)
{
    (void)p;

}

static miot_prop_t sw_props[] = {
    { 2, 1012, MIOT_TYPE_BOOL, MIOT_PROP_RW, 1, &sw_on, 0, 1, sw_on_set, "switch" },
};

static bool sw_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if (siid == 2 && piid == 1012) { out->type = MIOT_TYPE_BOOL; out->val.u8 = sw_on; return true; }
    return false;
}

static bool sw_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user; (void)siid; (void)piid; (void)in;
    return false;
}

void switch_dev_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, sw_props, sizeof(sw_props) / sizeof(sw_props[0]),
                       sw_get, sw_set, NULL);
    if (tbl) *tbl = sw_props;
    if (cnt) *cnt = sizeof(sw_props) / sizeof(sw_props[0]);
}

static uint16_t btn_cfg = 1;

static miot_prop_t btn_props[] = {
    { 3, 1020, MIOT_TYPE_U16, MIOT_PROP_RW, 2, &btn_cfg, 0, 0, NULL, "btn-config" },
    { 3, 1003, MIOT_TYPE_U8,  MIOT_PROP_R,  1, &th_battery, 0, 0, NULL, "battery" },
};

static bool btn_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if (siid == 3 && piid == 1020) { out->type = MIOT_TYPE_U16; out->val.u16 = btn_cfg; return true; }
    return false;
}

static bool btn_set(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in)
{
    (void)user; (void)siid; (void)piid; (void)in;
    return false;
}

void button_dev_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, btn_props, sizeof(btn_props) / sizeof(btn_props[0]),
                       btn_get, btn_set, NULL);
    if (tbl) *tbl = btn_props;
    if (cnt) *cnt = sizeof(btn_props) / sizeof(btn_props[0]);
}

static uint8_t  nl_bright  = 50;
static uint32_t nl_dur     = 10000;
static uint8_t  nl_power   = 0;
static uint8_t  nl_battery = 80;

static void nl_on_any(const struct miot_prop *p) { (void)p;   }

static miot_prop_t nl_props[] = {
    { 2, 1, MIOT_TYPE_U8,   MIOT_PROP_RW, 1, &nl_bright,  1,    100,   nl_on_any, "bright"  },
    { 2, 2, MIOT_TYPE_U32,  MIOT_PROP_RW, 4, &nl_dur,     5000, 60000, nl_on_any, "dur"     },
    { 2, 3, MIOT_TYPE_BOOL, MIOT_PROP_RW, 1, &nl_power,   0,    0,     nl_on_any, "power"   },
    { 3, 1, MIOT_TYPE_U8,   MIOT_PROP_R,  1, &nl_battery, 0,    0,     NULL,      "battery" },
};

void night_light_init(miot_device_t *dev, miot_port_t *port,
                      miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, nl_props, sizeof(nl_props) / sizeof(nl_props[0]),
                       NULL, NULL, NULL);
    if (tbl) *tbl = nl_props;
    if (cnt) *cnt = sizeof(nl_props) / sizeof(nl_props[0]);
}

static uint8_t rp_on      = 0;
static uint8_t rp_margin  = 76;
static uint8_t rp_battery = 65;

static void rp_on_power(const struct miot_prop *p)
{
    (void)p;
}

static miot_prop_t rp_props[] = {
    { 2, 1, MIOT_TYPE_U8,   MIOT_PROP_R,  1, &rp_margin,  0, 100, NULL,        "margin"  },
    { 3, 1, MIOT_TYPE_U8,   MIOT_PROP_R,  1, &rp_battery, 0, 100, NULL,        "battery" },
    { 4, 1, MIOT_TYPE_BOOL, MIOT_PROP_RW, 1, &rp_on,      0, 1,   rp_on_power, "power"   },
};

void repeller_init(miot_device_t *dev, miot_port_t *port,
                   miot_prop_t **tbl, size_t *cnt)
{
    miot_device_init(dev, port);
    miot_device_attach(dev, rp_props, sizeof(rp_props) / sizeof(rp_props[0]),
                       NULL, NULL, NULL);
    if (tbl) *tbl = rp_props;
    if (cnt) *cnt = sizeof(rp_props) / sizeof(rp_props[0]);
}

uint8_t repeller_power(void)
{
    return rp_on ? 1 : 0;
}

void repeller_report(miot_device_t *dev, uint8_t power, uint8_t battery,
                     uint8_t margin, uint32_t ts)
{
    rp_on      = power ? 1 : 0;
    rp_battery = battery;
    rp_margin  = margin;

    miot_spec_value_t pc[3];
    memset(pc, 0, sizeof(pc));
    pc[0].siid = 2; pc[0].piid = 1; pc[0].type = MIOT_TYPE_U8;   pc[0].val.u8 = rp_margin;
    pc[1].siid = 3; pc[1].piid = 1; pc[1].type = MIOT_TYPE_U8;   pc[1].val.u8 = rp_battery;
    pc[2].siid = 4; pc[2].piid = 1; pc[2].type = MIOT_TYPE_BOOL; pc[2].val.u8 = rp_on ? 1 : 0;
    miot_device_send_props_changed(dev, pc, 3);
    (void)ts;
}

void profiles_wire_auth(miot_auth_t *auth, miot_device_t *dev,
                        int (*notify_0010)(void *, const uint8_t *, size_t),
                        int (*notify_0019)(void *, const uint8_t *, size_t),
                        void *user)
{
    static miot_auth_port_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.user = user;
    ap.notify_0010 = notify_0010;
    ap.notify_0019 = notify_0019;
    miot_auth_init(auth, &ap);
    (void)dev;
}
