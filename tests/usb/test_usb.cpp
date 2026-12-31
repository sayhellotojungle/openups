#include "ups_hid_service.h"
#include "tinyusb.h"
#include "event_bus.h"
#include "runtime.h"
#include <cstring>
#include <cassert>

static uint32_t readReport(uint8_t id, uint16_t size, hid_report_type_t type = HID_REPORT_TYPE_FEATURE) {
    uint8_t data[5]{};
    assert(tud_hid_get_report_cb(0, id, type, data, 5) == size);
    assert(data[size] == 0);
    uint32_t result = 0;
    while (size) result = (result << 8) | data[--size];
    return result;
}

int main() {
    UPS_HID_Service service, other;
    auto& bus = EventBus::getInstance();
    service.setDefaultSOH(75);
    service.setBatteryConfig(4, 3750, 2000);
    char serial[] = "ABCD";
    service.setDeviceIdentifier(serial);
    serial[0] = 'X';
    failInstall = true;
    assert(!service.begin() && !installed);
    failInstall = false;
    assert(service.begin() && service.begin() && !other.begin());
    const auto& desc = installedConfig.descriptor;
    assert((*desc.device)[7] == 0x051D && (*desc.device)[8] == 0x0002);
    assert(desc.string_count == 4 && !std::strcmp(desc.string[3], "ABCD"));
    assert(tud_hid_descriptor_report_cb(0)[1] == 0x84 && !tud_hid_descriptor_report_cb(1));
    assert(readReport(14, 4) == 1500);
    System_Global_State state{};
    auto& b = state.bms;
    b.soc = 50.9f;
    b.soh = 90;
    b.temperature = 60;
    b.is_connected = true;
    b.capacity_remaining = 900;
    b.cycle_count = 18;
    b.current = -450;
    b.voltage = 15239;
    nowMs = 1000;
    service.update(state);
    assert(!service.isConnected());
    assert(readReport(1, 1) == 2 && readReport(2, 1) == 3 && readReport(3, 1) == 1);
    assert(readReport(4, 2) == 19 && readReport(6, 1) == 1 && readReport(7, 1) == 10);
    assert(readReport(10, 2) == 1500 && readReport(11, 2) == 1523);
    assert(readReport(12, 4) == 900 && readReport(13, 2) == 7200);
    assert(readReport(14, 4) == 1800 && readReport(15, 4) == 20);
    assert(readReport(16, 1) == 1 && readReport(17, 4) == 100);
    assert(readReport(22, 1) == 0 && readReport(23, 4) == 2000 && readReport(24, 1) == 1);
    assert(readReport(255, 0) == 0 && readReport(5, 0) == 0);
    assert(readReport(1, 0, HID_REPORT_TYPE_INPUT) == 0 && readReport(7, 0, HID_REPORT_TYPE_OUTPUT) == 0);
    for (int id : {4, 7, 10, 11, 12, 13}) {
        const int size = id == 7 ? 1 : id == 12 ? 4 : 2;
        assert(readReport(id, size, HID_REPORT_TYPE_INPUT) == readReport(id, size));
    }
    uint8_t bytes[2] = {0, 255};
    assert(tud_hid_get_report_cb(0, 12, HID_REPORT_TYPE_FEATURE, bytes, 1) == 1);
    assert(bytes[0] == 0x84 && bytes[1] == 255);
    tud_hid_set_report_cb(0, 12, HID_REPORT_TYPE_FEATURE, bytes, 2);
    assert(readReport(12, 4) == 900);
    service.setCapacityMode(255);
    assert(readReport(22, 1) == 1 && readReport(23, 4) == 30000);
    assert(readReport(14, 4) == 27000 && readReport(12, 4) == 13500);
    service.setCapacityMode(2);
    assert(readReport(14, 4) == 100 && readReport(12, 4) == 50);
    assert(readReport(15, 4) == 1 && readReport(17, 4) == 5);
    mounted = true;
    ready = false;
    nowMs = 4000;
    service.update(state);
    assert(service.isConnected() && sent.empty());
    ready = true;
    for (nowMs = 4000; nowMs <= 20000; nowMs += 500) service.update(state);
    assert((sent == std::vector<uint8_t>{12, 13, 7, 11, 12}));
    b.soc = 2;
    b.soh = 59;
    b.temperature = 61;
    b.current = 5;
    state.power.ac_present = true;
    nowMs += 1000;
    service.update(state);
    assert(readReport(7, 1) == 0xFD && readReport(13, 2) == 1800);
    assert(sent.size()==6 && sent.back()==7);
    state.power.ac_present=false;
    ready=false;
    ++nowMs;
    service.update(state);
    assert(sent.size()==6 && readReport(7,1)==0xF9);
    ready=true;
    ++nowMs;
    service.update(state);
    assert(sent.size()==7 && sent.back()==7);
    b.current = -6;
    b.cycle_count = UINT32_MAX;
    nowMs += 1000;
    service.update(state);
    assert(readReport(4, 2) == UINT16_MAX && readReport(13, 2) == UINT16_MAX);
    b.soh = 0;
    nowMs += 1000;
    service.update(state);
    assert(!(readReport(7, 1) & 32));
    Configuration cfg{};
    std::strcpy(cfg.identifier, "5678");
    bus.publish(EVT_CONFIG_UPS_CHANGED, &cfg);
    nowMs = UINT32_MAX - 200;
    service.update(state);
    assert(!installed && !service.isConnected());
    nowMs += 999;
    service.update(state);
    assert(!installed);
    ++nowMs;
    service.update(state);
    assert(installed && !std::strcmp(desc.string[3], "5678") && readReport(22, 1) == 0);
    service.end();
    assert(!installed && readReport(7, 0) == 0);
    assert(other.begin());
    other.end();
}
