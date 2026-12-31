#include "SHTC3_Protocol.h"
#include "XiaomiBeaconBridge.h"
#include "miot_ag2.h"
#include "miot_beacon.h"
#include "miot_device.h"
#include <cassert>
#include <cstring>
#include <cstdio>
#include <vector>

static uint8_t crc(uint16_t word) {
    unsigned val = (word ^ 0xff00u) << 8;
    for (int bit = 23; bit >= 8; --bit) {
        if (val & (1u << bit)) val ^= 0x131u << (bit - 8);
    }
    return val;
}

static void checkWord(const uint8_t* data, uint16_t expected) {
    assert((data[0] << 8 | data[1]) == expected);
    assert(data[2] == crc(expected));
}

static void sensor() {
    const auto data = shtc3_sim::encode(20, 70);
    for (auto cmd : {0x7ca2, 0x7866, 0x6458, 0x609c}) {
        const auto r = data.select(cmd);
        assert(r.length == 6);
        checkWord(r.bytes, 24341);
        checkWord(r.bytes + 3, 45874);
    }
    for (auto cmd : {0x5c24, 0x58e0, 0x44de, 0x401a}) {
        const auto r = data.select(cmd);
        assert(r.length == 6);
        checkWord(r.bytes, 45874);
        checkWord(r.bytes + 3, 24341);
    }
    const auto id = data.select(0xefc8);
    assert(id.length == 3);
    checkWord(id.bytes, 0x0807);
    assert(data.select(0x3517).length == 0);
    const auto limits = shtc3_sim::encode(-50, 120).select(0x7ca2);
    checkWord(limits.bytes, 1872);
    checkWord(limits.bytes + 3, 65535);
    const auto other = shtc3_sim::encode(150, -1).select(0x7866);
    checkWord(other.bytes, 63662);
    checkWord(other.bytes + 3, 0);
}

static void beacon() {
    miot_beacon_cfg_t cfg{0x520b, {1,2,3,4,5,6}, {}};
    uint8_t buf[16];
    assert(miot_beacon_frame_hello(&cfg, 0x103, 2, buf, 15) == -3);
    assert(miot_beacon_frame_hello(&cfg, 0x103, 2, buf, 16) == 16);
    const uint8_t hello[] = {0x70,0x28,0x0b,0x52,3,1,2,3,4,5,6,0x11,0x11,0x10,1,0};
    assert(!memcmp(buf, hello, sizeof(hello)));
    miot_adv_info_t info{};
    assert(miot_adv_parse(buf, 10, &info) < 0);
    assert(miot_adv_parse(buf, 16, &info) == 0);
    assert(info.pid == cfg.pid && info.auth_mode == 2 && info.objs_len == 4);
    assert(miot_beacon_obj_f32(buf, 0x4801, 20.f) == 7);
    const uint8_t temp[] = {1,0x48,4,0,0,0xa0,0x41};
    assert(!memcmp(buf, temp, sizeof(temp)));
    for (int event : {0x560c, 0x560d, 0x560e}) {
        assert(miot_beacon_obj_u8(buf, event, 1) == 4);
        assert(buf[0] == (event & 255) && buf[1] == 0x56 && buf[2] == 1 && buf[3] == 1);
    }
}

static void transport() {
    miot_ag2_t tx{}, rx{};
    miot_ag2_init(&tx);
    miot_ag2_init(&rx);
    std::vector<uint8_t> result;
    tx.user = &rx;
    tx.send = [](void* arg, const uint8_t* data, size_t n) {
        assert(n <= 20);
        miot_ag2_rx(static_cast<miot_ag2_t*>(arg), data, n);
    };
    rx.user = &result;
    rx.on_frame = [](void* arg, const uint8_t* data, size_t n) {
        static_cast<std::vector<uint8_t>*>(arg)->assign(data, data + n);
    };
    for (int n : {1, 18, 19, 36, 244, 512}) {
        std::vector<uint8_t> payload(n);
        for (int i = 0; i < n; ++i) payload[i] = i;
        assert(miot_ag2_send(&tx, payload.data(), n) == 0);
        assert(result == payload);
    }
}

static void session() {
    miot_auth_t auth{};
    miot_auth_port_t port{};
    port.load = [](void*, miot_auth_identity_t* id) {
        id->pid = 0x520b;
        id->did[0] = 42;
        return true;
    };
    miot_auth_init(&auth, &port);
    assert(miot_auth_is_bound(&auth));
    assert(!miot_auth_is_logged_in(&auth));
    auth.logged_in = 1;
    auth.ag_expect = 2;
    miot_auth_on_disconnect(&auth);
    assert(!miot_auth_is_logged_in(&auth) && !auth.ag_expect);
    assert(miot_auth_is_bound(&auth) && auth.id.did[0] == 42);
    assert(auth.state == MIOT_AUTH_ST_IDLE);
}

static int dump_log_calls;
static void count_log(void*, int, const char*, const char*, ...) { ++dump_log_calls; }

static void device_dump() {
    // M4 回归：设备层 hex dump 循环在长帧下的判界（rx 32B 窗、dump_hex 16B 行分片），ASan 全程盯防
    miot_port_t port{};
    port.log = count_log;
    miot_device_t dev{};
    miot_device_init(&dev, &port);
    uint8_t junk[128];
    memset(junk, 0xA5, sizeof(junk));
    miot_device_on_rx(&dev, junk, 64);   // 64B：dump 截到 32B 窗并加 "..."
    miot_device_on_rx(&dev, junk, 33);   // 33B：恰越 32B dump 窗
    miot_device_dispatch_plain(&dev, junk, sizeof(junk));   // 头非法→parse fail + dump_hex 8 行×16B
    assert(dump_log_calls >= 10);
}

int main() {
    sensor();
    beacon();
    transport();
    session();
    device_dump();
    puts("Xiaomi protocol tests passed");
}
