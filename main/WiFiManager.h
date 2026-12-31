#pragma once
#include "data_structures.h"
#include "event_types.h"
#include <esp_netif.h>
#include <atomic>
#include <mutex>
#include <string>

class HardwareInterface;
class WiFiManager {
    HardwareInterface *hardware;
    esp_netif_t *sta=nullptr,*ap=nullptr;
    std::atomic<bool> connected{false};
    bool apMode=false, started=false, pending=false, initialized=false;
    bool driverReady=false, wifiHandler=false;
    void initialize();
    uint32_t lastAttempt=0,lastTick=0,received=0;
    struct Network {
        char ssid[33],pass[65],name[16];
        bool fixed;
        char ip[16],gw[16],mask[16],dns[16];
        bool operator==(const Network&) const = default;
    } current{},next{};
    std::mutex guard;
    static Network extract(const Configuration&);
    static void changed(EventType,void*);
    void updateLEDStatus();
    void apply();
public:
    explicit WiFiManager(HardwareInterface *hw):hardware(hw){}
    void begin(const Configuration *cfg);
    void loop();
    void startAPMode(const char *password="12345678");
    void disconnect();
    bool isConnected() const { return connected.load(); }
    bool isStarted() const { return started; }
    std::string getIPAddress() const;
};
extern WiFiManager *wifiManager;
