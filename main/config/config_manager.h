#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include "data_structures.h"
#include "event_types.h"
#include "webhook_types.h"
#include "bms.h"
#include "power_management.h"

struct ConfigCommitResult {
    bool success;
    bool system_changed;
    bool bms_changed;
    bool power_changed;
    bool wifi_changed;
    bool system_io_changed;
    bool hid_changed;
    bool mqtt_changed;
    bool chemistry_changed;
    bool restart_required;
    bool network_reconnect_required;
    bool applied_immediately;
    bool persistence_failed;
};

class ConfigManager {
public:
    ConfigManager();
    void begin();
    bool loadConfiguration(bool forceReset = false);
    bool saveConfiguration();
    void resetConfiguration();
    void resetWiFiConfig();
    void snapshotConfigurations(Configuration&, BMS_Config_t&, Power_Config_t&);
    bool commitConfiguration(const Configuration&, const BMS_Config_t&, const Power_Config_t&, ConfigCommitResult&);
    bool updateSystemConfig(const Configuration&, bool immediate = false);
    bool updateBMSConfig(const BMS_Config_t&, bool immediate = false);
    bool updatePowerConfig(const Power_Config_t&, bool immediate = false);
    bool validateCrossConfig(const BMS_Config_t&, const Power_Config_t&, bool strict);
    Configuration* getSystemConfig() { return &current.sys; }
    BMS_Config_t* getBMSConfig() { return &current.bms; }
    Power_Config_t* getPowerConfig() { return &current.power; }
    bool isConfigMode() const { return setup.load(); }
    bool loadWebhookConfig(WebhookConfig_t&);
    bool saveWebhookConfig(const WebhookConfig_t&);
    void loadWebhookDefaults(WebhookConfig_t&);
    bool validateWebhookConfig(const WebhookConfig_t&, char* reason = nullptr);
    bool hasWebCredentials() const;
    const char* getWebUsername() const { return credentials.username; }
    const char* getWebPassword() const { return ""; }
    bool hasWebPasswordHash() const;
    const uint8_t* getWebPasswordHash() const { return credentials.digest; }
    bool setWebCredentials(const char*, const char*);
    void clearWebCredentials();
    static void sha256Digest(const char*, uint8_t out[32]);

private:
    struct Payload {
        Configuration sys;
        BMS_Config_t bms;
        Power_Config_t power;
    } current{}, committed{};
    struct Credentials {
        char username[33];
        uint8_t digest[32];
        bool hashed;
    } credentials{};
    mutable std::recursive_mutex mutex;
    std::atomic<bool> setup{true};
    bool persisted = false;
    bool storageBlocked = true;
    std::atomic<bool> resetPending{false};
    bool clearWebhookFiles();
    bool publishing = false;
    static void defaults(Payload&);
    static void onConfigChangeRequest(EventType, void*);
    bool storeCredentials(const Credentials&);
    bool commit(const Payload&, ConfigCommitResult&, bool finishSetup);
    bool persist(const Payload&, bool pending);
};
