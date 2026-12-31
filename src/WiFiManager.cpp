#include "src/WiFiManager.h"
#include <Arduino.h>
#include "src/event_bus.h"
#include "src/debug.h"

static portMUX_TYPE g_wifiNetMux = portMUX_INITIALIZER_UNLOCKED;

WiFiManager::WiFiManager(HardwareInterface* hw) : hardware(hw), _isAPMode(false), _lastConnectAttempt(0), _lastTick(0), _appliedNetValid(false), _reloadPending(false), _reloadAt(0) {
    memset(_ssid, 0, sizeof(_ssid));
    memset(_password, 0, sizeof(_password));
    memset(_deviceName, 0, sizeof(_deviceName));
    memset(&_appliedNet, 0, sizeof(_appliedNet));
    memset(&_pendingNet, 0, sizeof(_pendingNet));
}

void WiFiManager::begin(const Configuration* config) {
    if (!config) return;

    generateDeviceName(config->identifier);
    subscribeToWiFiConfigEvents();
    
    // 复制字符串到本地缓冲区，避免指针指向同一内存
    strlcpy(_ssid, config->wifi_ssid, sizeof(_ssid));
    strlcpy(_password, config->wifi_pass, sizeof(_password));
    fillNetCfg(_appliedNet, *config);
    _appliedNetValid = true;

    if (isSSIDEmpty()) {
        startAPMode();
        return;
    }

    DBG.print(F("WiFi: "));
    DBG.println(_ssid);
    WiFi.mode(WIFI_STA);
    applyNetworkConfig(_appliedNet);
}

void WiFiManager::generateDeviceName(const char* identifier) {
    if (!identifier || strlen(identifier) != 4) {
        snprintf(_deviceName, sizeof(_deviceName), "OpenUPS-0000");
        return;
    }
    snprintf(_deviceName, sizeof(_deviceName), "OpenUPS-%s", identifier);
}

void WiFiManager::startAPMode(const char* apPassword) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(_deviceName, apPassword);
    DBG.print(F("AP: "));
    DBG.println(WiFi.softAPIP());
    _isAPMode = true;
    updateLEDStatus();
}

void WiFiManager::loop() {
    unsigned long now = millis();

    // 延迟应用待处理的网络配置（让 HTTP 响应先发出）
    if (_reloadPending) {
        NetCfg net;
        unsigned long when;
        bool due = false;
        portENTER_CRITICAL(&g_wifiNetMux);
        net = _pendingNet;
        when = _reloadAt;
        portEXIT_CRITICAL(&g_wifiNetMux);
        if (now - when >= APPLY_DELAY) {
            portENTER_CRITICAL(&g_wifiNetMux);
            if (_reloadPending && _reloadAt == when) {
                _reloadPending = false;
                due = true;
            }
            portEXIT_CRITICAL(&g_wifiNetMux);
        }
        if (due) {
            applyPendingNetwork(net);
        }
    }

    // 每秒执行一次周期性检查（包括 LED 更新和重连检测）
    if (now - _lastTick < TICK_INTERVAL) {
        return;
    }
    _lastTick = now;

    // AP 模式：仅更新 LED 状态
    if (_isAPMode) {
        updateLEDStatus();
        return;
    }

    wl_status_t status = WiFi.status();

    // 已连接：更新 LED 状态
    if (status == WL_CONNECTED) {
        updateLEDStatus();
        return;
    }

    // 以下状态允许重连尝试
    bool canReconnect = (status == WL_IDLE_STATUS || 
                         status == WL_NO_SSID_AVAIL || 
                         status == WL_CONNECT_FAILED || 
                         status == WL_CONNECTION_LOST);

    if (canReconnect && _ssid && now - _lastConnectAttempt >= RECONNECT_INTERVAL) {
        _lastConnectAttempt = now;
        WiFi.setHostname(_deviceName);
        WiFi.begin(_ssid, _password);
    }

    // 更新 LED 状态显示当前连接情况
    updateLEDStatus();
}

void WiFiManager::fillNetCfg(NetCfg& dst, const Configuration& src) const {
    strlcpy(dst.ssid, src.wifi_ssid, sizeof(dst.ssid));
    strlcpy(dst.pass, src.wifi_pass, sizeof(dst.pass));
    dst.useStatic = src.use_static_ip;
    strlcpy(dst.ip, src.static_ip, sizeof(dst.ip));
    strlcpy(dst.gateway, src.static_gateway, sizeof(dst.gateway));
    strlcpy(dst.subnet, src.static_subnet, sizeof(dst.subnet));
    strlcpy(dst.dns, src.static_dns, sizeof(dst.dns));
}

void WiFiManager::applyNetworkConfig(const NetCfg& net) {
    // esp32 core 3.3.x 恢复 DHCP 的条件是 local_ip==0，INADDR_NONE(0xFFFFFFFF) 会被当作静态地址下发
    IPAddress zero((uint32_t)0);
    bool applied = false;

    if (net.useStatic) {
        IPAddress ip, gw, sn, dns;
        bool parsed = ip.fromString(net.ip) && sn.fromString(net.subnet);
        if (!gw.fromString(net.gateway)) {
            DBG.println(F("NetCfg: gateway invalid, use 0.0.0.0"));
        }
        if (!dns.fromString(net.dns)) {
            DBG.println(F("NetCfg: dns invalid, use 0.0.0.0"));
        }
        if (parsed) {
            applied = WiFi.config(ip, gw, sn, dns);
            if (!applied) {
                DBG.println(F("NetCfg: WiFi.config(static) failed, fallback DHCP"));
            }
        } else {
            DBG.print(F("NetCfg: static ip/subnet invalid: "));
            DBG.print(net.ip);
            DBG.print('/');
            DBG.println(net.subnet);
        }
        if (!applied) {
            WiFi.config(zero, zero, zero);
        }
    } else {
        applied = WiFi.config(zero, zero, zero);
        if (!applied) {
            DBG.println(F("NetCfg: WiFi.config(dhcp) failed"));
        }
    }

    DBG.print(F("Connect: "));
    DBG.println(_ssid);
    WiFi.setHostname(_deviceName);
    WiFi.begin(_ssid, _password);
    _lastConnectAttempt = millis();
    updateLEDStatus();
}

void WiFiManager::disconnect() {
    WiFi.disconnect(true);
    _lastConnectAttempt = 0;
    updateLEDStatus();
}

void WiFiManager::updateLEDStatus() {
    if (!hardware) return;
    bool connected = WiFi.status() == WL_CONNECTED;
    hardware->setLED(WIFI_SUCCESS_LED_PIN, connected ? LED_MODE_ON : LED_MODE_OFF);
    hardware->setLED(WIFI_FAIL_LED_PIN, connected ? LED_MODE_OFF : (_isAPMode ? LED_MODE_BLINK_SLOW : LED_MODE_BLINK_FAST));
}

void WiFiManager::subscribeToWiFiConfigEvents() {
    EventBus::getInstance().subscribe(EVT_CONFIG_WIFI_CHANGED, onWiFiConfigChanged);
}

void WiFiManager::onWiFiConfigChanged(EventType, void* param) {
    if (!param) return;

    extern WiFiManager* wifiManager;
    if (wifiManager == nullptr) {
        DBG.println(F("[EVENT] ERROR: Wifimanager is null"));
        return;
    }

    wifiManager->handleWiFiConfigChange(static_cast<Configuration*>(param));

}

void WiFiManager::handleWiFiConfigChange(const Configuration* newConfig) {
    if (!newConfig) return;

    NetCfg candidate;
    fillNetCfg(candidate, *newConfig);

    bool ssidChanged = !_appliedNetValid || strcmp(_appliedNet.ssid, candidate.ssid) != 0;
    bool passChanged = !_appliedNetValid || strcmp(_appliedNet.pass, candidate.pass) != 0;
    bool modeChanged = !_appliedNetValid || (_appliedNet.useStatic != candidate.useStatic);
    bool paramsChanged = !_appliedNetValid ||
                         strcmp(_appliedNet.ip, candidate.ip) != 0 ||
                         strcmp(_appliedNet.gateway, candidate.gateway) != 0 ||
                         strcmp(_appliedNet.subnet, candidate.subnet) != 0 ||
                         strcmp(_appliedNet.dns, candidate.dns) != 0;

    // DHCP 模式下静态参数未启用：仅保存，不触发重连
    bool needsApply = ssidChanged || passChanged || modeChanged || (candidate.useStatic && paramsChanged);

    _appliedNet = candidate;
    _appliedNetValid = true;

    if (!needsApply) {
        DBG.println(F("[WiFiMgr] Network config saved, no active change, skip reconnect"));
        return;
    }

    DBG.println(F("[WiFiMgr] Network config changed, reload scheduled"));
    portENTER_CRITICAL(&g_wifiNetMux);
    _pendingNet = candidate;
    _reloadAt = millis();
    _reloadPending = true;
    portEXIT_CRITICAL(&g_wifiNetMux);
}

void WiFiManager::applyPendingNetwork(const NetCfg& net) {
    strlcpy(_ssid, net.ssid, sizeof(_ssid));
    strlcpy(_password, net.pass, sizeof(_password));

    _isAPMode = false;
    _lastConnectAttempt = 0;

    // 如果 SSID 为空，切换到 AP 模式
    if (isSSIDEmpty()) {
        DBG.println(F("[WiFiMgr] SSID is empty, switching to AP mode"));
        startAPMode();
        return;
    }

    if (WiFi.status() == WL_CONNECTED) {
        DBG.println(F("[WiFiMgr] Disconnecting from current WiFi..."));
        WiFi.disconnect(true);
    }

    WiFi.mode(WIFI_STA);
    applyNetworkConfig(net);
}
