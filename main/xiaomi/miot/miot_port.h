#ifndef MIOT_PORT_H
#define MIOT_PORT_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_LOG_ERROR 0
#define MIOT_LOG_WARN  1
#define MIOT_LOG_INFO  2

typedef struct miot_port {

    int (*send_notify)(void *user, const uint8_t *data, size_t len);

    uint32_t (*time_now)(void *user);

    int (*random)(void *user, uint8_t *out, size_t len);

    void (*log)(void *user, int level, const char *tag, const char *fmt, ...);

    void *user;
} miot_port_t;

#ifdef __cplusplus
}
#endif
#endif
