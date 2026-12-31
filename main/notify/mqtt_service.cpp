#include "mqtt_service.h"
#include "event_bus.h"
#include "event_types.h"
#include "runtime.h"
#include "esp_crt_bundle.h"
#include "esp_netif.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <type_traits>

std::atomic<MQTTService *> MQTTService::instance_{nullptr};

MQTTService::MQTTService() = default;
MQTTService::~MQTTService() {
    if (worker_) {
        stopping_ = true;
        xSemaphoreTake(stopped_, portMAX_DELAY);
    }
    if (stopped_) vSemaphoreDelete(stopped_);
    if (custom_) vQueueDelete(custom_);
    if (snapshots_) vQueueDelete(snapshots_);
    if (commands_) vQueueDelete(commands_);
    auto *self = this;
    instance_.compare_exchange_strong(self, nullptr);
}

void MQTTService::setStaticInstance(MQTTService *instance) { instance_ = instance; }
bool MQTTService::Broker::operator==(const Broker &b) const {
    return port == b.port && !strcmp(device, b.device) && !strcmp(host, b.host) &&
        !strcmp(user, b.user) && !strcmp(password, b.password);
}
bool MQTTService::Controls::operator==(const Controls &c) const {
    return led_brightness == c.led_brightness && buzzer_volume == c.buzzer_volume &&
        buzzer_enabled == c.buzzer_enabled && hid_report_mode == c.hid_report_mode;
}
MQTTService::Broker MQTTService::settings(const Configuration &c) {
    Broker b;
    if (*c.identifier) snprintf(b.device, sizeof(b.device), "ups-%s", c.identifier);
    strlcpy(b.host, c.mqtt_broker, sizeof(b.host));
    strlcpy(b.user, c.mqtt_username, sizeof(b.user));
    strlcpy(b.password, c.mqtt_password, sizeof(b.password));
    b.port = c.mqtt_port;
    return b;
}
void MQTTService::setBrokerAddress(const char *address) {
    if (address) strlcpy(requested_.host, address, sizeof(requested_.host));
    settingsChanged_ = true;
}
void MQTTService::setBrokerPort(uint16_t port) { requested_.port = port; settingsChanged_ = true; }
void MQTTService::setBrokerCredentials(const char *username, const char *password) {
    if (username) strlcpy(requested_.user, username, sizeof(requested_.user));
    if (password) strlcpy(requested_.password, password, sizeof(requested_.password));
    settingsChanged_ = true;
}
void MQTTService::setDeviceIdentifier(const char *id) {
    if (!id || !*id) return;
    snprintf(requested_.device, sizeof(requested_.device), "ups-%.27s", id);
    settingsChanged_ = true;
}

bool MQTTService::begin(Configuration *config, System_Global_State *state) {
    if (!config || !state) return false;
    static_assert(std::is_trivially_copyable_v<Snapshot> && sizeof(Snapshot) <= 768);
    if (!commands_) commands_ = xQueueCreate(12, sizeof(Incoming));
    if (!snapshots_) snapshots_ = xQueueCreate(1, sizeof(Snapshot));
    if (!custom_) custom_ = xQueueCreate(4, sizeof(Entity));
    if (!stopped_) stopped_ = xSemaphoreCreateBinary();
    if (!commands_ || !snapshots_ || !custom_ || !stopped_) return false;
    active_ = config;
    observed_ = settings(*config);
    if (!worker_ && settingsChanged_) {
        if (!*requested_.host) strlcpy(requested_.host, observed_.host, sizeof(requested_.host));
        if (!requested_.port) requested_.port = observed_.port;
        if (!*requested_.user) {
            strlcpy(requested_.user, observed_.user, sizeof(requested_.user));
            strlcpy(requested_.password, observed_.password, sizeof(requested_.password));
        }
        if (*config->identifier) setDeviceIdentifier(config->identifier);
    } else requested_ = observed_;
    settingsChanged_ = false;
    ++generation_;
    snapshot(*state);
    if (!worker_ && xTaskCreatePinnedToCore(run, "ups_mqtt", 8192, this, 2, &worker_, 0) != pdPASS) return false;
    setStaticInstance(this);
    m_configured = true;
    return true;
}

bool MQTTService::isConnected() { return link_ == Link::online; }

bool MQTTService::connect() {
    if (!m_configured || !requested_.port || !*requested_.host) return false;
    request_ = Request::start;
    return true;
}

void MQTTService::disconnect() { request_ = Request::stop; }
void MQTTService::forceReconnect() { request_ = Request::reconnect; }
bool MQTTService::publishStateData() {
    if (!isConnected()) return false;
    sendState_ = true;
    return true;
}
bool MQTTService::publishDiscoveryConfig() {
    if (!isConnected()) return false;
    sendDiscovery_ = true;
    return true;
}

bool MQTTService::openClient() {
    const auto &b = latest_.broker;
    if (!b.port || !*b.host) return false;
    auto *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t address{};
    if (!sta || !esp_netif_is_netif_up(sta) || esp_netif_get_ip_info(sta, &address) != ESP_OK || !address.ip.addr) return false;
    if (!connecting_.acquire(b.port == 8883, 36, 8)) return false;
    device_ = b.device;
    clientGeneration_ = latest_.generation;
    lastAttempt_ = millis();
    esp_mqtt_client_config_t cfg{};
    cfg.broker.address.hostname = b.host;
    cfg.broker.address.port = b.port;
    cfg.broker.address.transport = b.port == 8883 ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;
    if (b.port == 8883) cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.credentials.client_id = device_.c_str();
    if (*b.user) {
        cfg.credentials.username = b.user;
        cfg.credentials.authentication.password = b.password;
    }
    const auto availability = device_ + "/availability";
    cfg.session.last_will = {availability.c_str(), "offline", 7, 0, 1};
    cfg.session.keepalive = MQTT_KEEPALIVE;
    cfg.network.disable_auto_reconnect = true;
    cfg.network.timeout_ms = 5000;
    cfg.outbox.limit = 8192;
    cfg.buffer.size = 2048;
    client_ = esp_mqtt_client_init(&cfg);
    link_ = Link::connecting;
    if (!client_ || esp_mqtt_client_register_event(client_, MQTT_EVENT_ANY, event, this) != ESP_OK ||
        esp_mqtt_client_start(client_) != ESP_OK) {
        closeClient();
        link_ = Link::failed;
        return false;
    }
    return true;
}

void MQTTService::closeClient() {
    if (client_) {
        if (isConnected() && service_memory::room(16, 4)) esp_mqtt_client_publish(client_, (device_ + "/availability").c_str(), "offline", 7, 0, 1);
        esp_mqtt_client_destroy(client_);
        client_ = nullptr;
    }
    connecting_.release();
    link_ = Link::idle;
    xQueueReset(custom_);
    subscribed_ = discovery_ = false;
    cursor_ = 0;
}

void MQTTService::restartClient() {
    lastAttempt_ = millis();
    backoff_ = MQTT_RECONNECT_COOLDOWN_MS;
    closeClient();
}

void MQTTService::event(void *context, esp_event_base_t, int32_t id, void *data) {
    auto &self = *static_cast<MQTTService *>(context);
    auto *e = static_cast<esp_mqtt_event_t *>(data);
    switch (id) {
        case MQTT_EVENT_CONNECTED:
            self.ack_ = millis();
            self.link_ = Link::online;
            break;
        case MQTT_EVENT_DISCONNECTED:
            self.link_ = Link::failed;
            break;
        case MQTT_EVENT_PUBLISHED:
            self.ack_ = millis();
            break;
        case MQTT_EVENT_DATA: {
            if (!e->topic || !e->data || e->topic_len <= 0 || e->data_len <= 0 || e->current_data_offset ||
                e->total_data_len != e->data_len || instance_.load() != &self) return;
            Incoming input{{}, self.clientGeneration_};
            if (notify::parseCommand(self.device_, {e->topic, size_t(e->topic_len)}, {e->data, size_t(e->data_len)}, input.command))
                xQueueSend(self.commands_, &input, 0);
            break;
        }
    }
}

void MQTTService::drainCommands() {
    Incoming input{};
    SystemConfigPatch next{};
    for (unsigned i = 0; i < 12 && xQueueReceive(commands_, &input, 0) == pdTRUE; ++i) {
        if (input.generation != generation_) continue;
        const auto cmd = input.command;
        if (cmd.index >= 3) continue;
        next.mask |= 1u << cmd.index;
        next.values[cmd.index] = cmd.value;
    }
    if (next.mask)
        EventBus::getInstance().publish(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, &next);
}

bool MQTTService::publish(const char *suffix, const std::string &payload, int qos, bool retain) {
    return isConnected() && !payload.empty() && esp_mqtt_client_enqueue(client_, (device_ + "/" + suffix).c_str(),
        payload.c_str(), payload.size(), qos, retain, true) >= 0;
}

void MQTTService::loop(System_Global_State &state) {
    if (!m_configured) return;
    const auto current = settings(*active_);
    if (!(current == observed_)) {
        requested_ = observed_ = current;
        settingsChanged_ = true;
    }
    if (settingsChanged_) {
        ++generation_;
        settingsChanged_ = false;
    }
    drainCommands();
    snapshot(state);
}

void MQTTService::snapshot(const System_Global_State &s) {
    const Controls controls{active_->led_brightness, active_->buzzer_volume, active_->hid_report_mode, active_->buzzer_enabled};
    const Snapshot frame{requested_, controls, s.bms, s.power, s.system, s.self_consumption_mA,
        s.power_mode, s.overall_status, s.emergency_shutdown, s.over_current_protection,
        s.over_temp_protection, s.short_circuit_protection, generation_};
    xQueueOverwrite(snapshots_, &frame);
}

void MQTTService::run(void *context) {
    auto &self = *static_cast<MQTTService *>(context);
    while (!self.stopping_) self.tick();
    self.closeClient();
    xSemaphoreGive(self.stopped_);
    vTaskDelete(nullptr);
}

void MQTTService::tick() {
    Snapshot frame;
    const bool updated = xQueueReceive(snapshots_, &frame, pdMS_TO_TICKS(100)) == pdTRUE;
    if (stopping_) return;
    if (updated) {
        if (latest_.generation != frame.generation) {
            closeClient();
            enabled_ = *frame.broker.host && frame.broker.port;
            backoff_ = MQTT_RECONNECT_BASE_MS;
            lastAttempt_ = millis() - backoff_;
        } else if (!(latest_.controls == frame.controls)) sendState_ = true;
        latest_ = frame;
    }
    const auto request = request_.exchange(Request::none);
    if (request == Request::stop) {
        enabled_ = false;
        closeClient();
    } else if (request == Request::reconnect) {
        enabled_ = true;
        restartClient();
    } else if (request == Request::start) {
        enabled_ = true;
        lastAttempt_ = millis() - backoff_;
    }
    if (!enabled_) return;
    auto link = link_.load();
    if (link == Link::failed) {
        closeClient();
        backoff_ = std::min<uint32_t>(MQTT_RECONNECT_MAX_MS, 2 * backoff_);
        lastAttempt_ = millis();
        return;
    }
    if (link == Link::idle) {
        if (millis() - lastAttempt_ >= backoff_) {
            lastAttempt_ = millis();
            openClient();
        }
        return;
    }
    if (link == Link::connecting) {
        if (service_memory::alertWaiting.load()) {
            // 让位告警：只拆建到一半的连接，不清零指数退避——否则密集告警会让
            // MQTT 每轮全量 init/destroy，加剧碎片并反复走慢启动
            lastAttempt_ = millis();
            closeClient();
        } else if (millis() - lastAttempt_ >= 15000) restartClient();
        return;
    }
    connecting_.release();
    if (!service_memory::room(16, 4)) return;
    const uint32_t ack = ack_.load();
    const uint32_t now = millis();
    if (now - ack >= 90000) return restartClient();
    if (!subscribed_) {
        backoff_ = MQTT_RECONNECT_BASE_MS;
        for (auto suffix : notify::commands) {
            if (esp_mqtt_client_subscribe_single(client_, (device_ + suffix).c_str(), 0) < 0) return restartClient();
        }
        subscribed_ = true;
        lastBeat_ = now - 60000;
        lastState_ = now - 10000;
    }
    if (now - lastBeat_ >= 60000 && publish(TOPIC_AVAILABILITY, "online", 0, true)) lastBeat_ = now;
    if (sendState_.exchange(false) || now - lastState_ >= 10000) {
        lastState_ = sendSnapshot() ? now : now - 9000;
    }
    if (sendDiscovery_.exchange(false)) {
        cursor_ = 0;
        discovery_ = false;
    }
    if (!service_memory::background()) return;
    sendCustom();
    if (!discovery_ && esp_mqtt_client_get_outbox_size(client_) < 4096) {
        entity_ = 0;
        batch_ = true;
        discovery_ = sendEntities();
        batch_ = false;
    }
}
