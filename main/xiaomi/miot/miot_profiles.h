#ifndef MIOT_PROFILES_H
#define MIOT_PROFILES_H

#include "miot_device.h"
#include "miot_auth.h"

#ifdef __cplusplus
extern "C" {
#endif

void scale_s400_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt);

void scale_s400_report(miot_device_t *dev, uint32_t weight_01g,
                       uint32_t impedance_01, uint32_t ts);

#define SCALE_S400_STEPS 7
int  scale_s400_report_step_ex(miot_device_t *dev, int step,
                               uint32_t weight_01g, uint32_t impedance_01, uint32_t ts,
                               uint8_t weight_done_status);

int  scale_s400_report_step(miot_device_t *dev, int step,
                            uint32_t weight_01g, uint32_t impedance_01, uint32_t ts);

void scale_s400_store_offline(uint32_t weight_01g, uint32_t impedance_01, uint32_t ts);

void scale_s400_offline_set_count(uint8_t n);

void scale_s400_sweep(miot_device_t *dev, const char *s1, const char *s2);

int  scale_s400_action_out(uint8_t siid, uint8_t aiid,
                           miot_spec_value_t *outs, int max);

void scale_s400_set_identity(const char *mac, const char *sn, const char *fw);

void scale_s400_set_now(uint32_t epoch);

void scale_s400_push_status(miot_device_t *dev);

void thermometer_init(miot_device_t *dev, miot_port_t *port,
                      miot_prop_t **tbl, size_t *cnt);

void thermometer_report(miot_device_t *dev, float temp_c, float hum_pct,
                        uint32_t ts);

void t3pro_init(miot_device_t *dev, miot_port_t *port,
                miot_prop_t **tbl, size_t *cnt);

void t3pro_update(float temp_c, uint8_t hum_pct, uint16_t co2_ppm, uint8_t batt);

void switch_dev_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt);

void night_light_init(miot_device_t *dev, miot_port_t *port,
                      miot_prop_t **tbl, size_t *cnt);

void repeller_init(miot_device_t *dev, miot_port_t *port,
                   miot_prop_t **tbl, size_t *cnt);

void repeller_report(miot_device_t *dev, uint8_t power, uint8_t battery,
                     uint8_t margin, uint32_t ts);

uint8_t repeller_power(void);

void button_dev_init(miot_device_t *dev, miot_port_t *port,
                     miot_prop_t **tbl, size_t *cnt);

void profiles_wire_auth(miot_auth_t *auth, miot_device_t *dev,
                        int (*notify_0010)(void *, const uint8_t *, size_t),
                        int (*notify_0019)(void *, const uint8_t *, size_t),
                        void *user);

#ifdef __cplusplus
}
#endif
#endif
