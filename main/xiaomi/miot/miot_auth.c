#include "miot_auth.h"
#include "miot_crypto.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

static void alog(const miot_auth_t *a, const char *fmt, ...)
{
    (void)a;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("[miot-auth] %s\n", buf);
    if (a->port.log) {
        a->port.log(a->port.user, buf);
    }
}

static const char k_psk_salt[]       = "smartcfg-setup-salt";
static const char k_psk_info[]       = "smartcfg-setup-info";
static const char k_psk_login_salt[] = "smartcfg-login-salt";
static const char k_psk_login_info[] = "smartcfg-login-info";

static void n19(const miot_auth_t *a, const uint8_t *d, size_t n)
{
    if (a->port.notify_0019) a->port.notify_0019(a->port.user, d, n);
}

static void n10(const miot_auth_t *a, const uint8_t *d, size_t n)
{
    if (a->port.notify_0010) a->port.notify_0010(a->port.user, d, n);
}

static void result_code(const miot_auth_t *a, uint8_t code)
{
    uint8_t f[4] = { code, 0, 0, 0 };
    n10(a, f, 4);
}

static void ag_ack(miot_auth_t *a, uint8_t status)
{
    uint8_t f[4] = { 0x00, 0x00, 0x01, status };
    n19(a, f, 4);
}

static void ch_send(miot_auth_t *a, uint8_t msg_type, const uint8_t *payload, size_t len)
{
    uint8_t buf[144];
    if (len + 4 > sizeof(buf)) return;
    buf[0] = 0x00; buf[1] = 0x00;
    buf[2] = 0x02;
    buf[3] = msg_type;
    if (len) memcpy(buf + 4, payload, len);
    n19(a, buf, len + 4);
}

static void ag_single(miot_auth_t *a, uint8_t pkg_type, const uint8_t *d, size_t n)
{
    (void)pkg_type;
    ch_send(a, 0, d, n);
}

static void ag_parcel(miot_auth_t *a, uint8_t pkg_type, const uint8_t *d, size_t n)
{
    if (n > sizeof(a->tx_buf)) return;
    uint8_t cnt = (uint8_t)((n + 17) / 18);
    if (!cnt) cnt = 1;
    uint8_t start[6] = { 0x00, 0x00, 0x00, pkg_type, cnt, 0x00 };
    n19(a, start, 6);
    alog(a, "ag tx START pkg=%u cnt=%u (%uB)", (unsigned)pkg_type, (unsigned)cnt, (unsigned)n);

    size_t off = 0;
    for (uint8_t i = 1; i <= cnt; i++) {
        size_t chunk = n - off;
        if (chunk > 18) chunk = 18;
        uint8_t f[20];
        f[0] = i; f[1] = 0x00;
        memcpy(f + 2, d + off, chunk);
        n19(a, f, 2 + chunk);
        off += chunk;
    }
    alog(a, "ag tx parcel done %u frames", (unsigned)cnt);
}

static bool auth_random(miot_auth_t *a, uint8_t *out, size_t len)
{
    return a->port.random && a->port.random(a->port.user, out, len) == 0;
}

static void auth_fail(miot_auth_t *a, uint8_t code)
{
    miot_auth_on_disconnect(a);
    result_code(a, code);
}

static void send_device_info(miot_auth_t *a)
{
    uint8_t info[4 + 20];
    info[0] = 0x02; info[1] = 0x00; info[2] = 0x00; info[3] = 0x00;
    size_t n = 4, off = 0, dl = 20;
    while (off < dl && a->id.did[off] == 0x00) off++;
    while (dl > off && a->id.did[dl - 1] == 0x00) dl--;
    dl -= off;
    if (dl) memcpy(info + 4, a->id.did + off, dl), n += dl;

    if (n <= 16) ag_single(a, 0x00, info, n);
    else         ag_parcel(a, 0x00, info, n);
    alog(a, "device info sent (did=%uB, %uB payload)", (unsigned)dl, (unsigned)n);
}

static void reg_reset(miot_auth_t *a)
{
    a->reg_did_ready = false;
    a->reg_result_seen = false;
    a->reg_cert_seen = false;
    a->reg_waiting = false;
    a->ecdh_ok = 0;
}

static void reg_finish(miot_auth_t *a)
{
    a->reg_waiting = false;
    if (!a->ecdh_ok || !a->reg_did_ready || (!a->reg_cert_seen && !a->reg_result_seen)) return;
    if (!a->port.save || !a->port.save(a->port.user, &a->id)) {
        alog(a, "REGISTER: identity save failed");
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    a->bound = 1;
    a->state = MIOT_AUTH_ST_IDLE;
    result_code(a, MIOT_AUTH_R_REG_OK);
    alog(a, "REGISTER COMPLETE: DID saved, cert=%d", (int)a->reg_cert_seen);
}

static void reg_check(miot_auth_t *a)
{
    if (!a->ecdh_ok || !a->reg_did_ready) return;
    if (a->reg_cert_seen) reg_finish(a);
    else if (a->reg_result_seen && !a->reg_waiting) {
        a->reg_waiting = true;
        a->reg_finish_ms = 0;
    }
}

static void reg_result(miot_auth_t *a)
{
    if (!a->ecdh_ok || (a->state != MIOT_AUTH_ST_REG_ENCDATA && a->state != MIOT_AUTH_ST_REG_CERT)) return;
    a->reg_result_seen = true;
    a->state = MIOT_AUTH_ST_REG_CERT;
    alog(a, "REGISTER: 0x13, DID ready=%d", (int)a->reg_did_ready);
    reg_check(a);
}

void miot_auth_set_did(miot_auth_t *a, const uint8_t *did, size_t len)
{
    if (!a || !did || !len || len > sizeof(a->id.did) || !a->ecdh_ok ||
        (a->state != MIOT_AUTH_ST_REG_ENCDATA && a->state != MIOT_AUTH_ST_REG_CERT)) return;
    size_t i = 0;
    while (i < len && did[i] == 0) i++;
    if (i == len) return;
    memset(a->id.did, 0, sizeof(a->id.did));
    memcpy(a->id.did, did, len);
    alog(a, "did set from 0x0013 (%uB)", (unsigned)len);
    a->reg_did_ready = true;
    reg_check(a);
}

void miot_auth_prepare(miot_auth_t *a)
{
    if (a->key_ready) return;
    if (miot_ecdh_keygen(a->pubkey64) == 0) {
        a->key_ready = 1;
        alog(a, "ECDH keypair ready");
    } else {
        alog(a, "ECDH keygen FAIL (crypto backend registered?)");
    }
}

static void register_start(miot_auth_t *a)
{
    miot_auth_prepare(a);
    if (!a->key_ready) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    a->state = MIOT_AUTH_ST_REG_PUBKEY;
    reg_reset(a);
    memset(a->id.did, 0, sizeof(a->id.did));
    memset(a->id.sign, 0, sizeof(a->id.sign));
    a->id.utc = 0;
    a->ag_expect = 0;
    send_device_info(a);

    a->reg_resend_tries = 1;
    a->reg_resend_at_ms = 1;
}

static void register_on_app_pubkey(miot_auth_t *a, const uint8_t *pk64)
{
    uint8_t secret[32];
    static const uint8_t zeros16[16] = { 0 };
    uint8_t out[64], devrand[16], body[32], mac[32];
    if (!a->key_ready || miot_ecdh_shared(pk64, secret) != 0 ||
        miot_hkdf_sha256(secret, 32, zeros16, 16, "mible-setup-info", 16, out, 64) != 0 ||
        !auth_random(a, devrand, 16)) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    memcpy(body, devrand, 16);
    memcpy(body + 16, zeros16, 16);
    if (miot_hmac_sha256(secret, 32, body, 32, mac) != 0) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    memcpy(a->shared, secret, 32);
    a->has_shared = 1;
    a->ecdh_ok = 1;

    memcpy(a->id.token, out, 12);
    memcpy(a->id.bind_key, out + 12, 16);
    memcpy(a->id.dev_key, out + 28, 16);

    ag_parcel(a, 0x03, a->pubkey64, 64);

    ag_parcel(a, 0x0D, devrand, 16);
    ag_parcel(a, 0x0C, mac, 32);
    alog(a, "REGISTER: pubkey + devRandom + devConfirm sent");
    a->state = MIOT_AUTH_ST_REG_ENCDATA;
}

static void register_on_encrypted_did(miot_auth_t *a, const uint8_t *d, size_t len)
{
    static const uint8_t iv12[12] = { 0x10,0x11,0x12,0x13,0x14,0x15,
                                      0x16,0x17,0x18,0x19,0x1a,0x1b };
    uint8_t out[88];
    if (!a->ecdh_ok || len != sizeof(out) + 4 ||
        miot_ccm_decrypt(a->id.dev_key, iv12, (const uint8_t *)"devID", 5, d, sizeof(out), out) != 0 ||
        !memcmp(out, (uint8_t[20]){0}, 20)) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    memcpy(a->id.did, out, 20);
    memcpy(a->id.sign, out + 20, 64);
    memcpy(&a->id.utc, out + 84, 4);
    a->reg_did_ready = true;
    alog(a, "REGISTER: encrypted DID received");
    reg_check(a);
}

static void register_on_cert(miot_auth_t *a, size_t len)
{
    a->reg_cert_seen = true;
    alog(a, "REGISTER: cert %uB", (unsigned)len);
    reg_check(a);
}

static void ra_on_data(miot_auth_t *a, const uint8_t *d, size_t len)
{
    if (a->state == MIOT_AUTH_ST_REG_PUBKEY && len == 64) {
        register_on_app_pubkey(a, d);
        return;
    }
    if (a->state == MIOT_AUTH_ST_REG_ENCDATA && len == 16) {
        a->state = MIOT_AUTH_ST_REG_CERT;
        return;
    }
    if ((a->state == MIOT_AUTH_ST_REG_CERT || a->state == MIOT_AUTH_ST_REG_ENCDATA) &&
        len == 92) {
        register_on_encrypted_did(a, d, len);
        return;
    }
    if ((a->state == MIOT_AUTH_ST_REG_CERT || a->state == MIOT_AUTH_ST_REG_ENCDATA) &&
        (len == 24 || len >= 160)) {
        register_on_cert(a, len);
        return;
    }
    if (len == 4 && d[0] == 0x13 && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        reg_result(a);
        return;
    }
    alog(a, "REGISTER: unhandled %uB (state=%d)", (unsigned)len, (int)a->state);
}

static void login_start(miot_auth_t *a)
{
    if (!a->bound) {
        result_code(a, MIOT_AUTH_R_LOGIN_FAIL);
        return;
    }
    memset(a->session, 0, sizeof(a->session));
    memset(a->conf, 0, sizeof(a->conf));
    a->state = MIOT_AUTH_ST_LOGIN_AWAIT_RAND;
    a->logged_in = 0;
    a->conf_pending = 0;
    alog(a, "CMD_LOGIN -> wait appRandom(0x0B)");

    if (a->mode == MIOT_AUTH_MODE_PSK || a->psk_state != MIOT_PSK_IDLE) {
        miot_auth_prepare(a);
        a->psk_ecdh_ok = 0;
        if (!a->key_ready) {
            auth_fail(a, MIOT_AUTH_R_LOGIN_FAIL);
            return;
        }
        ag_parcel(a, 0x03, a->pubkey64, 64);
        alog(a, "PSK LOGIN: dev pubkey(0x03) sent, wait app pubkey");
    }
}

static void login_on_app_random(miot_auth_t *a, const uint8_t *app_rand)
{
    memcpy(a->app_rand, app_rand, 16);
    if (!auth_random(a, a->dev_rand, 16)) {
        auth_fail(a, MIOT_AUTH_R_LOGIN_FAIL);
        return;
    }

    uint8_t salt[32];
    memcpy(salt, a->app_rand, 16);
    memcpy(salt + 16, a->dev_rand, 16);

    int psk = (a->mode == MIOT_AUTH_MODE_PSK) || (a->psk_ecdh_ok && a->bound);
    if ((psk && !a->psk_ecdh_ok) ||
        miot_hkdf_sha256(psk ? a->psk_key : a->id.token, psk ? 32 : 12, salt, 32,
                         psk ? k_psk_login_info : "mible-login-info",
                         psk ? sizeof(k_psk_login_info) - 1 : 16, a->session, 64) != 0) {
        auth_fail(a, MIOT_AUTH_R_LOGIN_FAIL);
        return;
    }

    uint8_t body[32];
    memcpy(body, a->dev_rand, 16);
    memcpy(body + 16, a->app_rand, 16);
    if (miot_hmac_sha256(a->session, 16, body, 32, a->conf) != 0) {
        auth_fail(a, MIOT_AUTH_R_LOGIN_FAIL);
        return;
    }

    ag_parcel(a, 0x0D, a->dev_rand, 16);

    a->conf_pending = 1;
    a->conf_tries = 0;
    a->conf_deadline_ms = 0;
    a->state = MIOT_AUTH_ST_LOGIN_SENT_CONF;
    alog(a, "LOGIN: devRandom(0x0D) sent, devConfirm staged (0x0C)");
}

static void login_send_conf(miot_auth_t *a)
{
    ag_parcel(a, 0x0C, a->conf, 32);
    a->conf_tries++;
    alog(a, "LOGIN: devConfirm sent (#%d)", a->conf_tries);
}

static void login_on_app_confirm(miot_auth_t *a, const uint8_t *d, size_t len)
{
    uint8_t rands[32], mac[32];
    memcpy(rands, a->app_rand, 16);
    memcpy(rands + 16, a->dev_rand, 16);
    if (!a->bound || (len != 16 && len != 32) ||
        miot_hmac_sha256(a->session + 16, 16, rands, 32, mac) != 0 || memcmp(d, mac, len) != 0) {
        alog(a, "LOGIN: app confirm MISMATCH (len=%u)", (unsigned)len);
        auth_fail(a, MIOT_AUTH_R_LOGIN_FAIL);
        return;
    }
    a->conf_pending = 0;
    a->logged_in = 1;
    a->state = MIOT_AUTH_ST_IDLE;
    result_code(a, MIOT_AUTH_R_LOGIN_OK);
    alog(a, "*** STD LOGIN COMPLETE (0x21 on 0x0010) ***");
}

static void psk_hex(const miot_auth_t *a, const char *tag, const uint8_t *d, size_t n)
{
    if (!a->psk_trace) return;
    char line[96];
    size_t p = 0;
    p += (size_t)snprintf(line + p, sizeof(line) - p, "[psk] %s %uB:", tag, (unsigned)n);
    for (size_t i = 0; i < n && p + 4 < sizeof(line); i++)
        p += (size_t)snprintf(line + p, sizeof(line) - p, " %02X", d[i]);
    printf("%s\n", line);
}

static bool psk_derive(miot_auth_t *a, const uint8_t secret[32])
{
    int relogin = a->bound;
    return miot_hkdf_sha256(secret, 32,
                     (const uint8_t *)(relogin ? k_psk_login_salt : k_psk_salt),
                     relogin ? sizeof(k_psk_login_salt) - 1 : sizeof(k_psk_salt) - 1,
                     relogin ? k_psk_login_info : k_psk_info,
                     relogin ? sizeof(k_psk_login_info) - 1 : sizeof(k_psk_info) - 1,
                     a->psk_key, 64) == 0;
}

static bool psk_make_sign(miot_auth_t *a)
{
    uint8_t body[80];
    size_t n;
    switch (a->psk_sign_variant) {
    case MIOT_PSK_SIGN_DEV_RAND:
        memcpy(body, a->psk_dev_rand, 16); n = 16;
        break;
    case MIOT_PSK_SIGN_SHARED_RAND:
        memcpy(body, a->shared, 32);
        memcpy(body + 32, a->psk_dev_rand, 16);
        memcpy(body + 48, a->psk_app_rand, 16);
        n = 64;
        break;
    case MIOT_PSK_SIGN_DEV_APP_RAND:
    default:
        memcpy(body, a->psk_dev_rand, 16);
        memcpy(body + 16, a->psk_app_rand, 16);
        n = 32;
        break;
    }
    if (miot_ecdsa_sign(body, n, a->psk_sign) != 0) {
        a->psk_sign_len = 0;
        return false;
    }
    a->psk_sign_len = 64;
    return true;
}

static bool psk_make_confirm(miot_auth_t *a, uint8_t out[32])
{
    uint8_t body[32];
    memcpy(body, a->psk_dev_rand, 16);
    memcpy(body + 16, a->psk_app_rand, 16);
    return miot_hmac_sha256(a->psk_key, 32, body, 32, out) == 0;
}

static void psk_send_handshake(miot_auth_t *a)
{
    uint8_t conf[32];
    if (!psk_make_sign(a) || !psk_make_confirm(a, conf)) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }

    if (!a->psk_start_len) send_device_info(a);
    ag_parcel(a, 0x0D, a->psk_dev_rand, 16);
    ag_parcel(a, 0x03, a->pubkey64, 64);
    ag_parcel(a, 0x0C, conf, 32);
    if (a->psk_sign_len == 64) ag_parcel(a, 0x04, a->psk_sign, 64);
    a->psk_state = MIOT_PSK_WAIT_SERVER_PUB;
    alog(a, "PSK: handshake sent (info/0D/03/0C%s)", a->psk_sign_len ? "/04" : "");
}

static void psk_on_app_pubkey(miot_auth_t *a, const uint8_t *pk64)
{
    uint8_t secret[32];
    miot_auth_prepare(a);
    if (!a->key_ready || miot_ecdh_shared(pk64, secret) != 0 || !psk_derive(a, secret)) {
        auth_fail(a, a->state == MIOT_AUTH_ST_LOGIN_AWAIT_RAND ? MIOT_AUTH_R_LOGIN_FAIL : MIOT_AUTH_R_REG_FAIL);
        return;
    }
    memcpy(a->shared, secret, 32);
    a->has_shared = 1;
    a->ecdh_ok = 1;
    a->psk_ecdh_ok = 1;

    if (a->state == MIOT_AUTH_ST_LOGIN_AWAIT_RAND) {
        alog(a, "PSK LOGIN: app pubkey received, keys ready");
        return;
    }

    if (!auth_random(a, a->psk_dev_rand, 16)) {
        auth_fail(a, MIOT_AUTH_R_REG_FAIL);
        return;
    }
    psk_send_handshake(a);
}

static void psk_on_start(miot_auth_t *a, const uint8_t *d, size_t len)
{
    a->psk_start_len = len > sizeof(a->psk_start) ? sizeof(a->psk_start) : len;
    memcpy(a->psk_start, d, a->psk_start_len);
    a->psk_state = MIOT_PSK_WAIT_START;
    a->logged_in = 0;
    alog(a, "PSK: start frame %uB captured (waiting app pubkey)", (unsigned)len);
    psk_hex(a, "start", d, a->psk_start_len);
    send_device_info(a);
}

static void psk_on_server_pub(miot_auth_t *a, const uint8_t *d, size_t len)
{
    memcpy(a->psk_server_pub, d, len > 16 ? 16 : len);
    a->psk_state = MIOT_PSK_WAIT_BIND;
    alog(a, "PSK: server pub received -> wait bind result");
}

static int psk_on_payload(miot_auth_t *a, const uint8_t *d, size_t len)
{
    psk_hex(a, "rx", d, len);

    if (len == 64) { psk_on_app_pubkey(a, d); return 1; }
    if (len == 16) {
        if (a->psk_state == MIOT_PSK_WAIT_START) {

            memcpy(a->psk_app_rand, d, 16);
            if (a->psk_ecdh_ok) psk_send_handshake(a);
        } else {
            psk_on_server_pub(a, d, len);
        }
        return 1;
    }
    if (len == 26 || len == 28) {
        if (a->psk_state == MIOT_PSK_IDLE || a->psk_state == MIOT_PSK_WAIT_START) {
            psk_on_start(a, d, len);
            return 1;
        }
    }
    if (len == 13 || (len == 4 && d[0] == 0x13)) {
        alog(a, "PSK: unsupported identity format, binding rejected");
        return 1;
    }
    return 0;
}

void miot_auth_set_mode(miot_auth_t *a, miot_auth_mode_t mode)
{
    a->mode = mode;
    if (mode == MIOT_AUTH_MODE_PSK) a->psk_state = MIOT_PSK_WAIT_START;
}

void miot_auth_set_psk_options(miot_auth_t *a, int trace, int sign_variant)
{
    a->psk_trace = trace;
    a->psk_sign_variant = sign_variant;
}

static void dispatch_payload(miot_auth_t *a, uint8_t pkg, const uint8_t *d, size_t len)
{

    if (a->mode == MIOT_AUTH_MODE_PSK) {

        if (a->state == MIOT_AUTH_ST_LOGIN_AWAIT_RAND && len == 64) {
            psk_on_app_pubkey(a, d);
            return;
        }

        if (a->state != MIOT_AUTH_ST_LOGIN_AWAIT_RAND &&
            a->state != MIOT_AUTH_ST_LOGIN_SENT_CONF) {
            if (!psk_on_payload(a, d, len))
                alog(a, "PSK: unhandled %uB (psk_state=%d)", (unsigned)len, (int)a->psk_state);
            return;
        }
    } else if (a->psk_state != MIOT_PSK_IDLE && psk_on_payload(a, d, len)) {
        return;
    }

    if (a->mode == MIOT_AUTH_MODE_AUTO && a->psk_state == MIOT_PSK_IDLE &&
        (len == 26 || len == 28) &&
        (a->state == MIOT_AUTH_ST_IDLE || a->state == MIOT_AUTH_ST_REG_PUBKEY)) {
        alog(a, "AUTO: PSK start frame detected -> switch to PSK chain");
        psk_on_payload(a, d, len);
        return;
    }

    if (a->state == MIOT_AUTH_ST_REG_PUBKEY ||
        a->state == MIOT_AUTH_ST_REG_ENCDATA ||
        a->state == MIOT_AUTH_ST_REG_CERT) {
        ra_on_data(a, d, len);
        return;
    }
    if (a->state == MIOT_AUTH_ST_LOGIN_AWAIT_RAND && pkg == 0x0B && len >= 16) {
        login_on_app_random(a, d);
        return;
    }
    if (a->state == MIOT_AUTH_ST_LOGIN_SENT_CONF && pkg == 0x0A) {
        login_on_app_confirm(a, d, len);
        return;
    }
    alog(a, "dispatch: no consumer (pkg=%u len=%u state=%d)",
         (unsigned)pkg, (unsigned)len, (int)a->state);
}

static void on_ch_data(miot_auth_t *a, uint8_t seq, const uint8_t *d, size_t len)
{

    if (a->mode == MIOT_AUTH_MODE_PSK) { psk_on_payload(a, d, len); return; }
    if (a->psk_state != MIOT_PSK_IDLE && psk_on_payload(a, d, len)) return;

    if (a->state == MIOT_AUTH_ST_REG_PUBKEY && len == 64) { ra_on_data(a, d, len); return; }
    if (a->state == MIOT_AUTH_ST_REG_ENCDATA && len == 16) { ra_on_data(a, d, len); return; }
    if (a->state == MIOT_AUTH_ST_REG_CERT && len == 24)    { ra_on_data(a, d, len); return; }

    if ((a->state == MIOT_AUTH_ST_LOGIN_AWAIT_RAND && seq == 0x0B && len >= 16) ||
        (a->state == MIOT_AUTH_ST_LOGIN_SENT_CONF && seq == 0x0A && len >= 16)) {
        dispatch_payload(a, seq, d, len);
        return;
    }
    alog(a, "ch data seq=%u len=%u unhandled (state=%d)", (unsigned)seq,
         (unsigned)len, (int)a->state);
}

static void mng_offer(miot_auth_t *a)
{
    uint8_t mtu[6] = { 0, 0, 0x04, 0x00, 0x06, 0x12 };
    n19(a, mtu, sizeof(mtu));
}

static void mng_test_reply(miot_auth_t *a)
{
    uint8_t t[4 + 16];
    t[0] = 0x00; t[1] = 0x00; t[2] = 0x05; t[3] = 0x01;
    memset(t + 4, 18, 16);
    n19(a, t, sizeof(t));
    a->chan_ready = 1;
    alog(a, "channel READY (mng_ack test 16x0x12 sent)");

    a->info_sent = 0;
    a->info_at_ms = 0;
}

void miot_auth_on_0019(miot_auth_t *a, const uint8_t *d, size_t len)
{
    a->mng_retries_left = 0;
    psk_hex(a, "0019", d, len);

    if (len >= 3 && d[0] == 0x00 && d[1] == 0x00) {
        uint8_t type = d[2];
        if (type == 0x00 && len >= 6) {
            a->reg_finish_ms = 0;
            a->ag_pkg = d[3];
            a->ag_expect = d[4];
            a->ag_got = 0;
            a->ag_len = 0;
            if (a->state == MIOT_AUTH_ST_REG_PUBKEY && a->ag_pkg == 0x03 && a->ag_expect == 4) {
                a->reg_resend_at_ms = 0;
                a->info_sent = 1;
                a->info_at_ms = 0;
            }
            ag_ack(a, 0x01);
            return;
        }
        if (type == 0x01 && len >= 4) {

            return;
        }
        if (type == 0x02 && len >= 4) {
            dispatch_payload(a, d[3], d + 4, len - 4);
            return;
        }
        if (type == 0x03) return;
        if (type == 0x05) {
            uint8_t code = (len >= 4) ? d[3] : 0xFF;
            if (code == 0x00 && !a->chan_ready) mng_test_reply(a);
            else if (code == 0x01) {

                if (!a->info_sent) { a->info_sent = 1; a->info_at_ms = 0; send_device_info(a); }
            }
            return;
        }
        if (type == 0x04) {
            uint8_t code = (len >= 4) ? d[3] : 0xFF;
            if (code == 0x01) mng_test_reply(a);
            return;
        }

    }

    if (len >= 2 && d[1] == 0x00 && d[0] >= 1 && d[0] <= 64 && a->ag_expect > 0) {
        size_t chunk = len - 2;
        if (a->state == MIOT_AUTH_ST_REG_CERT || a->state == MIOT_AUTH_ST_REG_ENCDATA) {
            if (d[0] <= a->ag_got) return;
            if (d[0] != a->ag_got + 1 || d[0] > a->ag_expect || !chunk) {
                alog(a, "REGISTER: fragment gap got=%u next=%u", a->ag_got, d[0]);
                return;
            }
        }
        if (a->ag_len + chunk > sizeof(a->ag_buf)) {
            a->ag_len = 0; a->ag_got = 0; a->ag_expect = 0;
            return;
        }
        memcpy(a->ag_buf + a->ag_len, d + 2, chunk);
        a->ag_len += chunk;
        a->ag_got++;

        if (d[0] < a->ag_expect) return;
        a->ag_expect = 0;
        ag_ack(a, 0x00);
        dispatch_payload(a, a->ag_pkg, a->ag_buf, a->ag_len);
        return;
    }

    if (len >= 4 && d[0] == 0x00 && d[1] == 0x00) {
        uint8_t cmd = d[2], seq = d[3];
        if (cmd == 0x02) { on_ch_data(a, seq, d + 4, len - 4); return; }
        if (cmd == 0x03) return;
        if (cmd == 0x05) { n19(a, d, len); return; }

        return;
    }

    if (a->state == MIOT_AUTH_ST_REG_PUBKEY && len == 64) {
        ra_on_data(a, d, len);
        return;
    }
    alog(a, "0019 unhandled %uB (state=%d)", (unsigned)len, (int)a->state);
}

void miot_auth_on_0010(miot_auth_t *a, const uint8_t *d, size_t len)
{
    a->mng_retries_left = 0;
    psk_hex(a, "0010", d, len);
    if (len == 1 && d[0] == MIOT_AUTH_CMD_MTU) {

        mng_offer(a);
        if (!a->bound && a->state == MIOT_AUTH_ST_IDLE) {
            a->mng_retries_left = 2;
            a->mng_retry_at_ms = 0;
        }
        a->chan_ready = 0;
        alog(a, "a4 -> mng(code=0) num=6 dmtu=18");
        return;
    }
    if (len == 4 && d[0] == MIOT_AUTH_CMD_LOGIN && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        login_start(a);
        return;
    }
    if (len == 4 && (d[0] & 0x7F) == 0x22 && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        if (a->bound) {
            alog(a, "REGISTER: unbind locally before adding again");
            send_device_info(a);
            return;
        }
        alog(a, "CMD_REGISTER(0x%02X) -> register flow", d[0]);
        register_start(a);
        return;
    }
    if (len == 4 && d[0] == 0x15 && d[1] == 0 && d[2] == 0 && d[3] == 0) {

        alog(a, "CMD 0x15 ignored (upstream-proven ordering)");
        return;
    }
    if (len == 4 && d[0] == 0x13 && d[1] == 0 && d[2] == 0 && d[3] == 0) {
        reg_result(a);
        return;
    }
}

void miot_auth_poll(miot_auth_t *a, uint32_t now_ms)
{
    if (a->reg_waiting && a->state == MIOT_AUTH_ST_REG_CERT && !a->ag_expect) {
        if (!a->reg_finish_ms) a->reg_finish_ms = now_ms + 500;
        else if ((int32_t)(now_ms - a->reg_finish_ms) >= 0) reg_finish(a);
    }
    if (a->mng_retries_left && !a->chan_ready && !a->bound && a->state == MIOT_AUTH_ST_IDLE) {
        if (!a->mng_retry_at_ms) {
            a->mng_retry_at_ms = now_ms + 350;
        } else if ((int32_t)(now_ms - a->mng_retry_at_ms) >= 0) {
            --a->mng_retries_left;
            a->mng_retry_at_ms = now_ms + 700;
            mng_offer(a);
            alog(a, "A4 mng retry");
        }
    }

    if (a->chan_ready && !a->info_sent) {
        if (a->info_at_ms == 0) {
            a->info_at_ms = now_ms + 250;
        } else if ((int32_t)(now_ms - a->info_at_ms) >= 0) {
            a->info_sent = 1;
            a->info_at_ms = 0;
            alog(a, "device info fired (fallback 250ms, no echo)");
            send_device_info(a);
        }
    }

    if (a->state == MIOT_AUTH_ST_REG_PUBKEY && a->reg_resend_at_ms) {
        if (a->reg_resend_at_ms == 1) {
            a->reg_resend_at_ms = now_ms + 150;
        } else if ((int32_t)(now_ms - a->reg_resend_at_ms) >= 0) {
            if (a->reg_resend_tries < 4) {
                a->reg_resend_tries++;
                a->reg_resend_at_ms = now_ms + 400;
                alog(a, "device info RESEND #%d (no app pubkey yet)",
                     a->reg_resend_tries - 1);
                send_device_info(a);
            } else {
                a->reg_resend_at_ms = 0;
            }
        }
    }

    if (a->state != MIOT_AUTH_ST_LOGIN_SENT_CONF || !a->conf_pending) return;
    if (a->conf_tries >= 4) { a->conf_pending = 0; return; }

    if (a->conf_deadline_ms == 0) {
        a->conf_deadline_ms = now_ms + 120;
        return;
    }
    if ((int32_t)(now_ms - a->conf_deadline_ms) >= 0) {
        login_send_conf(a);
        a->conf_deadline_ms = now_ms + 400;
    }
}

void miot_auth_init(miot_auth_t *a, const miot_auth_port_t *port)
{
    memset(a, 0, sizeof(*a));
    a->port = *port;
    a->mode = MIOT_AUTH_MODE_AUTO;
    a->psk_state = MIOT_PSK_IDLE;
    a->psk_sign_variant = MIOT_PSK_SIGN_DEV_APP_RAND;
    if (a->port.load) {
        if (a->port.load(a->port.user, &a->id)) a->bound = 1;
        else memset(&a->id, 0, sizeof(a->id));
    }
}

void miot_auth_on_disconnect(miot_auth_t *a)
{
    if (!a->bound && a->ecdh_ok) {
        alog(a, "REGISTER incomplete: result=%d did=%d cert=%d got=%u/%u",
             a->reg_result_seen, a->reg_did_ready, a->reg_cert_seen, a->ag_got, a->ag_expect);
        memset(a->id.did, 0, sizeof(a->id.did));
    }
    reg_reset(a);
    a->mng_retries_left = 0;
    a->mng_retry_at_ms = 0;
    a->logged_in = 0;
    a->state = MIOT_AUTH_ST_IDLE;
    a->conf_pending = 0;
    a->ag_len = 0;
    a->ag_expect = 0;
    a->ag_got = 0;
    a->chan_ready = 0;
    a->info_sent = 0;
    a->info_at_ms = 0;
    a->reg_resend_tries = 0;
    a->reg_resend_at_ms = 0;
    a->tx_n = 0;
    a->tx_i = 0;
    memset(a->session, 0, sizeof(a->session));
    memset(a->conf, 0, sizeof(a->conf));
    memset(a->shared, 0, sizeof(a->shared));
    a->has_shared = 0;
    a->psk_ecdh_ok = 0;
    memset(a->psk_key, 0, sizeof(a->psk_key));
    memset(a->psk_sign, 0, sizeof(a->psk_sign));
    if (!a->bound) {
        memset(a->id.token, 0, sizeof(a->id.token));
        memset(a->id.bind_key, 0, sizeof(a->id.bind_key));
        memset(a->id.dev_key, 0, sizeof(a->id.dev_key));
        memset(a->id.sign, 0, sizeof(a->id.sign));
        a->id.utc = 0;
    }
    a->psk_state = (a->mode == MIOT_AUTH_MODE_PSK) ? MIOT_PSK_WAIT_START : MIOT_PSK_IDLE;
    a->psk_sign_len = 0;
    a->psk_start_len = 0;
    memset(a->psk_app_rand, 0, sizeof(a->psk_app_rand));
}
