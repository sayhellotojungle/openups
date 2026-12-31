#include "system_protection.h"
#include "event_bus.h"
#include "utils.h"
#include <cassert>
#include <atomic>
#include <thread>
#include <cstring>
#include <limits>

using namespace protection;
static std::atomic<unsigned> hits{0};
static void once(EventType e, void *) {
    ++hits;
    assert(EVENT_BUS.unsubscribe(e,once));
    EVENT_BUS.publish(e);
}
static void count(EventType,void*) { ++hits; }
static void events() {
    auto e=EVT_BTN_SHORT_PRESS;
    assert(!EVENT_BUS.subscribe(EVT_MAX_TYPES,count));
    assert(!EVENT_BUS.subscribe(e,nullptr));
    assert(EVENT_BUS.subscribe(e,once) && EVENT_BUS.subscribe(e,once));
    EVENT_BUS.publish(e);
    assert(hits==1);
    assert(EVENT_BUS.subscribe(e,count));
    auto send=[=] { for(int i=0;i<10000;i++) EVENT_BUS.publish(e); };
    std::thread a(send),b(send);
    for(int i=0;i<10000;i++) assert(EVENT_BUS.subscribe(e,count));
    a.join(); b.join();
    assert(hits==20001);
}
static void states() {
    Recovery r;
    for (int i=0;i<4;i++) assert(r.update(Critical,Normal,i*3000)==Critical);
    assert(r.update(Critical,Normal,12000)==Normal);
    assert(r.update(Init,Normal,10)==Normal);
    assert(r.update(Normal,Warning,11)==Warning);
    assert(r.update(Warning,Critical,12)==Critical);
    assert(r.update(Critical,Normal,100)==Critical);
    assert(r.update(Critical,Critical,2000)==Critical);
    constexpr uint32_t t=UINT32_MAX-1000;
    for(uint32_t ms=0;ms<2000;ms+=10) assert(r.update(Critical,Normal,t+ms)==Critical);
    assert(r.update(Critical,Normal,t+2000)==Normal);
    System_Global_State s{};
    assert(severity(s,false)==Critical);
    s.bms.is_connected=s.power.bq24780s_connected=true;
    assert(severity(s,false)==Normal && severity(s,true)==Warning);
    bool alarm=false;
    assert(discharge(s,5,false,alarm,false,Normal)==Discharge::Hold && !alarm);
    s.bms.soc=7.5;
    assert(discharge(s,5,false,alarm)==Discharge::Hold && alarm);
    s.bms.soc=5;
    assert(discharge(s,5,false,alarm)==Discharge::Disable);
    assert(discharge(s,5,true,alarm)==Discharge::Hold);
    s.power.ac_present=true;
    assert(discharge(s,5,true,alarm)==Discharge::Hold && !alarm);
    s.bms.soc=7.5;
    assert(discharge(s,5,true,alarm)==Discharge::Enable);
    for(auto fsm:{Init,Warning,Critical}) assert(discharge(s,5,true,alarm,true,fsm)==Discharge::Hold);
    for(int i=1;i<=BMS_FAULT_PASSIVE_SHUTDOWN;i++) {
        s.bms.fault_type=BMS_Fault_t(i);
        assert(severity(s,false)==Critical && discharge(s,5,true,alarm)==Discharge::Hold);
    }
    s.bms.fault_type=BMS_FAULT_NONE;
    for(int i=1;i<=POWER_FAULT_I2C_COMMUNICATION;i++) {
        s.power.fault_type=Power_Fault_Type_t(i);
        assert(severity(s,false)!=Normal && discharge(s,5,true,alarm)==Discharge::Hold);
    }
    s.power.fault_type=POWER_FAULT_NONE;
    s.bms.soc=std::numeric_limits<float>::quiet_NaN();
    assert(discharge(s,5,true,alarm)==Discharge::Hold);
    for(int i=0;i<=1000;i++) {
        s.bms.soc=i/10.0f;
        s.power.ac_present=false;
        alarm=false;
        assert((discharge(s,5,false,alarm)==Discharge::Disable)==(i<=50));
        assert(alarm==(i<=75));
        s.power.ac_present=true;
        assert((discharge(s,5,true,alarm)==Discharge::Enable)==(i>=75));
    }
}
int main() {
    static_assert(sizeof(RawSample)==24 && sizeof(BurstSample)==36);
    static_assert(sizeof(Configuration)==422);
    events(); states();
    char fw[16],hw[16];
    Utils::parseFirmwareVersion("SIG:OPENUPS-ESP32S3:VER:2.0.0",fw,sizeof(fw),hw,sizeof(hw));
    assert(!strcmp(fw,"2.0.0") && !strcmp(hw,"OPENUPS-ESP32S3"));
    for(unsigned v=0;v<=65535;v++) {
        assert(Utils::parseBQ24780sDischargeCurrent(v)==int(v&0x7e00));
        assert(Utils::parseBQ24780sInputCurrent(v)==int(v&0x1f80));
    }
    const uint8_t data[]={0xbe,0xef};
    assert(Utils::shtc3Crc8(data,2)==0x92);
    for(int max=1;max<=255;max++) for(int i=0;i<100;i++) {
        assert(Utils::applyGammaMapping(i,max)<=Utils::applyGammaMapping(i+1,max));
    }
}
