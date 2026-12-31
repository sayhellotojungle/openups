#ifndef MIOT_PROPS_H
#define MIOT_PROPS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "miot_spec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_PROP_R   1u
#define MIOT_PROP_RW  3u

struct miot_prop;
typedef void (*miot_on_set_fn)(const struct miot_prop *p);

typedef struct miot_prop {
    uint8_t        siid;
    uint16_t       piid;
    uint8_t        type;
    uint8_t        rw;
    uint8_t        size;
    void          *ptr;
    int32_t        min, max;
    miot_on_set_fn on_set;
    const char    *name;
} miot_prop_t;

size_t miot_props_encode(const miot_prop_t *p, uint8_t *out, size_t cap);
bool   miot_props_apply(miot_prop_t *p, uint8_t vtype, const uint8_t *v, uint8_t vlen);
miot_prop_t *miot_props_find(miot_prop_t *tbl, size_t cnt, uint8_t siid, uint16_t piid);

#ifdef __cplusplus
}
#endif
#endif
