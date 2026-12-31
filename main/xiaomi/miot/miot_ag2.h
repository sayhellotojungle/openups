#ifndef MIOT_AG2_H
#define MIOT_AG2_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_AG2_RX_CAP     512
#define MIOT_AG2_TX_CHUNK   18

typedef struct miot_ag2 {

    uint8_t  rx[MIOT_AG2_RX_CAP];
    size_t   rx_len;
    uint8_t  rx_expect;
    uint8_t  rx_got;

    void (*send)(void *user, const uint8_t *frame, size_t len);
    void (*on_frame)(void *user, const uint8_t *k61, size_t n);
    void *user;
} miot_ag2_t;

void miot_ag2_init(miot_ag2_t *a);

void miot_ag2_rx(miot_ag2_t *a, const uint8_t *d, size_t len);

int miot_ag2_send(miot_ag2_t *a, const uint8_t *k, size_t n);

#ifdef __cplusplus
}
#endif
#endif
