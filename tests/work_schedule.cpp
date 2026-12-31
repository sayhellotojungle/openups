#include "../src/work_schedule.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace WorkSchedule;
    WebhookBacklog q;
    WebhookQueueItem_t item{};
    assert(!q.pop(item) && !q.urgent());
    for (unsigned round = 0; round < 1000; ++round) {
        for (unsigned i = 0; i < WH_QUEUE_SIZE; ++i) {
            item.timestamp = i;
            assert(q.push(item, i % 2));
        }
        assert(!q.push(item, false));
        for (unsigned i : {1u,3u,5u,7u,0u,2u,4u,6u}) {
            assert(q.urgent() == bool(i % 2));
            assert(q.pop(item) && item.timestamp == i);
        }
        assert(q.size() == 0);
    }
    assert(canStartBle(true) && canStartAnalysis(false));
    for (int i = 0; i < 10; ++i) assert(q.push(item, true));
    assert(!q.push(item, true));
    item.timestamp = 42;
    assert(q.push(item, true, true));
    for (int i = 0; i < 10; ++i) assert(q.pop(item) && item.timestamp != 42);
    assert(q.pop(item) && item.timestamp == 42);
    assert(!canStartAnalysis(true));
    waiting = 1;
    assert(!canStartBle(true) && canStartBle(false) && !canStartAnalysis(false));
    waiting = 0;
    bleRequested = 1;
    assert(!canStartAnalysis(false));
    bleRequested = 0;
    for (auto* state : {&worker, &analysis}) {
        for (unsigned s : {1u, 2u}) {
            *state = s;
            assert(!canStartBle(false) && !canStartBle(true) && !canStartAnalysis(false));
        }
        *state = 0;
    }
    assert(!tlsReady(73727, 20480) && !tlsReady(73728, 20479) && tlsReady(73728, 20480));
    tlsMin = 80000;
    sampleTls(60000);
    sampleTls(70000);
    assert(tlsMin == 60000);
    puts("Scheduler and queue checks passed");
}
