#pragma once
#include <stdint.h>
#include <cassert>
#include <vector>
enum hid_report_type_t { HID_REPORT_TYPE_INPUT = 1, HID_REPORT_TYPE_OUTPUT, HID_REPORT_TYPE_FEATURE };
extern "C" uint16_t tud_hid_get_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t*, uint16_t);
extern "C" void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, const uint8_t*, uint16_t);
extern "C" const uint8_t* tud_hid_descriptor_report_cb(uint8_t);
using tusb_desc_device_t = uint16_t[14];
constexpr int TUSB_DESC_DEVICE = 1, CFG_TUD_ENDPOINT0_SIZE = 64;
#define TUD_CONFIG_DESCRIPTOR(...) 9
#define TUD_HID_DESCRIPTOR(...) 9
inline bool mounted = false, ready = true, installed = false;
inline std::vector<uint8_t> sent;
inline bool tud_mounted() { assert(installed); return mounted; }
inline bool tud_disconnect() { assert(installed); mounted = false; return true; }
inline bool tud_hid_ready() { return ready; }
inline bool tud_hid_report(uint8_t id, const void* data, uint16_t size) {
    assert(mounted && ready && data && size);
    sent.push_back(id);
    return true;
}
