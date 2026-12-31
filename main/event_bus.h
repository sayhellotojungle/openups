#pragma once
#include "event_types.h"
#include <mutex>
#include <array>

class EventBus {
    using List = std::array<EventCallback,8>;
    List listeners[EVT_MAX_TYPES]{};
    std::mutex lock;
    EventBus() = default;
public:
    static EventBus &getInstance() {
        static EventBus bus;
        return bus;
    }
    bool subscribe(EventType event, EventCallback cb) {
        if (!cb || unsigned(event) >= EVT_MAX_TYPES) return false;
        std::lock_guard guard(lock);
        for (auto &slot: listeners[event]) {
            if (slot == cb) return true;
            if (!slot) { slot = cb; return true; }
        }
        return false;
    }
    bool unsubscribe(EventType event, EventCallback cb) {
        if (!cb || unsigned(event) >= EVT_MAX_TYPES) return false;
        std::lock_guard guard(lock);
        auto &list = listeners[event];
        for (unsigned i=0;i<list.size();i++) {
            if (list[i]!=cb) continue;
            for (;i+1<list.size();i++) list[i]=list[i+1];
            list.back()=nullptr;
            return true;
        }
        return false;
    }
    void publish(EventType event, void *data=nullptr) {
        if (unsigned(event) >= EVT_MAX_TYPES) return;
        List snapshot;
        {
            std::lock_guard guard(lock);
            snapshot=listeners[event];
        }
        for (auto cb: snapshot) {
            if (!cb) break;
            cb(event,data);
        }
    }
    void publishBool(EventType e,bool value){publish(e,&value);}
    void publishInt(EventType e,int value){publish(e,&value);}
};
#define EVENT_BUS EventBus::getInstance()
#define SUBSCRIBE(evt, cb) EVENT_BUS.subscribe(evt, cb)
#define PUBLISH(evt, param) EVENT_BUS.publish(evt, param)
