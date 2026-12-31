#ifndef MIOT_SPEC_H
#define MIOT_SPEC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIOT_TYPE_BOOL   0u
#define MIOT_TYPE_U8     1u
#define MIOT_TYPE_I8     2u
#define MIOT_TYPE_U16    3u
#define MIOT_TYPE_I16    4u
#define MIOT_TYPE_U32    5u
#define MIOT_TYPE_I32    6u
#define MIOT_TYPE_U64    7u
#define MIOT_TYPE_I64    8u
#define MIOT_TYPE_FLOAT  9u

#define MIOT_TYPE_STRING 10u

#define MIOT_OP_SET         0x00
#define MIOT_OP_SET_REPLY   0x01
#define MIOT_OP_GET         0x02
#define MIOT_OP_GET_REPLY   0x03
#define MIOT_OP_PROP_CHANGED 0x04
#define MIOT_OP_ACTION      0x05
#define MIOT_OP_ACTION_REPLY 0x06
#define MIOT_OP_EVENT       0x07
#define MIOT_OP_VERSION_XCH 0xF0

#define MIOT_SPEC_VER       2u

#define MIOT_SPEC_MAX_ARGS  12

#define MIOT_SPEC_MAX_STR   128

typedef struct miot_spec_value {
    uint8_t  siid;
    uint16_t piid;
    uint8_t  type;
    uint16_t result;
    union {
        uint8_t  u8;
        uint16_t u16;
        uint32_t u32;
        int32_t  i32;
        float    f;
        char     str[MIOT_SPEC_MAX_STR + 1];
    } val;
} miot_spec_value_t;

typedef struct miot_spec_packet {
    uint8_t  op;
    uint16_t tid;
    uint8_t  siid;
    uint16_t piid;
    uint16_t resp_code;
    uint8_t  argc;
    miot_spec_value_t args[MIOT_SPEC_MAX_ARGS];
} miot_spec_packet_t;

 int miot_spec_build_set_reply(uint16_t tid, const miot_spec_value_t *res, size_t count,
                              uint8_t *out, size_t cap);

int miot_spec_build_get_reply(uint16_t tid, const miot_spec_value_t *vals, size_t count,
                              uint8_t *out, size_t cap);

int miot_spec_build_props_changed(uint16_t tid, const miot_spec_value_t *props, size_t count,
                                  uint8_t *out, size_t cap);

int miot_spec_build_action_reply(uint16_t tid, uint16_t resp_code,
                                 uint8_t *out, size_t cap);

int miot_spec_build_action_reply_ex(uint16_t tid, uint16_t resp_code,
                                    const miot_spec_value_t *outs, size_t count,
                                    uint8_t *out, size_t cap);

int miot_spec_build_event(uint16_t tid, uint8_t siid, uint16_t eiid,
                          const miot_spec_value_t *args, size_t argc,
                          uint8_t *out, size_t cap);

int miot_spec_build_version_reply(uint16_t tid, uint8_t *out, size_t cap);

int miot_spec_parse(const uint8_t *in, size_t len, miot_spec_packet_t *out);

size_t miot_spec_encode_value(const miot_spec_value_t *v, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
