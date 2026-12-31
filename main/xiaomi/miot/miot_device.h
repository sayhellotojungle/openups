#ifndef MIOT_DEVICE_H
#define MIOT_DEVICE_H

#include <stdint.h>
#include <stddef.h>
#include "miot_port.h"
#include "miot_spec.h"
#include "miot_props.h"
#include "miot_ag2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_KEYS_LEN 40

typedef bool (*miot_get_fn)(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out);
typedef bool (*miot_set_fn)(void *user, uint8_t siid, uint16_t piid, const miot_spec_value_t *in);

typedef struct miot_device {

    uint8_t  keys[MIOT_KEYS_LEN];
    uint16_t tx_seq;
    uint16_t tid;
    int      session_ok;

    miot_ag2_t ag2;

    miot_prop_t  *props;
    size_t        prop_cnt;
    miot_get_fn   on_get;
    miot_set_fn   on_set;
    void         *user;

    miot_port_t  *port;
    miot_spec_value_t reply_values[MIOT_SPEC_MAX_ARGS];
} miot_device_t;

void miot_device_init(miot_device_t *d, miot_port_t *port);

void miot_device_attach(miot_device_t *d, miot_prop_t *tbl, size_t cnt,
                        miot_get_fn get, miot_set_fn set, void *user);

void miot_device_set_session_keys(miot_device_t *d, const uint8_t keys[MIOT_KEYS_LEN]);

void miot_device_session_reset(miot_device_t *d);

void miot_device_on_rx(miot_device_t *d, const uint8_t *data, size_t len);

void miot_device_dispatch_plain(miot_device_t *d, const uint8_t *pt, size_t len);

int miot_device_send_event(miot_device_t *d, uint8_t siid, uint16_t eiid,
                           const miot_spec_value_t *args, size_t argc);
int miot_device_send_props_changed(miot_device_t *d,
                                   const miot_spec_value_t *props, size_t count);
int miot_device_send_action_reply(miot_device_t *d, uint16_t tid, uint16_t resp_code);
int miot_device_send_version_reply(miot_device_t *d, uint16_t tid);

#ifdef __cplusplus
}
#endif
#endif
