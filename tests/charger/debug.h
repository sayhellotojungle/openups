#pragma once
inline struct DebugStub {
    void print(const char*) {}
    void println(const char*) {}
    void printf(const char*, ...) {}
} DBG;
