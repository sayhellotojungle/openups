#include "ups_hid_service.h"
#include "ups_hid_descriptor.h"
#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include "debug.h"
#include "event_bus.h"
#include "runtime.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tusb.h"

namespace {
constexpr tusb_desc_device_t device = {
    sizeof(tusb_desc_device_t), TUSB_DESC_DEVICE, 0x0200, 0, 0, 0, CFG_TUD_ENDPOINT0_SIZE,
    0x051D, 0x0002, 0x0100, 1, 2, 3, 1
};
constexpr uint8_t configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN, 0, 100),
    TUD_HID_DESCRIPTOR(0, 0, HID_ITF_PROTOCOL_NONE, sizeof(ups_hid::descriptor), 0x81, 8, 10)
};
char serial[5] = "0000";
const char* strings[] = {"\x09\x04", "OpenCommunity", "UPS", serial};
constexpr uint8_t rotation[] = {HID_PD_REMAININGCAPACITY, HID_PD_RUNTIMETOEMPTY,
                                HID_PD_PRESENTSTATUS, HID_PD_VOLTAGE};

struct Report {
    uint32_t value;
    uint8_t size;
    bool input;
};
Report reports[HID_PD_CPCTYGRANULARITY2 + 1]{};
std::mutex stateLock;
std::mutex driverLock;
UPS_HID_Service* owner = nullptr;

uint32_t capacity(double value) {
    if (!(value > 0)) return 0;
    return static_cast<uint32_t>(std::min(value, 1048544.0));
}

void copyIdentifier(char (&dest)[5], const char* source) {
    std::memcpy(dest, source && strnlen(source, 5) == 4 ? source : "0000", 5);
}
}

extern "C" const uint8_t* tud_hid_descriptor_report_cb(uint8_t instance) {
    return instance == 0 ? ups_hid::descriptor : nullptr;
}

extern "C" uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t id, hid_report_type_t type,
                                         uint8_t* buffer, uint16_t length) {
    if (instance || !buffer || id >= std::size(reports) ||
        (type != HID_REPORT_TYPE_FEATURE && type != HID_REPORT_TYPE_INPUT)) return 0;
    std::lock_guard guard(stateLock);
    const auto& report = reports[id];
    if (!owner || (type == HID_REPORT_TYPE_INPUT && !report.input)) return 0;
    length = std::min<uint16_t>(length, report.size);
    for (unsigned i = 0; i < length; ++i) buffer[i] = report.value >> (8 * i);
    return length;
}

extern "C" void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, const uint8_t*, uint16_t) {}

UPS_HID_Service::~UPS_HID_Service() {
    end();
}

void UPS_HID_Service::setBatteryConfig(uint8_t series, uint16_t nominal, uint32_t design) {
    std::lock_guard guard(stateLock);
    config.series = series;
    config.nominal = nominal;
    config.design = design;
    if (owner == this) refresh();
}

void UPS_HID_Service::setCapacityMode(uint8_t mode) {
    std::lock_guard guard(stateLock);
    config.mode = mode <= 2 ? mode : 1;
    if (owner == this) refresh();
}

void UPS_HID_Service::setDefaultSOH(float soh) {
    std::lock_guard guard(stateLock);
    config.defaultSoh = soh >= 0 ? std::min(soh, 100.0f) : 0;
    if (owner == this) refresh();
}

void UPS_HID_Service::setDeviceIdentifier(const char* identifier) {
    std::lock_guard guard(stateLock);
    copyIdentifier(config.identifier, identifier);
    if (owner == this && std::strcmp(serial, config.identifier)) restartPending = true;
}

void UPS_HID_Service::onHidConfigChanged(EventType, void* param) {
    std::lock_guard guard(stateLock);
    if (!owner || !param) return;
    const auto& cfg = *static_cast<const Configuration*>(param);
    owner->config.mode = cfg.hid_report_mode <= 2 ? cfg.hid_report_mode : 1;
    copyIdentifier(owner->config.identifier, cfg.identifier);
    owner->refresh();
    owner->restartPending = true;
}

void UPS_HID_Service::refresh() {
    const auto& s = sample;
    const uint32_t mv = uint32_t(config.series) * config.nominal;
    const bool percent = config.mode == 2;
    const double factor = config.mode == 1 ? mv / 1000.0 : 1.0;
    const double design = percent ? 100 : config.design * factor;
    const float soh = s.soh > 0 && s.soh <= 100 ? s.soh : config.defaultSoh;
    const uint32_t status = (s.current >= 5) | ((s.current < -5) << 1) | (s.ac << 2) |
                            (s.battery << 3) | ((s.soc < 15) << 4) | ((soh < 60) << 5) |
                            ((s.soc < 3) << 6) | ((s.temperature > 60) << 7);
    const uint32_t seconds = s.current < -5
        ? std::min<uint64_t>(uint64_t(s.remaining) * 3600 / (-s.current), UINT16_MAX) : 1800;
    reports[HID_PD_IPRODUCT] = {2, 1, false};
    reports[HID_PD_SERIAL] = {3, 1, false};
    reports[HID_PD_MANUFACTURER] = {1, 1, false};
    reports[HID_PD_RECHARGEABLE] = {1, 1, false};
    reports[HID_PD_CYCLECOUNT] = {cycles, 2, true};
    reports[HID_PD_PRESENTSTATUS] = {status, 1, true};
    reports[HID_PD_CONFIGVOLTAGE] = {std::min<uint32_t>(mv / 10, UINT16_MAX), 2, true};
    reports[HID_PD_VOLTAGE] = {uint32_t(s.voltage) / 10, 2, true};
    reports[HID_PD_REMAININGCAPACITY] = {capacity(percent ? std::min(s.soc, 100.0f) : s.remaining * factor), 4, true};
    reports[HID_PD_RUNTIMETOEMPTY] = {seconds, 2, true};
    reports[HID_PD_FULLCHRGECAPACITY] = {capacity(percent ? 100 : design * soh / 100), 4, false};
    reports[HID_PD_WARNCAPACITYLIMIT] = {capacity(design / 100), 4, false};
    reports[HID_PD_REMNCAPACITYLIMIT] = {capacity(design / 20), 4, false};
    reports[HID_PD_CPCTYGRANULARITY1] = {1, 1, false};
    reports[HID_PD_CPCTYGRANULARITY2] = {1, 1, false};
    reports[HID_PD_CAPACITYMODE] = {config.mode, 1, false};
    reports[HID_PD_DESIGNCAPACITY] = {capacity(design), 4, false};
}

bool UPS_HID_Service::install() {
    {
        std::lock_guard guard(stateLock);
        copyIdentifier(serial, config.identifier);
        refresh();
    }
    tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();
    usb.descriptor.device = &device;
    usb.descriptor.string = strings;
    usb.descriptor.string_count = std::size(strings);
    usb.descriptor.full_speed_config = configuration;
    const auto error = tinyusb_driver_install(&usb);
    if (error != ESP_OK) DBG.printf("[HID] install: %s\n", esp_err_to_name(error));
    return error == ESP_OK;
}

bool UPS_HID_Service::begin() {
    std::lock_guard driver(driverLock);
    if (initialized) return true;
    {
        std::lock_guard guard(stateLock);
        if (owner) return false;
        owner = this;
        restartPending = false;
    }
    auto& bus = EventBus::getInstance();
    const bool subscribed = bus.subscribe(EVT_CONFIG_UPS_CHANGED, onHidConfigChanged);
    if (!subscribed || !install()) {
        if (subscribed) bus.unsubscribe(EVT_CONFIG_UPS_CHANGED, onHidConfigChanged);
        std::lock_guard guard(stateLock);
        owner = nullptr;
        return false;
    }
    initialized = true;
    restarting = false;
    nextReport = 0;
    lastReport = millis();
    return true;
}

void UPS_HID_Service::end() {
    std::lock_guard driver(driverLock);
    if (!initialized) return;
    EventBus::getInstance().unsubscribe(EVT_CONFIG_UPS_CHANGED, onHidConfigChanged);
    connected = false;
    initialized = false;
    // 无条件卸载并清重启窗状态：此前 restarting 期间跳过卸载且滞留 restarting=true，
    // 之后 begin() 重装再被滞留窗触发二次 install → INVALID_STATE，HID 永久失效。
    // 卸载重复调用只会返回错误并记日志，无害。
    tud_disconnect();
    const auto error = tinyusb_driver_uninstall();
    if (error != ESP_OK) DBG.printf("[HID] uninstall: %s\n", esp_err_to_name(error));
    std::lock_guard guard(stateLock);
    owner = nullptr;
    restarting = false;
    restartPending = false;
}

bool UPS_HID_Service::isConnected() const {
    return connected.load();
}

void UPS_HID_Service::update(const System_Global_State& state) {
    std::lock_guard driver(driverLock);
    const uint32_t now = millis();
    bool restart;
    {
        std::lock_guard guard(stateLock);
        if (now - lastFill >= 1000 || sample.ac != state.power.ac_present || sample.battery != state.bms.is_connected) {
            const auto& b = state.bms;
            sample = {b.soc, b.soh, b.temperature, b.capacity_remaining, b.voltage,
                      b.current, b.is_connected, state.power.ac_present};
            if (b.soh > 0) cycles = std::min<uint32_t>(b.cycle_count, UINT16_MAX - 1) + 1;
            lastFill = now;
            if (owner == this) {
                const auto before = reports[HID_PD_PRESENTSTATUS].value;
                refresh();
                if (connected && before != reports[HID_PD_PRESENTSTATUS].value) statusPending = true;
            }
        }
        if (!initialized) return;
        restart = restartPending;
        restartPending = false;
    }
    if (restart) {
        connected = false;
        if (!restarting) {
            tud_disconnect();
            const auto error = tinyusb_driver_uninstall();
            if (error != ESP_OK) {
                DBG.printf("[HID] uninstall: %s\n", esp_err_to_name(error));
                std::lock_guard guard(stateLock);
                restartPending = true;
                return;
            }
        }
        restarting = true;
        stoppedAt = now;
        return;
    }
    if (restarting) {
        if (now - stoppedAt < 1000) return;
        stoppedAt = now;
        if (!install()) return;
        restarting = false;
    }
    const bool mounted = tud_mounted();
    if (connected.exchange(mounted) != mounted && mounted) lastReport = 0;
    if (!mounted || (!statusPending && now - lastReport < 4000) || !tud_hid_ready()) return;
    uint8_t data[4];
    const uint8_t id = statusPending ? HID_PD_PRESENTSTATUS : rotation[nextReport];
    const auto size = tud_hid_get_report_cb(0, id, HID_REPORT_TYPE_INPUT, data, sizeof(data));
    if (size && tud_hid_report(id, data, size)) {
        if (statusPending) {
            statusPending = false;
            return;
        }
        lastReport = now;
        nextReport = (nextReport + 1) % std::size(rotation);
    }
}
