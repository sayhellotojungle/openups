#ifndef MIOT_AUTH_H
#define MIOT_AUTH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_AUTH_R_REG_OK     0x11
#define MIOT_AUTH_R_LOGIN_OK   0x21
#define MIOT_AUTH_R_LOGIN_FAIL 0xE2
#define MIOT_AUTH_R_REG_FAIL   0x22
#define MIOT_AUTH_CMD_LOGIN    0x24
#define MIOT_AUTH_CMD_REG      0xA2
#define MIOT_AUTH_CMD_MTU      0xA4

typedef struct miot_auth_identity {
    uint8_t  token[12];
    uint8_t  bind_key[16];
    uint8_t  dev_key[16];
    uint8_t  did[20];
    uint8_t  sign[64];
    uint32_t utc;
    uint16_t pid;
    uint8_t  mac[6];
} miot_auth_identity_t;

typedef struct miot_auth_port {
    void *user;

    int  (*notify_0019)(void *user, const uint8_t *d, size_t len);

    int  (*notify_0010)(void *user, const uint8_t *d, size_t len);

    bool (*save)(void *user, const miot_auth_identity_t *id);
    bool (*load)(void *user, miot_auth_identity_t *id);

    int  (*random)(void *user, uint8_t *out, size_t len);

    void (*log)(void *user, const char *line);
} miot_auth_port_t;

typedef enum {
    MIOT_AUTH_ST_IDLE = 0,
    MIOT_AUTH_ST_REG_PUBKEY,
    MIOT_AUTH_ST_REG_ENCDATA,
    MIOT_AUTH_ST_REG_CERT,
    MIOT_AUTH_ST_LOGIN_AWAIT_RAND,
    MIOT_AUTH_ST_LOGIN_SENT_CONF,
} miot_auth_state_t;

typedef enum {
    MIOT_AUTH_MODE_AUTO = 0,
    MIOT_AUTH_MODE_STANDARD,
    MIOT_AUTH_MODE_PSK,
} miot_auth_mode_t;

typedef enum {
    MIOT_PSK_IDLE = 0,
    MIOT_PSK_WAIT_START,
    MIOT_PSK_WAIT_SERVER_PUB,
    MIOT_PSK_WAIT_BIND,
    MIOT_PSK_DONE,
} miot_psk_state_t;

#define MIOT_PSK_SIGN_DEV_APP_RAND  0
#define MIOT_PSK_SIGN_DEV_RAND      1
#define MIOT_PSK_SIGN_SHARED_RAND   2

typedef struct miot_auth {

    miot_auth_port_t port;
    miot_auth_mode_t mode;
    int      psk_trace;
    int      psk_sign_variant;

    miot_auth_state_t    state;
    miot_auth_identity_t id;
    int  bound;
    int  logged_in;
    uint8_t session[64];

    uint8_t pubkey64[64];
    int     key_ready;
    uint8_t shared[32];
    int     has_shared;
    int     ecdh_ok;
    bool    reg_did_ready;
    bool    reg_result_seen;
    bool    reg_cert_seen;
    bool    reg_waiting;
    uint32_t reg_finish_ms;

    uint8_t app_rand[16];
    uint8_t dev_rand[16];
    uint8_t conf[32];
    int     conf_pending;
    uint32_t conf_deadline_ms;
    int     conf_tries;

    uint8_t  ag_buf[512];
    size_t   ag_len;
    uint8_t  ag_pkg, ag_expect, ag_got;
    int      chan_ready;
    uint32_t mng_retry_at_ms;
    uint8_t  mng_retries_left;
    int      info_sent;
    uint32_t info_at_ms;
    int      reg_resend_tries;
    uint32_t reg_resend_at_ms;

    uint8_t  tx_buf[64];
    uint8_t  tx_len, tx_n, tx_i;
    uint32_t tx_ms;

    miot_psk_state_t psk_state;
    uint8_t  psk_key[64];
    uint8_t  psk_dev_rand[16];
    uint8_t  psk_app_rand[16];
    uint8_t  psk_server_pub[16];
    uint8_t  psk_start[32];
    size_t   psk_start_len;
    uint8_t  psk_sign[64];
    int      psk_ecdh_ok;
    int      psk_sign_len;
} miot_auth_t;

void miot_auth_init(miot_auth_t *a, const miot_auth_port_t *port);

void miot_auth_prepare(miot_auth_t *a);

void miot_auth_on_0010(miot_auth_t *a, const uint8_t *d, size_t len);

void miot_auth_on_0019(miot_auth_t *a, const uint8_t *d, size_t len);

void miot_auth_poll(miot_auth_t *a, uint32_t now_ms);

static inline int miot_auth_is_bound(const miot_auth_t *a) { return a->bound; }
static inline int miot_auth_is_logged_in(const miot_auth_t *a) { return a->logged_in; }

static inline const uint8_t *miot_auth_session_keys(const miot_auth_t *a) { return a->session; }
static inline const miot_auth_identity_t *miot_auth_identity(const miot_auth_t *a) { return &a->id; }

void miot_auth_on_disconnect(miot_auth_t *a);

void miot_auth_set_did(miot_auth_t *a, const uint8_t *did, size_t len);

void miot_auth_set_mode(miot_auth_t *a, miot_auth_mode_t mode);

void miot_auth_set_psk_options(miot_auth_t *a, int trace, int sign_variant);

static inline miot_psk_state_t miot_auth_psk_state(const miot_auth_t *a) { return a->psk_state; }

static inline int miot_auth_psk_done(const miot_auth_t *a) {
    return a->psk_state == MIOT_PSK_DONE;
}

#ifdef __cplusplus
}
#endif
#endif
