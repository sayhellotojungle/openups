#ifndef MIOT_CRYPTO_H
#define MIOT_CRYPTO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct miot_crypto_ops {
    void *ctx;

    int (*hmac_sha256)(void *ctx, const uint8_t *key, size_t klen,
                       const uint8_t *data, size_t dlen, uint8_t out[32]);

    int (*aes_ccm)(void *ctx, int enc, const uint8_t key[16], const uint8_t nonce[12],
                   const uint8_t *aad, size_t aad_len,
                   const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[4]);

    int (*ecdh_keygen)(void *ctx, uint8_t pubkey64[64]);

    int (*ecdh_shared)(void *ctx, const uint8_t app_pubkey64[64], uint8_t secret[32]);

    int (*ecdsa_sign)(void *ctx, const uint8_t *msg, size_t len, uint8_t sig64[64]);
} miot_crypto_ops_t;

void miot_crypto_set_ops(const miot_crypto_ops_t *ops);

void miot_rc4(const uint8_t *key, size_t klen, const uint8_t *in, uint8_t *out, size_t len);

void miot_mix_a(const uint8_t m[6], uint16_t pid, uint8_t k[8]);
void miot_mix_b(const uint8_t m[6], uint16_t pid, uint8_t k[8]);

int miot_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                     const uint8_t *salt, size_t salt_len,
                     const char *info, size_t info_len,
                     uint8_t *out, size_t out_len);

int miot_hmac_sha256(const uint8_t *key, size_t klen,
                     const uint8_t *data, size_t dlen, uint8_t out[32]);
int miot_ecdh_keygen(uint8_t pubkey64[64]);
int miot_ecdh_shared(const uint8_t app_pubkey64[64], uint8_t secret[32]);

int miot_ecdsa_sign(const uint8_t *msg, size_t len, uint8_t sig64[64]);

int miot_ecdsa_available(void);

int miot_spec_frame_encrypt(const uint8_t key[16], const uint8_t iv[4], uint16_t seq,
                            const uint8_t *pt, size_t len, uint8_t *out);
int miot_spec_frame_decrypt(const uint8_t key[16], const uint8_t iv[4], uint16_t seq,
                            const uint8_t *in, size_t len, uint8_t *pt  );

int miot_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[12],
                     const uint8_t *aad, size_t aad_len,
                     const uint8_t *pt, size_t len, uint8_t *out);

int miot_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[12],
                     const uint8_t *aad, size_t aad_len,
                     const uint8_t *in, size_t len, uint8_t *pt);

#ifdef __cplusplus
}
#endif
#endif
