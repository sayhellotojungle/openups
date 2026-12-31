#include "time_utils.h"
#include "runtime.h"
#include "WiFiManager.h"
#include <esp_netif_sntp.h>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static bool initialized, running;
static char ntp[64];
void initTimeSystem(long offset, const char *server) {
    if (initialized) esp_netif_sntp_deinit();
    char zone[32];
    snprintf(zone,sizeof(zone),"UTC%c%ld:%02ld",offset<0?'+':'-',labs(offset)/3600,labs(offset)/60%60);
    setenv("TZ",zone,1);
    tzset();
    strlcpy(ntp,server && *server ? server : "pool.ntp.org",sizeof(ntp));
    esp_sntp_config_t cfg=ESP_NETIF_SNTP_DEFAULT_CONFIG(ntp);
    cfg.start=false;
    cfg.wait_for_sync=false;
    initialized=esp_netif_sntp_init(&cfg)==ESP_OK;
    running=false;
}
void updateTimeSystem() {
    if (!initialized || !wifiManager) return;
    if (!wifiManager->isConnected()) running=false;
    else if (!running) running=esp_netif_sntp_start()==ESP_OK;
}
bool isTimeSynced() { return time(nullptr)>1773666766; }
uint32_t getTimestamp() {
    auto now=time(nullptr);
    return now>1773666766 ? uint32_t(now) : uint32_t(esp_timer_get_time()/1000000);
}
bool getFormattedTime(char* out,size_t len,const char* fmt) {
    auto now=time(nullptr);
    tm local{};
    return out && fmt && now>1773666766 && localtime_r(&now,&local) && strftime(out,len,fmt,&local)>0;
}
