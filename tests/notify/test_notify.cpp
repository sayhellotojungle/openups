#include "fake.h"
#include "mqtt_command.h"
#include "mqtt_service.h"
#include "webhook_manager.h"
#include "webhook_template.h"
#include "webhook_presets.h"
#include "webhook_http.h"
#include "event_bus.h"
#include "battery_chemistry.h"
#include "i18n_strings_en.h"
#include "cJSON.h"
#include <cstdio>

char FIRMWARE_ID_TAG[] = "2.0";
const char *I18n::get(StrId id) { return strings_en_[id]; }
const ChemistryLimits &getChemistryLimits(BatteryChemistry_t) {
    static ChemistryLimits limits{};
    limits.name = "NCM";
    return limits;
}

template<class Predicate> static void awaitNetwork(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        {
            std::lock_guard guard(network);
            if (predicate()) return;
        }
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}

static void mqtt() {
    notify::Command cmd{};
    const std::string topic = "ups-test/command/hid_report_mode/set";
    assert(notify::parseCommand("ups-test", topic, "%", cmd) && cmd.value == 2);
    assert(notify::parseCommand("ups-test", topic, "mAh", cmd) && cmd.value == 0);
    assert(notify::parseCommand("ups-test", topic, "mWh", cmd) && cmd.value == 1);
    assert(!notify::parseCommand("ups-test", topic + "/other", "1", cmd));
    assert(!notify::parseCommand("ups-bad", topic, "1", cmd));
    assert(!notify::parseCommand("ups-test", topic, std::string("1\0", 2), cmd));
    assert(!notify::parseCommand("ups-test", topic, std::string(64, '0'), cmd));
    for (auto text : {"", "3", "-1", "1.0", " 1", "2 ", "+1", "4294967296"})
        assert(!notify::parseCommand("ups-test", topic, text, cmd));
    assert(notify::parseCommand("ups-test", "ups-test/command/led_brightness/set", "100", cmd) && cmd.value == 100);
    assert(!notify::parseCommand("ups-test", "ups-test/command/buzzer_volume/set", "101", cmd));
    MQTTService service;
    Configuration config{};
    System_Global_State state{};
    strcpy(config.identifier, "test");
    strcpy(config.mqtt_broker, "example.org");
    config.mqtt_port = 8883;
    state.bms.cell_internal_resistance[0] = 1.23f;
    state.bms.fault_type = BMS_FAULT_PASSIVE_SHUTDOWN;
    blocked = true;
    assert(service.begin(&config, &state) && service.connect());
    service.loop(state);
    awaitNetwork([] { return stalled.load(); });
    for (int i = 1; i <= 100; ++i) {
        config.led_brightness = i;
        state.system.uptime = i;
        service.loop(state);
    }
    config.led_brightness = 9;
    state.system.uptime = 777;
    blocked = false;
    awaitNetwork([] {
        return subscriptions.size() == 3 && published.size() == 52 &&
            published.at("ups-test/state").body.find("\"led_brightness\":100") != std::string::npos;
    });
    assert(service.isConnected());
    const auto captured = [] { std::lock_guard guard(network); return published; }();
    assert(captured.at("ups-test/availability").body == "online");
    assert(captured.at("ups-test/state").body.find("\"uptime\":100") != std::string::npos);
    for (const auto &[key, pub] : captured) {
        if (key == "ups-test/availability") continue;
        auto *doc = cJSON_Parse(pub.body.c_str());
        assert(doc);
        if (key == "ups-test/state") {
            assert(!pub.retain && pub.qos == 1);
            auto *bms = cJSON_GetObjectItem(doc, "bms");
            assert(cJSON_GetArraySize(cJSON_GetObjectItem(bms, "cell_ir")) == 5);
            assert(pub.body.find("Passive Shutdown") != std::string::npos);
        } else {
            assert(key.find("homeassistant/") == 0 && pub.qos == 0 && pub.retain);
            assert(std::string(cJSON_GetObjectItem(doc, "state_topic")->valuestring) == "ups-test/state");
            assert(cJSON_GetObjectItem(doc, "device") && cJSON_GetObjectItem(doc, "availability"));
        }
        cJSON_Delete(doc);
    }
    static int changes = 0;
    EVENT_BUS.subscribe(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, [](EventType, void *v) {
        assert(std::this_thread::get_id() == mainThread);
        assert(static_cast<SystemConfigPatch *>(v)->mask == 4);
        assert(static_cast<SystemConfigPatch *>(v)->values[2] == 2);
        ++changes;
    });
    esp_mqtt_event_t e{topic.data(), "%", int(topic.size()), 1, 0, 2};
    callback(context, nullptr, MQTT_EVENT_DATA, &e);
    service.loop(state);
    assert(!changes);
    e.total_data_len = 1;
    callback(context, nullptr, MQTT_EVENT_DATA, &e);
    assert(!changes);
    service.loop(state);
    assert(changes == 1);
    config.hid_report_mode = 2;
    service.loop(state);
    awaitNetwork([] { return published.at("ups-test/state").body.find("\"hid_report_mode\":\"%\"") != std::string::npos; });
    char custom[] = "own";
    assert(service.publishSwitchDiscovery(custom, "Switch", "cmd"));
    custom[0] = 'X';
    awaitNetwork([] { return published.count("homeassistant/switch/ups-test/own/config"); });
    clockMs += 89000;
    callback(context, nullptr, MQTT_EVENT_PUBLISHED, nullptr);
    clockMs += 1000;
    service.loop(state);
    assert(service.isConnected());
    clockMs += 89000;
    service.loop(state);
    awaitNetwork([&] { return !service.isConnected() && published.at("ups-test/availability").body == "offline"; });
    clockMs += 3000;
    service.loop(state);
    awaitNetwork([] { return connections == 2 && subscriptions.size() == 6; });
    callback(context, nullptr, MQTT_EVENT_DATA, &e);
    config.hid_report_mode = 0;
    strcpy(config.mqtt_broker, "new.example.org");
    service.loop(state);
    assert(changes == 1);
    awaitNetwork([] { return connections == 3 && broker == "new.example.org"; });
    service.disconnect();
    awaitNetwork([&] { return !service.isConnected() && destroyed == 3; });
}

static void triggers() {
    static_assert(sizeof(WebhookConfig_t) == 4199);
    assert(getWebhookPresetCount() == 32 && !getWebhookPreset(32));
    WebhookTrigger_t t{};
    for (unsigned i = 0; i < WH_P_COUNT; ++i) {
        applyPreset(t, i, 4, CHEM_LFP);
        assert(t.enabled && t.title[0] && t.dedup_key[0] && getWebhookPreset(i)->id == i);
    }
    assert(resolvePresetThreshold(getWebhookPreset(WH_P_OV_CRIT), 7, CHEM_NCM) == 21050);
    assert(resolvePresetThreshold(getWebhookPreset(WH_P_UV), 1, CHEM_LFP) == 7800);
    notify::Trigger rt;
    auto c = WebhookCondition_t{WH_TRIGGER_VALUE, WH_VALUE_SOC, WH_CMP_LT, 0, 20};
    notify::Trigger boot;
    assert(boot.evaluate(c, 19, 0, WH_DEFAULT_COOLDOWN));
    boot.queued(false, 0);
    WebhookQueueItem_t first{};
    boot.finish(first, true, 1);
    assert(boot.evaluate(c, 23, 2, WH_DEFAULT_COOLDOWN));
    boot.queued(false, 2);
    first.action = WH_ACTION_RESOLVE;
    boot.finish(first, true, 3);
    assert(!boot.evaluate(c, 19, 4, WH_DEFAULT_COOLDOWN));
    assert(boot.evaluate(c, 19, WH_DEFAULT_COOLDOWN, WH_DEFAULT_COOLDOWN));
    assert(!rt.evaluate(c, 20, 10000, 10000));
    assert(rt.evaluate(c, 19, 10000, 10000));
    rt.queued(false, 10000);
    assert(!rt.evaluate(c, 22, 10001, 10000) && rt.active);
    WebhookQueueItem_t item{};
    rt.finish(item, true, 10002);
    assert(rt.evaluate(c, 23, 10003, 10000));
    item.action = WH_ACTION_RESOLVE;
    rt.queued(false, 10003);
    rt.finish(item, false, 10004);
    assert(!rt.evaluate(c, 23, 15003, 10000));
    assert(rt.evaluate(c, 23, 15004, 10000));
    rt.queued(false, 15004);
    rt.finish(item, true, 15005);
    assert(!rt.evaluate(c, 19, 19999, 10000));
    assert(rt.evaluate(c, 19, 20000, 10000));
    rt.replace();
    rt.queued(false, 20000);
    rt.finish(item, true, 20001);
    assert(rt.pending);
    rt.replace();
    c = {WH_TRIGGER_STATE, WH_STATE_POWER_MODE, WH_CMP_CHANGE, 0, 0};
    assert(!rt.evaluate(c, 1, 50000, 10000));
    assert(rt.evaluate(c, 2, 50001, 10000));
    rt.queued(true, 50001);
    assert(!rt.evaluate(c, 1, 50002, 10000));
    item.generation = rt.generation;
    item.action = WH_ACTION_TRIGGER;
    rt.finish(item, false, 50003);
    assert(!rt.evaluate(c, 1, 55002, 0));
    assert(rt.evaluate(c, 1, 60001, 10000) && rt.previous == 1 && rt.target == 2);
    rt.queued(true, 60001);
    rt.finish(item, true, 60002);
    assert(rt.evaluate(c, 1, 70001, 10000) && rt.previous == 2 && rt.target == 1);
    rt.replace();
    c = {WH_TRIGGER_VALUE, WH_VALUE_CURRENT, WH_CMP_GT, 0, 2000};
    assert(rt.evaluate(c, 2001, 60000, 0));
    rt.queued(false, UINT32_MAX - 100);
    item.generation = rt.generation;
    item.action = WH_ACTION_TRIGGER;
    rt.finish(item, false, UINT32_MAX - 100);
    assert(!rt.evaluate(c, 1900, 4898, 0));
    assert(rt.evaluate(c, 1900, 4899, 0));
    assert(!rt.evaluate(c, 1899, 4900, 0));
}

static void deferredChanges() {
    ConfigManager storage;
    WebhookManager manager(storage);
    WebhookConfig_t cfg{};
    cfg.global_enabled = true;
    cfg.endpoint_count = WH_MAX_ENDPOINTS;
    for (unsigned i = 0; i < WH_MAX_ENDPOINTS; ++i) {
        auto &ep = cfg.endpoints[i];
        ep.enabled = ep.verify_tls = true;
        strcpy(ep.url, "https://example.org/alert");
        ep.cooldown_ms = WH_DEFAULT_COOLDOWN;
        ep.trigger_count = WH_MAX_TRIGGERS;
        for (unsigned j = 0; j < WH_MAX_TRIGGERS; ++j) {
            auto &trigger = ep.triggers[j];
            trigger.enabled = true;
            trigger.condition = {WH_TRIGGER_STATE, WH_STATE_AC_POWER, WH_CMP_CHANGE, 0, 0};
            strcpy(trigger.title, "AC");
        }
    }
    status = 204;
    requests = 0;
    clockMs = 0;
    assert(manager.begin() && manager.updateConfig(cfg));
    System_Global_State state{};
    state.system.wifi_connected = false;
    state.power.ac_present = false;
    manager.evaluateTriggers(state);
    state.power.ac_present = true;
    manager.evaluateTriggers(state);
    state.system.wifi_connected = true;
    manager.evaluateTriggers(state);
    awaitNetwork([&] {
        manager.evaluateTriggers(state);
        for (unsigned i = 0; i < WH_MAX_ENDPOINTS; ++i) {
            WebhookEndpointStats_t stats{};
            assert(manager.getEndpointStats(i, stats));
            if (stats.total_sent != WH_MAX_TRIGGERS) return false;
        }
        return true;
    });
    assert(requests == WH_MAX_ENDPOINTS * WH_MAX_TRIGGERS);
    assert(body.find(std::string("AC: ") + I18n::get(STR_WH_ST_AC_OFF) + " -> " + I18n::get(STR_WH_ST_AC_ON)) != body.npos);
}

static void templates() {
    WebhookEndpoint_t ep{};
    ep.verify_tls = true;
    strcpy(ep.url, "https://example.org/{title}");
    strcpy(ep.auth_header, "X-Test: {token}:{key}");
    strcpy(ep.auth_token, "{key}");
    strcpy(ep.device_key, "secret");
    strcpy(ep.message_template, "{title} {description} {unknown}");
    WebhookQueueItem_t item{};
    strcpy(item.title, "{description}");
    strcpy(item.message, "{token}");
    const int count = requests;
    intFree = 24575;
    assert(notify::send(item, ep, {}).deferred);
    intFree = 65536;
    intBlock = 6143;
    assert(notify::send(item, ep, {}).deferred);
    intBlock = 32768;
    extBlock = 24575;
    assert(notify::send(item, ep, {}).deferred);
    extFree = 0;
    assert(notify::send(item, ep, {}).deferred);
    intFree = 81920;
    assert(notify::send(item, ep, {}).ok());
    intFree = 65536;
    extFree = 131072;
    extBlock = 65536;
    service_memory::Lease ble;
    assert(ble.acquire(false, 58, 8));
    assert(!service_memory::background() && notify::send(item, ep, {}).deferred);
    ble.release();
    assert(requests == count + 1);
    service_memory::alertWaiting = true;
    assert(!ble.acquire(false, 58, 8));
    assert(notify::send(item, ep, {}).ok());
    service_memory::alertWaiting = false;
    assert(url == "https://example.org/%7Bdescription%7D");
    assert(headers.at("X-Test") == "{key}:secret");
    assert(body.find("{description} {token} {unknown}") != body.npos);
    const int before = requests;
    memset(item.title, ' ', sizeof(item.title) - 1);
    strcpy(ep.message_template, "{title}{title}{title}{title}{title}{title}{title}{title}{title}{title}{title}");
    assert(!notify::send(item, ep, {}).ok());
    ep.method = WH_METHOD_GET;
    strcpy(ep.url, "https://a/{title}{title}{title}{title}{title}{title}{title}{title}");
    assert(!notify::send(item, ep, {}).ok());
    strcpy(ep.url, "https://a/");
    memset(ep.device_key, 'x', sizeof(ep.device_key) - 1);
    strcpy(ep.auth_header, "X:{key}{key}{key}{key}{key}{key}{key}");
    assert(!notify::send(item, ep, {}).ok() && requests == before);
    assert(notify::renderTemplate("{x}", {{"{x}", " "}}, 3, true) == "%20");
    assert(!notify::renderTemplate("{x}", {{"{x}", " "}}, 2, true));
}

static void webhook() {
    WebhookConfig_t cfg{};
    cfg.endpoint_count = 1;
    auto &ep = cfg.endpoints[0];
    ep.enabled = ep.verify_tls = true;
    strcpy(ep.url, "https://example.org/{title}?t={token}&k={key}");
    strcpy(ep.auth_header, " X-Token : Bearer {token}:{key}\n");
    strcpy(ep.auth_token, "a &");
    strcpy(ep.device_key, "b+");
    strcpy(ep.message_template, "{action} {description} {level} {soc} {current} {voltage} {temperature} {soh}");
    WebhookQueueItem_t item{};
    strcpy(item.title, "电");
    strcpy(item.message, "event");
    item.action = WH_ACTION_RESOLVE;
    item.alert_level = WH_LEVEL_WARNING;
    WebhookTelemetry_t tel{95, 97, 25.5, -30, 15000, true};
    assert(notify::send(item, ep, tel).message.size() == 512);
    assert(url == "https://example.org/%E7%94%B5?t=a%20%26&k=b%2B");
    assert(headers.at("X-Token") == "Bearer a &:b+");
    assert(body.find("resolve event warning 95.0 -30 15000 25.5 97.0") != body.npos);
    ep.method = WH_METHOD_GET;
    status = 204;
    assert(notify::send(item, ep, tel).ok() && body.empty());
    ConfigManager storage;
    WebhookManager manager(storage);
    assert(manager.begin() && manager.updateConfig(cfg));
    storage.save = false;
    cfg.endpoint_count = 0;
    assert(!manager.updateConfig(cfg) && manager.getConfig().endpoint_count == 1);
    std::string msg;
    assert(!manager.sendTestNow(1, msg));
    status = 503;
    requests = 0;
    assert(manager.sendTestNow(0, msg));
    bool pending, success;
    int code;
    uint32_t done;
    do {
        assert(manager.getTestResult(0, pending, success, code, done, nullptr, 0));
        std::this_thread::yield();
    } while (pending);
    assert(!success && code == 503 && requests == 4 && done == clockMs);
    WebhookEndpointStats_t stats{};
    assert(manager.getEndpointStats(0, stats) && stats.total_sent == 1 && stats.total_failed == 1);
    storage.save = true;
    cfg.endpoint_count = 2;
    cfg.endpoints[1] = ep;
    strcpy(cfg.endpoints[1].url, "https://other.example.org/");
    assert(manager.updateConfig(cfg));
    status = 204;
    assert(manager.sendTestNow(1, msg));
    awaitNetwork([&] {
        assert(manager.getTestResult(1, pending, success, code, done, nullptr, 0));
        return !pending;
    });
    assert(success && code == 204);
    assert(manager.getTestResult(0, pending, success, code, done, nullptr, 0));
    assert(!pending && !success && code == 503);
    assert(manager.sendTestNow(0, msg) && manager.sendTestNow(1, msg));
    awaitNetwork([&] {
        for (unsigned i = 0; i < 2; ++i) {
            assert(manager.getTestResult(i, pending, success, code, done, nullptr, 0));
            if (pending) return false;
            assert(success && code == 204);
        }
        return true;
    });
    strcpy(cfg.endpoints[1].url, "https://changed.example.org/");
    assert(manager.updateConfig(cfg));
    assert(!manager.getTestResult(1, pending, success, code, done, nullptr, 0));
    assert(manager.getTestResult(0, pending, success, code, done, nullptr, 0) && success);
}

int main() {
    std::atomic<int> inside{0};
    std::thread clients[4];
    for (auto &client : clients) client = std::thread([&] {
        for (int i = 0; i < 10000; ++i) {
            service_memory::Lease lease;
            if (!lease.acquire(true, 24, 6)) continue;
            assert(++inside == 1);
            std::this_thread::yield();
            assert(--inside == 0);
        }
    });
    for (auto &client : clients) client.join();
    assert(!service_memory::busy && !inside);
    mqtt();
    triggers();
    templates();
    webhook();
    deferredChanges();
    puts("notify: MQTT, Discovery, Webhook and presets passed");
}
