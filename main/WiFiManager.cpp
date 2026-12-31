#include "WiFiManager.h"
#include "hardware_interface.h"
#include "pins_config.h"
#include "runtime.h"
#include "event_bus.h"
#include <esp_wifi.h>
#include <esp_wifi_default.h>
#include <esp_event.h>
#include <esp_log.h>
#include <cstring>

WiFiManager::Network WiFiManager::extract(const Configuration &c) {
    Network n{};
    strlcpy(n.ssid,c.wifi_ssid,sizeof(n.ssid));
    strlcpy(n.pass,c.wifi_pass,sizeof(n.pass));
    snprintf(n.name,sizeof(n.name),"OpenUPS-%.4s",strlen(c.identifier)==4 ? c.identifier : "0000");
    if ((n.fixed=c.use_static_ip)) {
        strlcpy(n.ip,c.static_ip,sizeof(n.ip));
        strlcpy(n.mask,c.static_subnet,sizeof(n.mask));
        strlcpy(n.gw,c.static_gateway,sizeof(n.gw));
        strlcpy(n.dns,c.static_dns,sizeof(n.dns));
    }
    return n;
}
void WiFiManager::changed(EventType,void *arg) {
    if (!wifiManager || !arg) return;
    auto &w=*wifiManager;
    std::lock_guard lock(w.guard);
    w.next=extract(*static_cast<Configuration*>(arg));
    w.pending=true;
    w.received=millis();
}
void WiFiManager::begin(const Configuration *cfg) {
    current=extract(*cfg);
    EVENT_BUS.subscribe(EVT_CONFIG_WIFI_CHANGED,changed);
    initialize();
}
void WiFiManager::initialize() {
    lastAttempt=millis();
    if (!sta || !ap) {
        esp_netif_config_t station=ESP_NETIF_DEFAULT_WIFI_STA();
        esp_netif_config_t accessPoint=ESP_NETIF_DEFAULT_WIFI_AP();
        sta=esp_netif_new(&station);
        ap=esp_netif_new(&accessPoint);
        if (!sta || !ap || esp_netif_attach_wifi_station(sta)!=ESP_OK || esp_netif_attach_wifi_ap(ap)!=ESP_OK ||
            esp_wifi_set_default_wifi_sta_handlers()!=ESP_OK || esp_wifi_set_default_wifi_ap_handlers()!=ESP_OK) {
            if (sta) esp_netif_destroy_default_wifi(sta);
            if (ap) esp_netif_destroy_default_wifi(ap);
            sta=ap=nullptr;
            ESP_LOGE("net","Wi-Fi interface creation failed");
            return;
        }
    }
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable=false;
    if (sta && ap && !driverReady) driverReady=esp_wifi_init(&init)==ESP_OK;
    if (!driverReady || esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK) {
        ESP_LOGE("net","Wi-Fi init failed");
        return;
    }
    auto handler=[](void *ctx,esp_event_base_t base,int32_t id,void*) {
        auto &w=*static_cast<WiFiManager*>(ctx);
        if (base==IP_EVENT && id==IP_EVENT_STA_GOT_IP) w.connected=true;
        if ((base==WIFI_EVENT && (id==WIFI_EVENT_STA_DISCONNECTED || id==WIFI_EVENT_STA_STOP)) ||
            (base==IP_EVENT && id==IP_EVENT_STA_LOST_IP)) w.connected=false;
    };
    if (!wifiHandler) wifiHandler=esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,handler,this)==ESP_OK;
    if (!wifiHandler || esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,handler,this)!=ESP_OK) return;
    initialized=true;
    apply();
}
void WiFiManager::startAPMode(const char *password) {
    wifi_config_t conf{};
    strlcpy((char*)conf.ap.ssid,current.name,sizeof(conf.ap.ssid));
    strlcpy((char*)conf.ap.password,password,sizeof(conf.ap.password));
    conf.ap.authmode=WIFI_AUTH_WPA2_PSK;
    conf.ap.max_connection=3;
    conf.ap.channel=1;
    apMode=true;
    started=esp_wifi_set_mode(WIFI_MODE_AP)==ESP_OK && esp_wifi_set_config(WIFI_IF_AP,&conf)==ESP_OK && esp_wifi_start()==ESP_OK;
    if (!started) ESP_LOGE("net","AP start failed");
    updateLEDStatus();
}
void WiFiManager::apply() {
    if (started) esp_wifi_stop();
    started=false;
    connected=false;
    lastAttempt=millis();
    if (!current.ssid[0]) return startAPMode();
    apMode=false;
    wifi_config_t conf{};
    memcpy(conf.sta.ssid,current.ssid,sizeof(conf.sta.ssid));
    strlcpy((char*)conf.sta.password,current.pass,sizeof(conf.sta.password));
    if (current.pass[0]) conf.sta.threshold.authmode=WIFI_AUTH_WPA_PSK;
    esp_netif_set_hostname(sta,current.name);
    esp_netif_ip_info_t ip{};
    bool fixed=false;
    if (current.fixed && esp_netif_str_to_ip4(current.ip,&ip.ip)==ESP_OK && ip.ip.addr &&
        esp_netif_str_to_ip4(current.mask,&ip.netmask)==ESP_OK && ip.netmask.addr) {
        esp_netif_str_to_ip4(current.gw,&ip.gw);
        esp_netif_dhcpc_stop(sta);
        fixed=esp_netif_set_ip_info(sta,&ip)==ESP_OK;
        esp_netif_dns_info_t dns{};
        dns.ip.type=ESP_IPADDR_TYPE_V4;
        if (esp_netif_str_to_ip4(current.dns,&dns.ip.u_addr.ip4)!=ESP_OK || !dns.ip.u_addr.ip4.addr) dns.ip.u_addr.ip4=ip.gw;
        esp_netif_set_dns_info(sta,ESP_NETIF_DNS_MAIN,&dns);
    }
    if (!fixed) esp_netif_dhcpc_start(sta);
    started=esp_wifi_set_mode(WIFI_MODE_STA)==ESP_OK && esp_wifi_set_config(WIFI_IF_STA,&conf)==ESP_OK && esp_wifi_start()==ESP_OK;
    if (started) ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_connect());
    else ESP_LOGE("net","STA start failed");
    updateLEDStatus();
}
void WiFiManager::disconnect() {
    esp_wifi_disconnect();
    connected=false;
    updateLEDStatus();
}
void WiFiManager::loop() {
    if (!initialized) {
        if (millis()-lastAttempt>=10000) initialize();
        return;
    }
    bool reload=false;
    {
        std::lock_guard lock(guard);
        if (pending && millis()-received>=1500) {
            pending=false;
            reload=!(current==next);
            current=next;
        }
    }
    if (reload) apply();
    uint32_t now=millis();
    if (now-lastTick<1000) return;
    lastTick=now;
    if (sta && !connected && now-lastAttempt>=10000) {
        lastAttempt=now;
        if (!started) apply();
        else if (!apMode) esp_wifi_connect();
    }
    updateLEDStatus();
}
void WiFiManager::updateLEDStatus() {
    bool ok=connected;
    hardware->setLED(WIFI_SUCCESS_LED_PIN,ok?LED_MODE_ON:LED_MODE_OFF);
    hardware->setLED(WIFI_FAIL_LED_PIN,ok?LED_MODE_OFF:apMode?LED_MODE_BLINK_SLOW:LED_MODE_BLINK_FAST);
}
std::string WiFiManager::getIPAddress() const {
    esp_netif_ip_info_t ip{};
    if (!connected || esp_netif_get_ip_info(sta,&ip)!=ESP_OK) return {};
    char text[16];
    snprintf(text,sizeof(text),IPSTR,IP2STR(&ip.ip));
    return text;
}
