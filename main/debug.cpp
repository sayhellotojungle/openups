#include "debug.h"

#if DEBUG_MODE
#include "time_utils.h"
#include <esp_spiffs.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

namespace {
constexpr size_t lineSize = 256;
constexpr size_t maxFile = 256 * 1024;
constexpr unsigned batchLines = 20;
constexpr TickType_t interval = pdMS_TO_TICKS(60000);
constexpr char directory[] = "/spiffs/log";
struct Message {
    char text[lineSize];
};
std::atomic<QueueHandle_t> messages{nullptr};
LogOutputMode mode;

bool sensitive(const char* text) {
    static constexpr const char* labels[] = {
        "password", "passwd", "passphrase", "pwd", "token", "secret", "key",
        "authorization", "bearer", "cookie", "credential", "ssid", "psk", "://", "pass=", "pass:",
        "MiBeacon[", "identity loaded did=", "BLE MAC"
    };
    for (auto label : labels) {
        size_t n = strlen(label);
        for (auto p = text; *p; ++p) {
            if (!strncasecmp(p, label, n)) return true;
        }
    }
    return false;
}

bool datedLog(const char* name) {
    if (strlen(name) < 14 || name[4] != '-' || name[7] != '-' || name[10] != '.') return false;
    for (int i = 0; i < 10; ++i) {
        if (i != 4 && i != 7 && (name[i] < '0' || name[i] > '9')) return false;
    }
    const char* suffix = name + 10;
    if (!strcmp(suffix, ".log")) return true;
    size_t digits = strspn(suffix + 1, "0123456789");
    return digits && digits <= 4 && !strcmp(suffix + 1 + digits, ".log");
}

bool archiveBootLog(const char* path, const char* today, unsigned& slot) {
    for (; slot < 10000; ++slot) {
        char target[48];
        snprintf(target, sizeof(target), "%s/%.10s.%u.log", directory, today, slot);
        struct stat st{};
        if (!stat(target, &st)) continue;
        if (errno != ENOENT) return false;
        ++slot;
        return rename(path, target) == 0;
    }
    return false;
}

bool cleanup(time_t now) {
    tm local{};
    char oldest[11], today[11];
    if (!localtime_r(&now, &local) || !strftime(today, sizeof(today), "%Y-%m-%d", &local)) return false;
    local.tm_mday -= 6;
    local.tm_isdst = -1;
    if (mktime(&local) == -1 || !strftime(oldest, sizeof(oldest), "%Y-%m-%d", &local)) return false;
    DIR* dir = opendir(directory);
    if (!dir) return false;
    bool ok = true;
    unsigned slot = 100;
    while (auto* entry = readdir(dir)) {
        const char* name = entry->d_name;
        bool boot = !strncmp(name, "boot-", 5) && strspn(name + 5, "0123456789") == 4;
        if (boot) {
            const char* suffix = name + 9;
            if (strcmp(suffix, ".log")) {
                if (*suffix != '.') continue;
                size_t digits = strspn(suffix + 1, "0123456789");
                if (!digits || digits > 2 || strcmp(suffix + 1 + digits, ".log")) continue;
            }
        } else if (!datedLog(name) || strncmp(name, oldest, 10) >= 0) continue;
        char path[48];
        snprintf(path, sizeof(path), "%s/%.26s", directory, name);
        if (boot ? !archiveBootLog(path, today, slot) : remove(path) != 0) ok = false;
    }
    closedir(dir);
    return ok;
}

struct Writer {
    char day[11]{};
    unsigned index = 0;
    char batch[lineSize * batchLines];
    size_t used = 0;
    unsigned count = 0;
    bool cleaned = false;

    void append() {
        size_t total, occupied;
        if (esp_spiffs_info("spiffs", &total, &occupied) != ESP_OK || occupied + used > total * 3 / 4) return;
        char path[48];
        for (; index < 100; ++index) {
            if (index) snprintf(path, sizeof(path), "%s/%s.%u.log", directory, day, index);
            else snprintf(path, sizeof(path), "%s/%s.log", directory, day);
            struct stat st{};
            if (!stat(path, &st)) {
                if (st.st_size < 0 || size_t(st.st_size) + used > maxFile) continue;
            } else if (errno != ENOENT) return;
            FILE* file = fopen(path, "ab");
            if (!file) return;
            fwrite(batch, 1, used, file);
            fclose(file);
            return;
        }
    }

    void flush() {
        if (used) append();
        used = count = 0;
    }

    void updateDay(const tm* local, unsigned seconds) {
        char next[11];
        if (local) {
            if (!strftime(next, sizeof(next), "%Y-%m-%d", local)) return;
        } else {
            snprintf(next, sizeof(next), "boot-%04u", seconds / 86400 % 10000);
        }
        if (strcmp(day, next)) {
            flush();
            strcpy(day, next);
            index = 0;
            cleaned = false;
        }
    }

    void line(const char* text) {
        if (mode != LogOutputMode::LOG_FILE_ONLY) puts(text);
        if (mode == LogOutputMode::LOG_SERIAL_ONLY) return;
        time_t now = time(nullptr);
        tm local{};
        bool synced = isTimeSynced() && localtime_r(&now, &local);
        unsigned seconds = esp_timer_get_time() / 1000000;
        updateDay(synced ? &local : nullptr, seconds);
        char* out = batch + used;
        size_t prefix = synced ? strftime(out, lineSize, "[%Y-%m-%d %H:%M:%S] ", &local)
                               : snprintf(out, lineSize, "[%02u:%02u:%02u] ", seconds / 3600 % 24, seconds / 60 % 60, seconds % 60);
        size_t length = strnlen(text, lineSize - prefix - 1);
        memcpy(out + prefix, text, length);
        used += prefix + length;
        batch[used++] = '\n';
        if (++count == batchLines) flush();
    }

    void periodic() {
        if (mode == LogOutputMode::LOG_SERIAL_ONLY) return;
        flush();
        time_t now = time(nullptr);
        tm local{};
        if (!isTimeSynced() || !localtime_r(&now, &local)) return;
        updateDay(&local, 0);
        if (!cleaned) cleaned = cleanup(now);
    }
};

void worker(void* arg) {
    auto queue = static_cast<QueueHandle_t>(arg);
    static Writer writer;
    Message msg;
    char line[lineSize];
    size_t length = 0;
    bool discard = false;
    writer.periodic();
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        TickType_t elapsed = xTaskGetTickCount() - last;
        if (elapsed >= interval) {
            writer.periodic();
            last = xTaskGetTickCount();
            continue;
        }
        if (xQueueReceive(queue, &msg, interval - elapsed) != pdTRUE) continue;
        bool blocked = sensitive(msg.text);
        for (char c : msg.text) {
            if (!c) break;
            discard |= blocked;
            if (c == '\n') {
                line[length] = 0;
                if (length && !discard && !sensitive(line)) writer.line(line);
                length = 0;
                discard = false;
            } else if (c != '\r' && length < sizeof(line) - 1) {
                line[length++] = c;
            }
        }
    }
}
}

bool DiagnosticOutput::begin(LogOutputMode output) const {
    if (messages.load()) return true;
    if (output == LogOutputMode::LOG_DISABLED) return true;
    if (output != LogOutputMode::LOG_SERIAL_ONLY && !esp_spiffs_mounted("spiffs")) return false;
    auto queue = xQueueCreate(32, sizeof(Message));
    if (!queue) return false;
    mode = output;
    if (xTaskCreate(worker, "debug_log", 4096, queue, tskIDLE_PRIORITY, nullptr) != pdPASS) {
        vQueueDelete(queue);
        return false;
    }
    messages.store(queue);
    return true;
}

void DiagnosticOutput::printf(const char* format, ...) const {
    auto queue = messages.load();
    if (!queue || !format) return;
    Message msg{};
    va_list args;
    va_start(args, format);
    int n = vsnprintf(msg.text, sizeof(msg.text), format, args);
    va_end(args);
    if (n <= 0) return;
    if (size_t(n) >= sizeof(msg.text)) msg.text[sizeof(msg.text) - 2] = '\n';
    xQueueSend(queue, &msg, 0);
}
#endif
