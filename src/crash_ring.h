#pragma once
#include <stdint.h>
#include <WString.h>

/* 黑匣子（飞行记录）：RTC_NOINIT 环形缓冲，panic/WDT/软复位不清零（仅断电重建）。
 * 每 ~8s 一条心跳（HB，含内部堆/最大连续块/所处阶段），关键动作打点。
 * 崩溃重启后 GET /api/crash 读出死前最后动作、当时内存水位，以及本次复位原因
 * （end_cause=PANIC 即上次 loop 卡死 >5s 被任务看门狗判死）。 */
namespace CrashRing {

enum Tag : uint8_t {
    TAG_BOOT = 1,     // 开机（aux 无）
    TAG_HB = 2,       // 心跳（aux: 0=正常 1=未就绪 2=配置模式）
    TAG_BLE_UP = 3,   // 起栈（aux=mode）
    TAG_BLE_DOWN = 4, // 拆栈
    TAG_SC = 5,       // sc_analysis 任务创建
    TAG_SC_END = 6,   // sc_analysis 完成
    TAG_OTA = 7,      // OTA 写入成功待重启
    TAG_WH = 8,       // webhook worker 任务创建
    TAG_TLS = 9,      // webhook TLS 会话开始
    TAG_TLS_END = 10, // TLS 会话结束
    TAG_BLE_DOWN_OK = 11, // 拆栈完成（BLE_DOWN=拆栈发起，两者夹住的区间即 deinit 执行中）
    TAG_BLE_FAIL = 12,    // 起栈失败（aux: 1=init失败 2=起栈后堆低 3=GATT构建失败）
};

void begin();                        // setup 最早处调用，记录复位原因
void push(uint8_t tag, uint8_t aux = 0);
void heartbeat(uint8_t phase);       // 每轮 loop 调用，内部 8s 节流
uint32_t lastHeartbeatMs();
String report();                     // 旧→新逐行文本，直接作为 /api/crash 响应
}
