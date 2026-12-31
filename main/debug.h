#pragma once
#include <cstdio>
#include <cstdint>
#ifndef DEBUG_MODE
#define DEBUG_MODE 0
#endif

enum class LogOutputMode : uint8_t { LOG_DISABLED, LOG_SERIAL_ONLY, LOG_FILE_ONLY, LOG_BOTH };
#ifndef DEFAULT_LOG_MODE
#define DEFAULT_LOG_MODE LogOutputMode::LOG_FILE_ONLY
#endif

#if DEBUG_MODE
struct DiagnosticOutput {
    bool begin(LogOutputMode mode = DEFAULT_LOG_MODE) const;
    void printf(const char* format, ...) const;
    void print(const char* s) const { printf("%s", s); }
    void print(char c) const { printf("%c", c); }
    template<typename T> void print(T val) const { printf("%g", double(val)); }
    void println() const { print('\n'); }
    void println(const char* s) const { printf("%s\n", s); }
    void println(char c) const { printf("%c\n", c); }
    template<typename T> void println(T val) const { printf("%g\n", double(val)); }
};
inline constexpr DiagnosticOutput DBG{};
#else
struct DiagnosticOutput {
    template<typename... T> void printf(T...) const {}
    template<typename T> void print(T) const {}
    template<typename... T> void println(T...) const {}
    void begin(LogOutputMode = DEFAULT_LOG_MODE) const {}
};
inline constexpr DiagnosticOutput disabledDiagnostics{};
#define DBG true ? (void)0 : disabledDiagnostics
#endif
