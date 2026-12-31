#pragma once
#include "data_structures.h"
#include "mqtt_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "mqtt_command.h"
#include "service_memory.h"
#include <atomic>
#include <string>
#include <string_view>

#define MQTT_RECONNECT_COOLDOWN_MS  3000UL
#define MQTT_RECONNECT_BASE_MS      5000UL
#define MQTT_RECONNECT_MAX_MS       60000UL

#define MQTT_KEEPALIVE 60
inline constexpr const char* TOPIC_AVAILABILITY = "availability";
inline constexpr const char* TOPIC_STATE = "state";

class MQTTService {
public:

    MQTTService();
    ~MQTTService();

    bool begin(Configuration* config, System_Global_State* state);

    void loop(System_Global_State& state);

    bool isConnected();
    bool isConfigured() const { return m_configured; }

    bool connect();

    void disconnect();

    void forceReconnect();

    bool publishDiscoveryConfig();

    bool publishStateData();

    void setDeviceIdentifier(const char* identifier);

    void setBrokerAddress(const char* broker);

    void setBrokerPort(uint16_t port);

    void setBrokerCredentials(const char* username, const char* password);

    static void setStaticInstance(MQTTService* instance);

    bool publishSensorDiscovery(const char* entity_id, const char* name,
                                const char* device_class, const char* state_class,
                                const char* unit, const char* value_template);

    bool publishBinarySensorDiscovery(const char* entity_id, const char* name,
                                      const char* device_class, const char* value_template,
                                      bool is_fault_sensor = false);

    bool publishSwitchDiscovery(const char* entity_id, const char* name,
                                const char* command_topic,
                                 const char* value_template = nullptr);

    bool publishNumberDiscovery(const char* entity_id, const char* name,
                                const char* command_topic,
                                int min, int max, int step, const char* unit,
                                const char* value_template = nullptr);

    bool publishSelectDiscovery(const char* entity_id, const char* name,
                                const char* command_topic,
                                const char* options,
                                const char* value_template = nullptr);
private:
    static std::atomic<MQTTService *> instance_;
    struct Broker {
        char device[32] = "ups-default", host[64]{}, user[64]{}, password[64]{};
        uint16_t port = 0;
        bool operator==(const Broker &) const;
    } requested_, observed_;
    struct Controls {
        uint8_t led_brightness, buzzer_volume, hid_report_mode;
        bool buzzer_enabled;
        bool operator==(const Controls &) const;
    };
    struct Snapshot {
        Broker broker;
        Controls controls;
        BMS_State bms;
        Power_State power;
        System_Info system;
        float self_consumption_mA;
        uint8_t power_mode, overall_status;
        bool emergency_shutdown, over_current_protection, over_temp_protection, short_circuit_protection;
        uint32_t generation;
    } latest_{};
    struct Incoming { notify::Command command; uint32_t generation; };
    Configuration *active_ = nullptr;
    uint32_t generation_ = 0;
    bool settingsChanged_ = false;
    static Broker settings(const Configuration &);
    void snapshot(const System_Global_State &);
    QueueHandle_t snapshots_ = nullptr, custom_ = nullptr;
    TaskHandle_t worker_ = nullptr;
    SemaphoreHandle_t stopped_ = nullptr;
    enum class Request { none, start, stop, reconnect };
    std::atomic<Request> request_{Request::none};
    std::atomic<bool> stopping_{false}, sendState_{false}, sendDiscovery_{false};
    static void run(void *);
    void tick();
    bool openClient();
    service_memory::Lease connecting_;
    void closeClient();
    void restartClient();
    bool sendSnapshot();
    bool sendEntities();
    esp_mqtt_client_handle_t client_ = nullptr;
    QueueHandle_t commands_ = nullptr;
    std::string device_;
    uint32_t clientGeneration_ = 0;
    bool enabled_ = false;
    std::atomic<bool> m_configured{false};
    enum class Link { idle, connecting, online, failed };
    std::atomic<Link> link_{Link::idle};
    std::atomic<uint32_t> ack_{0};
    uint32_t lastState_ = 0, lastBeat_ = 0, lastAttempt_ = 0, backoff_ = MQTT_RECONNECT_BASE_MS;
    bool discovery_ = false, subscribed_ = false;
    size_t cursor_ = 0, entity_ = 0;
    bool batch_ = false;
    static void event(void *, esp_event_base_t, int32_t, void *);
    void drainCommands();
    bool publish(const char *, const std::string &, int, bool);
    enum class Kind { sensor, binary, toggle, number, select };
    struct Entity {
        Kind kind;
        int min, max, step;
        bool fault;
        char text[512];
        uint16_t offsets[8];
    };
    void sendCustom();
    bool discover(Kind, const char *, const char *, const char *, const char * = nullptr,
                  const char * = nullptr, const char * = nullptr, const char * = nullptr,
                  const char * = nullptr, int = 0, int = 0, int = 0, bool = false);
    const char *getHidReportModeString(uint8_t) const;
    const char *getBmsFaultString(uint8_t) const;
    const char *getPowerFaultString(uint8_t) const;
    const char *getPowerModeString(uint8_t) const;
    const char *getOverallStatusString(uint8_t) const;
};
