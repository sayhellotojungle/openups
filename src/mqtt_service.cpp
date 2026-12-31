// 在 cpp 文件中包含 AsyncMQTT_ESP32.h，避免头文件污染导致链接错误
#include <AsyncMQTT_ESP32.h>
#include "mqtt_service.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include "event_bus.h"
#include "event_types.h"
#include "debug.h"
#include "i18n.h"
#include "battery_chemistry.h"
#include <errno.h>
#include <stdlib.h>

#define MQTT_PUBACK_TIMEOUT_MS  90000UL   // 90秒无 PUBACK 判定为幽灵连接（每10s发一次QoS1，90s≈9次未确认）

static const size_t MQTT_CMD_NAME_MAX = 32;
static const size_t MQTT_PAYLOAD_MAX = 63;

static bool parseUint8Strict(const char* text, uint8_t minValue, uint8_t maxValue, uint8_t& result) {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    const char* p = text;
    if (*p == '-') p++;
    if (*p == '\0') return false;
    for (; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
    }
    errno = 0;
    char* endptr = nullptr;
    long value = strtol(text, &endptr, 10);
    if (errno != 0 || endptr == text || *endptr != '\0') return false;
    if (value < (long)minValue || value > (long)maxValue) return false;
    result = (uint8_t)value;
    return true;
}

// =============================================================================
// 静态成员初始化
// =============================================================================
MQTTService* MQTTService::s_instance = nullptr;

// =============================================================================
// MQTTService 构造函数
// =============================================================================
MQTTService::MQTTService()
    : m_config(nullptr), m_state(nullptr)
    , m_mqtt_client(nullptr)
    , m_use_tls(false), m_configured(false), m_connected(false)
    , m_discovery_published(false)
    , m_last_state_publish(0), m_last_heartbeat(0)
    , m_last_reconnect_attempt(0), m_reconnect_backoff_ms(MQTT_RECONNECT_BASE_MS), m_connected_since(0)
    , m_last_puback(0), m_consecutive_failures(0)
    , m_force_disconnect_pending(false), m_force_disconnect_time(0)
    , m_state_doc(1536)
{
    s_instance = this;
    memset(m_device_id, 0, sizeof(m_device_id));
    memset(m_topic_base, 0, sizeof(m_topic_base));
    memset(m_mqtt_broker, 0, sizeof(m_mqtt_broker));
    memset(m_mqtt_username, 0, sizeof(m_mqtt_username));
    memset(m_mqtt_password, 0, sizeof(m_mqtt_password));
    m_mqtt_port = 0;
}

// =============================================================================
// MQTTService 析构函数
// =============================================================================
MQTTService::~MQTTService() {
    disconnect();
    if (m_mqtt_client) {
        delete m_mqtt_client;
        m_mqtt_client = nullptr;
    }
}

bool MQTTService::begin(Configuration* config, System_Global_State* state) {
    if (!config || !state) return false;

    m_config = config;
    m_state = state;
    if (strlen(config->identifier) > 0) {
        snprintf(m_device_id, sizeof(m_device_id), "ups-%s", config->identifier);
    } else {
        snprintf(m_device_id, sizeof(m_device_id), "ups-default");
    }
    snprintf(m_topic_base, sizeof(m_topic_base), "%s", m_device_id);

    // 创建 AsyncMqttClient 实例
    m_mqtt_client = new AsyncMqttClient();
    m_mqtt_client->onConnect([](bool sessionPresent) {
        onMqttConnect(sessionPresent);
    });
    m_mqtt_client->onDisconnect([](AsyncMqttClientDisconnectReason reason) {
        onMqttDisconnect(static_cast<int>(reason));
    });
    m_mqtt_client->onMessage([](char* topic, char* payload, AsyncMqttClientMessageProperties properties, size_t len, size_t index, size_t total) {
        onMqttMessage(topic, payload, static_cast<int>(properties.qos), len, index, total);
    });
    m_mqtt_client->onPublish([](uint16_t packetId) {
        onMqttPublish(packetId);
    });
    m_mqtt_client->setKeepAlive(MQTT_KEEPALIVE);

    m_configured = true;
    m_discovery_published = false;
    setStaticInstance(this);
    return true;
}

void MQTTService::setBrokerAddress(const char* broker) {
    if (broker) strncpy(m_mqtt_broker, broker, sizeof(m_mqtt_broker) - 1);
}

void MQTTService::setBrokerPort(uint16_t port) {
    m_mqtt_port = port;
    if (port == 8883) { m_use_tls = true; }
}

void MQTTService::setBrokerCredentials(const char* username, const char* password) {
    if (username) strncpy(m_mqtt_username, username, sizeof(m_mqtt_username) - 1);
    if (password) strncpy(m_mqtt_password, password, sizeof(m_mqtt_password) - 1);
}

void MQTTService::setStaticInstance(MQTTService* instance) { s_instance = instance; }

void MQTTService::loop(System_Global_State& state) {
    m_state = &state;
    
    if (!m_configured) {
        return;
    }

    if (!m_connected) {
        unsigned long now = millis();
        // forceDisconnect 后等待 TCP 资源释放，避免新旧连接共存导致连接泄漏
        if (m_force_disconnect_pending) {
            if (now - m_force_disconnect_time < MQTT_RECONNECT_COOLDOWN_MS) {
                return;  // 冷却期内，不发起重连
            }
            m_force_disconnect_pending = false;
        }
        // 指数退避：每次连接失败（onDisconnect）后间隔翻倍，成功（onConnect）后归位，
        // 避免 Broker 长时间不可达时固定 5s 高频重连
        if (now - m_last_reconnect_attempt >= m_reconnect_backoff_ms) {
            m_last_reconnect_attempt = now;
            if (checkWifiConnected()) {
                connect();
            }
        }
        return;
    }

    // AsyncMqttClient 是事件驱动的，不需要 loop() 调用

    unsigned long now = millis();

    // 幽灵连接检测（核心防线：PUBACK 超时）
    // AsyncMqttClient 的 connected() 只返回内部布尔值，幽灵连接时仍为 true。
    // publish() 在 TCP 半开状态下也可能返回非零 packetId（数据进了内核缓冲区但永远到不了对端）。
    // 唯一可靠信号：QoS1 发布后服务器必须回 PUBACK，正常 <1s 到达。
    // 我们每 10s 发一次 QoS1 状态数据，若 90s 内无任何 PUBACK → 连接已死。
    // 注：onPublish 仅对 QoS1 PUBACK 触发，不受 QoS0 消息干扰。

    bool puback_timeout = (m_last_puback > 0) && (now - m_last_puback >= MQTT_PUBACK_TIMEOUT_MS);
    if (puback_timeout) {
        DBG.printf("[MQTT] Ghost connection: no PUBACK for %lus, destroying client\n",
                   (now - m_last_puback) / 1000);
        forceReconnect();
        return;
    }

    if (now - m_last_state_publish >= 10000) {
        publishStateData();
        m_last_state_publish = now;
    }
    if (!m_discovery_published) {
        publishDiscoveryConfig();
        m_discovery_published = true;
    }
    if (now - m_last_heartbeat >= 60000) {
        publishAvailability(true);
        m_last_heartbeat = now;
    }
}

bool MQTTService::isConnected() { return m_connected; }

bool MQTTService::connect() {
    if (!checkWifiConnected()) {
        return false;
    }

    // 先断开旧连接/清理残留状态
    if (m_mqtt_client) {
        m_mqtt_client->clearQueue();
        m_mqtt_client->disconnect(true);  // force=true 强制关闭底层 TCP
    }
    m_connected = false;
    m_consecutive_failures = 0;
    m_connected_since = 0;
    m_force_disconnect_pending = false;  // 连接尝试已开始，清除冷却标记

    // 配置 AsyncMqttClient
    m_mqtt_client->setServer(m_mqtt_broker, m_mqtt_port);
    m_mqtt_client->setClientId(m_device_id);
    m_mqtt_client->setKeepAlive(MQTT_KEEPALIVE);

    if (strlen(m_mqtt_username) > 0) {
        m_mqtt_client->setCredentials(m_mqtt_username, m_mqtt_password);
    }

#if ASYNC_TCP_SSL_ENABLED
    if (m_use_tls) {
        m_mqtt_client->setSecure(true);
    }
#endif
    m_mqtt_client->connect();

    // 返回 true 表示连接尝试已发起，实际结果由 onConnect/onDisconnect 回调更新
    return true;
}

void MQTTService::disconnect() {
    if (m_connected) {
        publishAvailability(false);
    }
    if (m_mqtt_client) {
        m_mqtt_client->disconnect();
    }
    m_connected = false;
    m_consecutive_failures = 0;
}

void MQTTService::forceReconnect() {
    DBG.println(F("[MQTT] Force reconnect: clearing stale state"));
    if (m_connected) {
        publishAvailability(false);
    }
    m_connected = false;
    m_consecutive_failures = 0;
    m_connected_since = 0;
    if (m_mqtt_client) {
        m_mqtt_client->clearQueue();
        m_mqtt_client->disconnect(true);  // force=true 强制关闭底层 TCP
    }
    // 标记强制断开，启动冷却期让 TCP 资源完全释放后再重连
    m_force_disconnect_pending = true;
    m_force_disconnect_time = millis();
    m_last_reconnect_attempt = millis();  // 冷却期结束后立即可尝试重连
}

// =============================================================================
// AsyncMqttClient 回调
// =============================================================================
void MQTTService::onMqttConnect(bool sessionPresent) {
    DBG.printf("[MQTT] onConnect: sessionPresent=%s\n", sessionPresent ? "true" : "false");
    if (s_instance) {
        s_instance->m_connected = true;
        s_instance->m_connected_since = millis();
        s_instance->m_last_puback = millis();
        s_instance->m_consecutive_failures = 0;
        s_instance->m_reconnect_backoff_ms = MQTT_RECONNECT_BASE_MS;  // 连接成功，退避归位
        s_instance->subscribeCommandTopics();
        s_instance->publishAvailability(true);
    }
}

void MQTTService::onMqttDisconnect(int reason) {
    DBG.printf("[MQTT] onDisconnect: reason=%d\n", reason);
    if (s_instance) {
        s_instance->m_connected = false;
        s_instance->m_consecutive_failures = 0;
        // 连接失败/掉线：退避间隔翻倍（上限 MQTT_RECONNECT_MAX_MS）
        unsigned long nb = s_instance->m_reconnect_backoff_ms * 2;
        s_instance->m_reconnect_backoff_ms = (nb > MQTT_RECONNECT_MAX_MS) ? MQTT_RECONNECT_MAX_MS : nb;
    }
}

void MQTTService::onMqttMessage(char* topic, char* payload, int properties, size_t len, size_t index, size_t total) {
    (void)properties;
    if (index != 0 || total != len) {
        DBG.println(F("[MQTT] Chunked payload ignored"));
        return;
    }
    if (s_instance) {
        s_instance->handleCommand(topic, (const char*)payload, len);
    }
}

void MQTTService::onMqttPublish(uint16_t packetId) {
    if (s_instance) {
        s_instance->m_last_puback = millis();
    }
}

// =============================================================================
// 订阅命令
// =============================================================================
void MQTTService::subscribeCommandTopics() {
    if (!m_connected) {
        return;
    }
    char t[128];
    snprintf(t, sizeof(t), "%s/command/led_brightness/set", m_topic_base);
    m_mqtt_client->subscribe(t, 0);
    snprintf(t, sizeof(t), "%s/command/buzzer_volume/set", m_topic_base);
    m_mqtt_client->subscribe(t, 0);
    snprintf(t, sizeof(t), "%s/command/hid_report_mode/set", m_topic_base);
    m_mqtt_client->subscribe(t, 0);
}

void MQTTService::setDeviceIdentifier(const char* identifier) {
    if (identifier && strlen(identifier)) {
        snprintf(m_device_id, sizeof(m_device_id), "ups-%s", identifier);
        snprintf(m_topic_base, sizeof(m_topic_base), "ups-%s", identifier);
        m_discovery_published = false;
    }
}

// =============================================================================
// 发布辅助
// =============================================================================
bool MQTTService::publishPayload(const char* topic, const uint8_t* payload, size_t length, uint8_t qos, bool retain) {
    if (!m_connected || !m_mqtt_client) return false;
    uint16_t packetId = m_mqtt_client->publish(topic, qos, retain, reinterpret_cast<const char*>(payload), length);
    if (packetId != 0) {
        return true;
    } else {
        m_consecutive_failures++;
        return false;
    }
}

// =============================================================================
// Discovery 配置
// =============================================================================
bool MQTTService::publishDiscoveryConfig() {
    if (!m_connected) {
        return false;
    }

    // 电池传感器
    publishSensorDiscovery("bms_soc", I18n::get(STR_MQTT_BMS_SOC), "battery", "measurement", "%",
                          "{{ value_json.bms.soc }}");
    publishSensorDiscovery("bms_soh", I18n::get(STR_MQTT_BMS_SOH), "battery", "measurement", "%",
                          "{{ value_json.bms.soh }}");
    publishSensorDiscovery("bms_voltage", I18n::get(STR_MQTT_BMS_VOLTAGE), "voltage", "measurement", "mV",
                          "{{ value_json.bms.voltage }}");
    publishSensorDiscovery("bms_current", I18n::get(STR_MQTT_BMS_CURRENT), "current", "measurement", "mA",
                          "{{ value_json.bms.current }}");
    publishSensorDiscovery("bms_temperature", I18n::get(STR_MQTT_BMS_TEMPERATURE), "temperature", "measurement", "°C",
                          "{{ value_json.bms.temperature }}");
    publishSensorDiscovery("bms_capacity_remaining", I18n::get(STR_MQTT_BMS_CAPACITY), "battery_capacity", "measurement", "mAh",
                          "{{ value_json.bms.capacity_remaining }}");
    publishSensorDiscovery("bms_cycle_count", I18n::get(STR_MQTT_BMS_CYCLE_COUNT), nullptr, "measurement", nullptr,
                          "{{ value_json.bms.cycle_count }}");
    publishSensorDiscovery("bms_self_consumption", I18n::get(STR_MQTT_BMS_SELF_CONSUMPTION), "current", "measurement", "mA",
                          "{{ value_json.bms.self_consumption }}");

    // 单体电压 (Cell 1-5)
    char cellName[32];
    for (int i = 1; i <= 5; i++) {
        snprintf(cellName, sizeof(cellName), I18n::get(STR_MQTT_CELL_VOLTAGE), i);
        char cellKey[20];
        snprintf(cellKey, sizeof(cellKey), "bms_cell_%d", i);
        char cellTemplate[64];
        snprintf(cellTemplate, sizeof(cellTemplate), "{{ value_json.bms.cell_%d }}", i);
        publishSensorDiscovery(cellKey, cellName, "voltage", "measurement", "mV", cellTemplate);
    }
    publishSensorDiscovery("bms_cell_min", I18n::get(STR_MQTT_CELL_MIN), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_min }}");
    publishSensorDiscovery("bms_cell_max", I18n::get(STR_MQTT_CELL_MAX), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_max }}");
    publishSensorDiscovery("bms_cell_avg", I18n::get(STR_MQTT_CELL_AVG), "voltage", "measurement", "mV",
                          "{{ value_json.bms.cell_avg }}");

    // 单体内阻 (Cell 1-5)
    char irName[32];
    for (int i = 1; i <= 5; i++) {
        snprintf(irName, sizeof(irName), I18n::get(STR_MQTT_CELL_IR), i);
        char irKey[20];
        snprintf(irKey, sizeof(irKey), "bms_cell_%d_ir", i);
        char irTemplate[64];
        snprintf(irTemplate, sizeof(irTemplate), "{{ value_json.bms.cell_ir[%d] }}", i - 1);
        publishSensorDiscovery(irKey, irName, nullptr, "measurement", "mΩ", irTemplate);
    }
    publishSensorDiscovery("bms_ir_sample_count", I18n::get(STR_MQTT_IR_SAMPLE_COUNT), nullptr, "measurement", nullptr,
                          "{{ value_json.bms.ir_sample_count }}");

    // 电源传感器
    publishSensorDiscovery("power_input_voltage", I18n::get(STR_MQTT_INPUT_VOLTAGE), "voltage", "measurement", "mV",
                          "{{ value_json.power.input_voltage }}");
    publishSensorDiscovery("power_input_current", I18n::get(STR_MQTT_INPUT_CURRENT), "current", "measurement", "mA",
                          "{{ value_json.power.input_current }}");
    publishSensorDiscovery("power_output_power", I18n::get(STR_MQTT_OUTPUT_POWER), "power", "measurement", "W",
                          "{{ value_json.power.output_power }}");
    publishSensorDiscovery("power_battery_voltage", I18n::get(STR_MQTT_BATT_VOLTAGE_ADC), "voltage", "measurement", "mV",
                          "{{ value_json.power.battery_voltage }}");
    publishSensorDiscovery("power_battery_current", I18n::get(STR_MQTT_BATT_CURRENT_ADC), "current", "measurement", "mA",
                          "{{ value_json.power.battery_current }}");

    // 二进制传感器
    publishBinarySensorDiscovery("ac_present", I18n::get(STR_MQTT_AC_POWER), "power",
                          "{{ 'true' if value_json.power.ac_present == true else 'false' }}");
    publishBinarySensorDiscovery("charger_enabled", I18n::get(STR_MQTT_CHARGER_ENABLED), "plug",
                          "{{ 'true' if value_json.power.charger_enabled == true else 'false' }}");
    publishBinarySensorDiscovery("balancing_active", I18n::get(STR_MQTT_BALANCING_ACTIVE), "running",
                          "{{ 'true' if value_json.bms.balancing_active == true else 'false' }}");
    publishBinarySensorDiscovery("wifi_connected", I18n::get(STR_MQTT_WIFI_CONNECTED), "connectivity",
                          "{{ 'true' if value_json.system.wifi_connected == true else 'false' }}");
    publishBinarySensorDiscovery("bms_fault", I18n::get(STR_MQTT_BMS_FAULT), "problem",
                          "{{ 'fault' if value_json.bms.fault_type != 'None' else 'None' }}", true);
    publishBinarySensorDiscovery("power_fault", I18n::get(STR_MQTT_POWER_FAULT), "problem",
                          "{{ 'fault' if value_json.power.fault_type != 'None' else 'None' }}", true);
    publishBinarySensorDiscovery("emergency_shutdown", I18n::get(STR_MQTT_EMERGENCY_SHUTDOWN), "problem",
                          "{{ 'true' if value_json.system.emergency_shutdown == true else 'false' }}");
    publishBinarySensorDiscovery("protection_over_current", I18n::get(STR_MQTT_PROT_OVER_CURRENT), "problem",
                          "{{ 'true' if value_json.protection.over_current == true else 'false' }}");
    publishBinarySensorDiscovery("protection_over_temp", I18n::get(STR_MQTT_PROT_OVER_TEMP), "problem",
                          "{{ 'true' if value_json.protection.over_temp == true else 'false' }}");
    publishBinarySensorDiscovery("protection_short_circuit", I18n::get(STR_MQTT_PROT_SHORT_CIRCUIT), "problem",
                          "{{ 'true' if value_json.protection.short_circuit == true else 'false' }}");

    // 系统传感器
    publishSensorDiscovery("system_uptime", I18n::get(STR_MQTT_SYSTEM_UPTIME), "duration", "measurement", "s",
                          "{{ value_json.system.uptime }}");
    publishSensorDiscovery("system_board_temperature", I18n::get(STR_MQTT_BOARD_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.board_temperature }}");
    publishSensorDiscovery("system_environment_temperature", I18n::get(STR_MQTT_ENV_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.environment_temperature }}");
    publishSensorDiscovery("system_board_temperature_sht", I18n::get(STR_MQTT_SHT_TEMP), "temperature", "measurement", "°C",
                          "{{ value_json.system.board_temperature_sht }}");
    publishSensorDiscovery("system_board_humidity", I18n::get(STR_MQTT_SHT_HUMID), "humidity", "measurement", "%",
                          "{{ value_json.system.board_humidity }}");
    publishSensorDiscovery("system_wifi_rssi", I18n::get(STR_MQTT_WIFI_RSSI), "signal_strength", "measurement", "dBm",
                          "{{ value_json.system.wifi_rssi }}");
    publishSensorDiscovery("system_firmware_version", I18n::get(STR_MQTT_FIRMWARE_VERSION), nullptr, nullptr, nullptr,
                          "{{ value_json.system.firmware_version }}");
    publishSensorDiscovery("system_power_mode", I18n::get(STR_MQTT_POWER_MODE), nullptr, nullptr, nullptr,
                          "{{ value_json.system.power_mode }}");
    publishSensorDiscovery("system_overall_status", I18n::get(STR_MQTT_OVERALL_STATUS), nullptr, nullptr, nullptr,
                          "{{ value_json.system.overall_status }}");
    publishSensorDiscovery("system_wifi_ssid", I18n::get(STR_MQTT_WIFI_SSID), nullptr, nullptr, nullptr,
                          "{{ value_json.system.wifi_ssid }}");

    // 控制实体
    publishNumberDiscovery("led_brightness", I18n::get(STR_MQTT_LED_BRIGHTNESS),
                          "command/led_brightness/set", 0, 100, 1, "%",
                          "{{ value_json.config.led_brightness }}");
    publishNumberDiscovery("buzzer_volume", I18n::get(STR_MQTT_BUZZER_VOLUME),
                          "command/buzzer_volume/set", 0, 100, 1, "%",
                          "{{ value_json.config.buzzer_volume }}");
    publishSelectDiscovery("hid_report_mode", I18n::get(STR_MQTT_HID_REPORT_MODE),
                          "command/hid_report_mode/set", "mAh,mWh,%",
                          "{{ value_json.config.hid_report_mode }}");
    return true;
}


// =============================================================================
// 传感器 Discovery
// =============================================================================
bool MQTTService::publishSensorDiscovery(const char* entity_id, const char* name,
                                         const char* device_class, const char* state_class,
                                         const char* unit, const char* value_template) {
    if (!m_connected) {
        return false;
    }

    StaticJsonDocument<512> doc;

    if (name) doc["name"] = name;
    if (device_class) doc["device_class"] = device_class;
    if (state_class) doc["state_class"] = state_class;
    if (unit) doc["unit_of_measurement"] = unit;
    doc["value_template"] = value_template ? value_template : "{{ value_json.value }}";

    char state_topic[96];
    snprintf(state_topic, sizeof(state_topic), "%s/%s", m_topic_base, TOPIC_STATE);
    doc["state_topic"] = state_topic;

    char unique_id[64];
    snprintf(unique_id, sizeof(unique_id), "%s-%s", m_device_id, entity_id);
    doc["unique_id"] = unique_id;

    JsonObject device = doc.createNestedObject("device");
    setupDeviceInfo(device);
    JsonObject avail = doc.createNestedObject("availability");
    char availability_topic[96];
    snprintf(availability_topic, sizeof(availability_topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    avail["topic"] = availability_topic;
    char topic[128];
    snprintf(topic, sizeof(topic), "%s/sensor/%s/%s/config", "homeassistant", m_device_id, entity_id);

    char buf[768];
    size_t len = serializeJson(doc, buf, sizeof(buf));
    if (len >= sizeof(buf) - 1) {
        return false;
    }
    return publishPayload(topic, (const uint8_t*)buf, len, 0, true);
}

bool MQTTService::publishBinarySensorDiscovery(const char* entity_id, const char* name,
                                               const char* device_class, const char* value_template,
                                               bool is_fault_sensor) {
    if (!m_connected) {
        return false;
    }
    StaticJsonDocument<512> doc;
    if (name) doc["name"] = name;
    if (device_class) doc["device_class"] = device_class;

    if (is_fault_sensor) {
        doc["payload_on"] = "fault";
        doc["payload_off"] = "None";
    } else {
        doc["payload_on"] = "true";
        doc["payload_off"] = "false";
    }
    doc["value_template"] = value_template ? value_template : "{{ value_json.value }}";

    char state_topic[96];
    snprintf(state_topic, sizeof(state_topic), "%s/%s", m_topic_base, TOPIC_STATE);
    doc["state_topic"] = state_topic;
    char uid[64]; snprintf(uid, sizeof(uid), "%s-%s", m_device_id, entity_id);
    doc["unique_id"] = uid;
    JsonObject dev = doc.createNestedObject("device");
    setupDeviceInfo(dev);
    JsonObject av = doc.createNestedObject("availability");
    char availability_topic[96];
    snprintf(availability_topic, sizeof(availability_topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    av["topic"] = availability_topic;
    char topic[128]; snprintf(topic, sizeof(topic), "%s/binary_sensor/%s/%s/config", "homeassistant", m_device_id, entity_id);
    char buf[768]; size_t len = serializeJson(doc, buf, sizeof(buf));
    return len < sizeof(buf) - 1 && publishPayload(topic, (const uint8_t*)buf, len, 0, true);
}

bool MQTTService::publishSwitchDiscovery(const char* entity_id, const char* name,
                                         const char* command_topic,
                                         const char* value_template) {
    if (!m_connected) {
        return false;
    }
    StaticJsonDocument<512> doc;
    if (name) doc["name"] = name;
    char ct[96];
    snprintf(ct, sizeof(ct), "%s/%s", m_topic_base, command_topic);
    doc["command_topic"] = ct;
    char state_topic[96];
    snprintf(state_topic, sizeof(state_topic), "%s/%s", m_topic_base, TOPIC_STATE);
    doc["state_topic"] = state_topic;
    doc["payload_on"] = true; doc["payload_off"] = false; doc["retain"] = true;
    doc["value_template"] = value_template ? value_template : "{{ value_json.value }}";
    char uid[64]; snprintf(uid, sizeof(uid), "%s-%s", m_device_id, entity_id);
    doc["unique_id"] = uid;
    JsonObject dev = doc.createNestedObject("device");
    setupDeviceInfo(dev);
    JsonObject av = doc.createNestedObject("availability");
    char availability_topic[96];
    snprintf(availability_topic, sizeof(availability_topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    av["topic"] = availability_topic;
    char topic[128]; snprintf(topic, sizeof(topic), "%s/switch/%s/%s/config", "homeassistant", m_device_id, entity_id);
    char buf[768]; size_t len = serializeJson(doc, buf, sizeof(buf));
    return len < sizeof(buf) - 1 && publishPayload(topic, (const uint8_t*)buf, len, 0, true);
}

bool MQTTService::publishNumberDiscovery(const char* entity_id, const char* name,
                                         const char* command_topic,
                                         int min, int max, int step, const char* unit,
                                         const char* value_template) {
    if (!m_connected) {
        return false;
    }
    StaticJsonDocument<512> doc;
    if (name) doc["name"] = name;
    char ct[96];
    snprintf(ct, sizeof(ct), "%s/%s", m_topic_base, command_topic);
    doc["command_topic"] = ct;
    char state_topic[96];
    snprintf(state_topic, sizeof(state_topic), "%s/%s", m_topic_base, TOPIC_STATE);
    doc["state_topic"] = state_topic;
    doc["min"] = min; doc["max"] = max; doc["step"] = step;
    if (unit) doc["unit_of_measurement"] = unit;
    doc["retain"] = true;
    doc["value_template"] = value_template ? value_template : "{{ value_json.value }}";
    char uid[64]; snprintf(uid, sizeof(uid), "%s-%s", m_device_id, entity_id);
    doc["unique_id"] = uid;
    JsonObject dev = doc.createNestedObject("device");
    setupDeviceInfo(dev);
    JsonObject av = doc.createNestedObject("availability");
    char availability_topic[96];
    snprintf(availability_topic, sizeof(availability_topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    av["topic"] = availability_topic;
    char topic[128]; snprintf(topic, sizeof(topic), "%s/number/%s/%s/config", "homeassistant", m_device_id, entity_id);
    char buf[768]; size_t len = serializeJson(doc, buf, sizeof(buf));
    return len < sizeof(buf) - 1 && publishPayload(topic, (const uint8_t*)buf, len, 0, true);
}

bool MQTTService::publishSelectDiscovery(const char* entity_id, const char* name,
                                         const char* command_topic,
                                         const char* options,
                                         const char* value_template) {
    if (!m_connected) {
        return false;
    }
    StaticJsonDocument<512> doc;
    if (name) doc["name"] = name;
    char ct[96];
    snprintf(ct, sizeof(ct), "%s/%s", m_topic_base, command_topic);
    doc["command_topic"] = ct;
    char state_topic[96];
    snprintf(state_topic, sizeof(state_topic), "%s/%s", m_topic_base, TOPIC_STATE);
    doc["state_topic"] = state_topic;
    doc["retain"] = true;
    doc["value_template"] = value_template ? value_template : "{{ value_json.value }}";
    JsonArray opts = doc.createNestedArray("options");
    const char* p = options;
    while (p && *p) {
        const char* comma = strchr(p, ',');
        size_t olen = comma ? (comma - p) : strlen(p);
        char opt[16];
        if (olen >= sizeof(opt)) olen = sizeof(opt) - 1;
        strncpy(opt, p, olen); opt[olen] = '\0';
        opts.add(opt);
        p = comma ? comma + 1 : nullptr;
    }
    char uid[64]; snprintf(uid, sizeof(uid), "%s-%s", m_device_id, entity_id);
    doc["unique_id"] = uid;
    JsonObject dev = doc.createNestedObject("device");
    setupDeviceInfo(dev);
    JsonObject av = doc.createNestedObject("availability");
    char availability_topic[96];
    snprintf(availability_topic, sizeof(availability_topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    av["topic"] = availability_topic;
    char topic[128]; snprintf(topic, sizeof(topic), "%s/select/%s/%s/config", "homeassistant", m_device_id, entity_id);
    char buf[768]; size_t len = serializeJson(doc, buf, sizeof(buf));
    bool result = len < sizeof(buf) - 1 && publishPayload(topic, (const uint8_t*)buf, len, 0, true);
    return result;
}

bool MQTTService::publishStateData() {
    if (!m_connected || !m_state) {
        return false;
    }

    // 复用成员级 JSON 文档，避免每 10 秒 new/delete 导致堆碎片化
    m_state_doc.clear();

    // BMS
    JsonObject bms = m_state_doc.createNestedObject("bms");
    bms["soc"] = m_state->bms.soc;
    bms["soh"] = m_state->bms.soh;
    bms["chemistry"] = getChemistryLimits((BatteryChemistry_t)m_state->bms.chemistry).name;
    bms["voltage"] = m_state->bms.voltage;
    bms["current"] = m_state->bms.current;
    bms["temperature"] = m_state->bms.temperature;
    bms["capacity_remaining"] = m_state->bms.capacity_remaining;
    bms["cycle_count"] = m_state->bms.cycle_count;
    bms["cell_1"] = m_state->bms.cell_voltages[0];
    bms["cell_2"] = m_state->bms.cell_voltages[1];
    bms["cell_3"] = m_state->bms.cell_voltages[2];
    bms["cell_4"] = m_state->bms.cell_voltages[3];
    bms["cell_5"] = m_state->bms.cell_voltages[4];
    bms["cell_min"] = m_state->bms.cell_voltage_min;
    bms["cell_max"] = m_state->bms.cell_voltage_max;
    bms["cell_avg"] = m_state->bms.cell_voltage_avg;
    bms["balancing_active"] = m_state->bms.balancing_active;
    bms["is_connected"] = m_state->bms.is_connected;
    bms["self_consumption"] = m_state->self_consumption_mA;
    bms["fault_type"] = getBmsFaultString(m_state->bms.fault_type);

    // 内阻数据
    JsonArray ir_arr = bms.createNestedArray("cell_ir");
    for (int i = 0; i < 5; i++) {
        ir_arr.add(serialized(String(m_state->bms.cell_internal_resistance[i], 1)));
    }
    bms["ir_sample_count"] = m_state->bms.ir_sample_count;

    // Power
    JsonObject power = m_state_doc.createNestedObject("power");
    power["input_voltage"] = m_state->power.input_voltage;
    power["input_current"] = m_state->power.input_current;
    power["output_power"] = m_state->power.output_power;
    power["battery_voltage"] = m_state->power.battery_voltage;
    power["battery_current"] = m_state->power.battery_current;
    power["ac_present"] = m_state->power.ac_present;
    power["charger_enabled"] = m_state->power.charger_enabled;
    power["fault_type"] = getPowerFaultString(m_state->power.fault_type);

    // System
    JsonObject system = m_state_doc.createNestedObject("system");
    system["uptime"] = m_state->system.uptime;
    system["board_temperature"] = m_state->system.board_temperature;
    system["environment_temperature"] = m_state->system.environment_temperature;
    system["board_temperature_sht"] = m_state->system.board_temperature_sht;
    system["board_humidity"] = m_state->system.board_humidity;
    system["wifi_connected"] = m_state->system.wifi_connected;
    system["wifi_rssi"] = m_state->system.wifi_rssi;
    system["wifi_ssid"] = m_state->system.wifi_ssid;
    system["firmware_version"] = m_state->system.firmware_version;
    system["power_mode"] = getPowerModeString(m_state->power_mode);
    system["overall_status"] = getOverallStatusString(m_state->overall_status);
    system["emergency_shutdown"] = m_state->emergency_shutdown;

    // Protection
    JsonObject prot = m_state_doc.createNestedObject("protection");
    prot["over_current"] = m_state->over_current_protection;
    prot["over_temp"] = m_state->over_temp_protection;
    prot["short_circuit"] = m_state->short_circuit_protection;

    // Config
    if (m_config) {
        JsonObject cfg = m_state_doc.createNestedObject("config");
        cfg["led_brightness"] = m_config->led_brightness;
        cfg["buzzer_enabled"] = m_config->buzzer_enabled;
        cfg["buzzer_volume"] = m_config->buzzer_volume;
        cfg["hid_report_mode"] = getHidReportModeString(m_config->hid_report_mode);
    }

    char topic[96];
    snprintf(topic, sizeof(topic), "%s/%s", m_topic_base, TOPIC_STATE);
    char buf[1536];
    size_t len = serializeJson(m_state_doc, buf, sizeof(buf));
    if (len >= sizeof(buf) - 1) {
        DBG.println("[MQTT] State JSON overflow, skipped");
        return false;
    }
    return publishPayload(topic, (const uint8_t*)buf, len, 1, false);
}

bool MQTTService::publishAvailability(bool online) {
    if (!m_connected) {
        return false;
    }
    char topic[128];
    snprintf(topic, sizeof(topic), "%s/%s", m_topic_base, TOPIC_AVAILABILITY);
    const char* payload = online ? "online" : "offline";
    bool result = publishPayload(topic, (const uint8_t*)payload, strlen(payload), 0, true);
    return result;
}

bool MQTTService::checkWifiConnected() { return WiFi.isConnected() && WiFi.status() == WL_CONNECTED; }

/**
 * @brief 设置 Home Assistant 设备信息
 * @param device JsonObject 引用，用于填充设备信息
 */
void MQTTService::setupDeviceInfo(JsonObject device) {
    device["identifiers"][0] = m_device_id;
    device["name"] = "UPS";
    device["manufacturer"] = "OpenUPS";
    device["model"] = "ESP32-S3";
    device["sw_version"] = FIRMWARE_ID_TAG;
    setupDeviceConfigUrl(device);
}

void MQTTService::setupDeviceConfigUrl(JsonObject device) {
    char config_url[32];
    snprintf(config_url, sizeof(config_url), "http://%s/", WiFi.localIP().toString().c_str());
    device["configuration_url"] = config_url;
}

void MQTTService::handleCommand(const char* topic, const char* payload, unsigned int length) {
    const char* cmd = strstr(topic, "/command/");
    if (!cmd) return;
    cmd += 9;
    const char* suffix = strstr(cmd, "/set");
    if (!suffix) return;
    size_t cmd_len = (size_t)(suffix - cmd);
    if (cmd_len == 0 || cmd_len >= MQTT_CMD_NAME_MAX) {
        DBG.println(F("[MQTT] Command name length invalid, ignored"));
        return;
    }
    char cmd_name[MQTT_CMD_NAME_MAX];
    memcpy(cmd_name, cmd, cmd_len);
    cmd_name[cmd_len] = '\0';

    char payload_str[MQTT_PAYLOAD_MAX + 1];
    if (length == 0 || length > MQTT_PAYLOAD_MAX) {
        DBG.printf("[MQTT] Payload empty or oversized (%u), ignored\n", length);
        return;
    }
    memcpy(payload_str, payload, length);
    payload_str[length] = '\0';
    if (strlen(payload_str) != length) {
        DBG.println(F("[MQTT] Payload contains NUL, ignored"));
        return;
    }
    DBG.printf("[MQTT] Cmd: %s = %s\n", cmd_name, payload_str);
    
    // 检查配置指针有效性
    if (!m_config) {
        DBG.println("[MQTT] Config not available, command ignored");
        return;
    }
    
    // 创建配置副本（所有命令共用）
    Configuration config_copy;
    memcpy(&config_copy, m_config, sizeof(Configuration));
    
    bool config_changed = false;
    
    // 根据命令类型处理
    if (strcmp(cmd_name, "hid_report_mode") == 0) {
        uint8_t new_mode = 0;
        
        // 将字符串值转换为数字索引
        if (strcmp(payload_str, "mAh") == 0) {
            new_mode = 0;
        } else if (strcmp(payload_str, "mWh") == 0) {
            new_mode = 1;
        } else if (strcmp(payload_str, "%") == 0) {
            new_mode = 2;
        } else if (!parseUint8Strict(payload_str, 0, 2, new_mode)) {
            DBG.printf("[MQTT] Invalid hid_report_mode value: %s\n", payload_str);
            return;
        }
        
        // 检查是否需要更新
        if (m_config->hid_report_mode != new_mode) {
            config_copy.hid_report_mode = new_mode;
            config_changed = true;
            DBG.printf("[MQTT] hid_report_mode change requested: %d (%s)\n", new_mode, payload_str);
        }
    }
    else if (strcmp(cmd_name, "buzzer_volume") == 0) {
        uint8_t new_volume = 0;
        if (!parseUint8Strict(payload_str, 0, 100, new_volume)) {
            DBG.printf("[MQTT] Invalid buzzer_volume value: %s (must be 0-100)\n", payload_str);
            return;
        }
        
        // 检查是否需要更新
        if (m_config->buzzer_volume != new_volume) {
            config_copy.buzzer_volume = new_volume;
            config_changed = true;
            DBG.printf("[MQTT] buzzer_volume change requested: %d\n", new_volume);
        }
    }
    else if (strcmp(cmd_name, "led_brightness") == 0) {
        uint8_t new_brightness = 0;
        if (!parseUint8Strict(payload_str, 0, 100, new_brightness)) {
            DBG.printf("[MQTT] Invalid led_brightness value: %s (must be 0-100)\n", payload_str);
            return;
        }
        
        // 检查是否需要更新
        if (m_config->led_brightness != new_brightness) {
            config_copy.led_brightness = new_brightness;
            config_changed = true;
            DBG.printf("[MQTT] led_brightness change requested: %d\n", new_brightness);
        }
    }
    else {
        // 未知命令
        DBG.printf("[MQTT] Unknown command: %s\n", cmd_name);
        return;
    }
    
    // 如果配置有变更，发布事件
    if (config_changed) {
        EventBus::getInstance().publish(EVT_CONFIG_SYSTEM_CHANGE_REQUEST, &config_copy);
    }
}

// =============================================================================
// 辅助方法实现
// =============================================================================

const char* MQTTService::getHidReportModeString(uint8_t mode) const {
    switch (mode) {
        case 0: return "mAh";
        case 1: return "mWh";
        case 2: return "%";
        default: return "unknown";
    }
}

const char* MQTTService::getBmsFaultString(uint8_t fault) const {
    switch (fault) {
        case BMS_FAULT_NONE: return "None";
        case BMS_FAULT_OVER_VOLTAGE: return "Over Voltage";
        case BMS_FAULT_UNDER_VOLTAGE: return "Under Voltage";
        case BMS_FAULT_OVER_CURRENT: return "Over Current";
        case BMS_FAULT_SHORT_CIRCUIT: return "Short Circuit";
        case BMS_FAULT_OVER_TEMP: return "Over Temperature";
        case BMS_FAULT_CHIP_ERROR: return "Chip Error";
        case BMS_FAULT_PASSIVE_SHUTDOWN: return "Passive Shutdown";
        default: return "Unknown";
    }
}

const char* MQTTService::getPowerFaultString(uint8_t fault) const {
    switch (fault) {
        case POWER_FAULT_NONE: return "None";
        case POWER_FAULT_CHIP_ERROR: return "Chip Error";
        case POWER_FAULT_OVER_CURRENT: return "Over Current";
        case POWER_FAULT_OVER_TEMPERATURE: return "Over Temperature";
        case POWER_FAULT_INPUT_OVERVOLTAGE: return "Input Overvoltage";
        case POWER_FAULT_INPUT_UNDERVOLTAGE: return "Input Undervoltage";
        case POWER_FAULT_BATTERY_OVERVOLTAGE: return "Battery Overvoltage";
        case POWER_FAULT_BATTERY_UNDERVOLTAGE: return "Battery Undervoltage";
        case POWER_FAULT_SHORT_CIRCUIT: return "Short Circuit";
        case POWER_FAULT_CHARGE_TIMEOUT: return "Charge Timeout";
        case POWER_FAULT_I2C_COMMUNICATION: return "I2C Communication Error";
        default: return "Unknown";
    }
}

const char* MQTTService::getPowerModeString(uint8_t mode) const {
    switch (mode) {
        case POWER_MODE_AC: return "AC";
        case POWER_MODE_BATTERY: return "Battery";
        case POWER_MODE_HYBRID: return "Hybrid";
        case POWER_MODE_CHARGING: return "Charging";
        default: return "Unknown";
    }
}

const char* MQTTService::getOverallStatusString(uint8_t status) const {
    switch (status) {
        case OVERALL_STATUS_NORMAL: return "Normal";
        case OVERALL_STATUS_WARNING: return "Warning";
        case OVERALL_STATUS_FAULT: return "Fault";
        default: return "Unknown";
    }
}
