from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

src = Path(__file__).resolve().parents[1] / 'src'
lfp = (src / 'bms_lfp.cpp').read_text(encoding='utf8')
base = (src / 'bms.cpp').read_text(encoding='utf8')
header = (src / 'bms.h').read_text(encoding='utf8')
code = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
using namespace std;
#define constrain(x,a,b) ((x)<(a)?(a):((x)>(b)?(b):(x)))
#define DBG Logger()
#define F(x) x
#define PSTR(x) x
struct Logger { void println(const char*){} void printf_P(const char*,...){} };
unsigned long clock_ms=1;
unsigned long millis(){return clock_ms;}
struct BMS_State {
    float temperature=25,soh=100,soc=50,capacity_remaining=0;
    int current=0,cell_voltage_min=3300,cell_voltage_max=3300,cell_voltage_avg=3300;
    int cell_voltages[5]={3300,3300,3300};
    bool balancing_active=false;
};
struct EventBus { static EventBus getInstance(){return {};} void publish(int,float*){} };
constexpr int EVT_BMS_SOC_CHANGED=1;
'''
code += header[header.rindex('typedef struct {',0,header.index('} SOH_Learning_Context_t;')):header.index('#define BMS_CONFIG_VERSION')]
code += r'''
struct BMS {
    struct {int cell_count=3; unsigned nominal_capacity_mAh=10000;} config_;
    struct {float soh=100;} stats_;
    SOH_Learning_Context_t soh_learning_ctx_{};
    double current_remaining_capacity=5000,cc_accumulated_raw_mAh_=0;
    float last_stable_soc_=50,soc_error_est_pct_=50,ir[5]={};
    bool is_quiescent_=false,full_charge_calibrated_=false,empty_discharge_calibrated_=false;
    bool provisional_empty_=false,soc_waiting_for_stable_=false,fresh=true;
    unsigned long quiescent_start_time_=0,last_full_charge_time_=0,last_empty_discharge_time_=0;
    const float* getInternalResistance() const {return ir;}
    float getTemperatureCompensatedCapacity(float) {return stats_.soh*100;}
    bool ccFresh()const{return fresh;}
    bool restSohLearningEnabled()const{return false;}
    void updateTemporarySOH(BMS_State&){}
    void saveToStorage(){}
    void recordSohPoint(BMS_State&,float);
    virtual bool isFullChargeAnchor(const BMS_State&,float)const=0;
    virtual bool isEmptyAnchor(const BMS_State&,float)const=0;
    virtual float emptyAnchorSoc(const BMS_State&)const=0;
    virtual void onFullChargeAnchor(BMS_State&)=0;
    virtual void onEmptyDischargeAnchor(BMS_State&)=0;
    void detectFullChargeCalibration(BMS_State&);
    void detectEmptyDischargeCalibration(BMS_State&);
};
struct BMS_LFP:BMS {
    mutable unsigned long taper_start_ms_=0;
    bool bottom_snap_done_=false;
    enum {ANCHOR_NONE,ANCHOR_FULL,ANCHOR_EMPTY};
    int last_anchor_=ANCHOR_NONE;
    float ocvToSoc(uint16_t) const;
    bool isFullChargeAnchor(const BMS_State&,float)const override;
    bool isEmptyAnchor(const BMS_State&,float)const override;
    float emptyAnchorSoc(const BMS_State&)const override;
    void onFullChargeAnchor(BMS_State&)override;
    void onEmptyDischargeAnchor(BMS_State&)override;
    void settleAnchorSoh(bool);
    void fuseSoc(BMS_State&,float,float);
    float calculateSOC_Voltage(const BMS_State& s){return ocvToSoc(s.cell_voltage_avg);}
};
'''
code += lfp[lfp.index('static const uint16_t LFP_OCV_TABLE'):]
code += base[base.index('void BMS::recordSohPoint'):base.index('void BMS::updateSOHLearning')]
code += base[base.index('void BMS::detectFullChargeCalibration'):base.index('void BMS::updateQuiescentState')]
code += r'''
int main(){
    BMS_LFP b;
    BMS_State s;
    for(int v=3251;v<3350;v++) assert(b.ocvToSoc(v)<0);
    assert(b.ocvToSoc(3250)==22 && b.ocvToSoc(3350)==87);
    s.cell_voltage_max=3500;s.current=100;
    assert(!b.isFullChargeAnchor(s,500));
    clock_ms+=61000;s.cell_voltage_min=3490;
    b.detectFullChargeCalibration(s);assert(s.soc==50);
    clock_ms+=59999;b.detectFullChargeCalibration(s);assert(s.soc==50);
    clock_ms++;b.detectFullChargeCalibration(s);assert(s.soc==100);
    s.current=-2000;s.cell_voltage_min=s.cell_voltages[0]=2690;
    assert(!b.isFullChargeAnchor(s,500));
    b.ir[0]=40;assert(!b.isEmptyAnchor(s,500));
    b.ir[0]=20;assert(b.isEmptyAnchor(s,500));
    b.fuseSoc(s,2,10000);assert(b.last_stable_soc_==2);
    b.cc_accumulated_raw_mAh_=-8000;
    b.detectEmptyDischargeCalibration(s);assert(s.soc==5 && s.soh==100);
    s.current=-50;b.detectEmptyDischargeCalibration(s);assert(s.soc==0);
    b.cc_accumulated_raw_mAh_=8000;
    s.current=100;s.cell_voltage_min=3490;
    clock_ms+=610000;b.detectFullChargeCalibration(s);
    clock_ms+=60000;b.detectFullChargeCalibration(s);
    assert(s.soh==94 && s.capacity_remaining==9400);
    BMS_LFP n;
    n.recordSohPoint(s,20);n.cc_accumulated_raw_mAh_=4000;n.recordSohPoint(s,70);
    assert(n.stats_.soh==98 && n.current_remaining_capacity>4899 && n.current_remaining_capacity<4901);
    n.cc_accumulated_raw_mAh_=8000;n.recordSohPoint(s,20);assert(n.stats_.soh==98);
    n.cc_accumulated_raw_mAh_=8100;n.recordSohPoint(s,80);assert(n.stats_.soh==98);
    n.cc_accumulated_raw_mAh_=8300;n.recordSohPoint(s,85);assert(n.stats_.soh==98);
    s.temperature=5;n.cc_accumulated_raw_mAh_=3000;n.recordSohPoint(s,20);assert(n.stats_.soh==98);
    s.temperature=25;b.cc_accumulated_raw_mAh_=-8000;b.fresh=false;s.current=-50;s.cell_voltage_min=2690;
    b.detectEmptyDischargeCalibration(s);assert(s.soh==94);
    puts("BMS regression checks passed");
}
'''
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'bms'
    run(['g++', '-std=c++17', '-Wall', '-Wextra', '-fsanitize=undefined', '-x', 'c++', '-', '-o', binary], input=code, text=True, check=True)
    run([binary], check=True)
