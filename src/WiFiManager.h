#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <WiFi.h>
#include "src/pins_config.h"
#include "src/hardware_interface.h"

class WiFiManager {
public:
    struct NetCfg {
        char ssid[50];
        char pass[50];
        bool useStatic;
        char ip[16];
        char gateway[16];
        char subnet[16];
        char dns[16];
    };

    WiFiManager(HardwareInterface* hw);
    void begin(const Configuration* config);
    void startAPMode(const char* apPassword = "12345678");
    void loop();
    bool isConnected() const { return WiFi.status() == WL_CONNECTED; }
    String getIPAddress() const { return isConnected() ? WiFi.localIP().toString() : ""; }
    void disconnect();
    void subscribeToWiFiConfigEvents();

private:
    HardwareInterface* hardware;
    char _ssid[33];      // WiFi SSID 最大 32 字节 + '\0'
    char _password[65];  // WiFi 密码最大 64 字节 + '\0'
    char _deviceName[16];
    bool _isAPMode;
    unsigned long _lastConnectAttempt;
    unsigned long _lastTick;  // 上次周期性检查时间
    NetCfg _appliedNet;       // 最近一次已保存/已应用到网络接口的网络配置快照
    NetCfg _pendingNet;       // 待延迟应用的网络配置副本
    bool _appliedNetValid;
    volatile bool _reloadPending;
    unsigned long _reloadAt;

    static constexpr unsigned long RECONNECT_INTERVAL = 10000;
    static constexpr unsigned long TICK_INTERVAL = 1000;  // 周期性检查间隔 1s，减少发热
    static constexpr unsigned long APPLY_DELAY = 1500;    // 事件后延迟应用，保证 HTTP 响应先发出

    void updateLEDStatus();
    void applyNetworkConfig(const NetCfg& net);
    void fillNetCfg(NetCfg& dst, const Configuration& src) const;
    void applyPendingNetwork(const NetCfg& net);
    void generateDeviceName(const char* identifier);
    bool isSSIDEmpty() const { return strlen(_ssid) == 0; }
    static void onWiFiConfigChanged(EventType, void* param);
    void handleWiFiConfigChange(const Configuration* newConfig);
};

#endif // WIFI_MANAGER_H
