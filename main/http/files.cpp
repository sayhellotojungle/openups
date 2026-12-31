#include "http_common.h"
#include "runtime.h"
#include <algorithm>
#include <cstdio>
#include <dirent.h>
#include <sys/stat.h>
#include <esp_core_dump.h>
#include <esp_partition.h>

extern SemaphoreHandle_t g_spiffs_mutex;
using namespace web;

namespace {
struct StorageLock {
    SemaphoreHandle_t sem = g_spiffs_mutex;
    bool held = !sem || xSemaphoreTake(sem, pdMS_TO_TICKS(250)) == pdTRUE;
    ~StorageLock() { if (sem && held) xSemaphoreGive(sem); }
};

bool nameOk(View name) {
    return !name.empty() && name.size() < 27 && name.front() != '.' && name.find("..") == View::npos &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == View::npos;
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool decode(char* path) {
    auto* dst = path;
    for (auto* p = path; *p; ++p) {
        if (*p != '%') *dst++ = *p;
        else {
            if (!p[1] || !p[2]) return false;
            int a = hex(p[1]), b = hex(p[2]);
            if (a < 0 || b < 0 || !(a || b)) return false;
            *dst++ = char(a * 16 + b);
            p += 2;
        }
    }
    *dst = 0;
    return true;
}
}

esp_err_t WebServer::handleFileList(Request r, const char* prefix) {
    auto doc = own(cJSON_CreateObject());
    add(doc.get(), "success", true);
    auto* files = array(doc.get(), "files");
    {
        StorageLock lock;
        if (!lock.held) return message(r, 503, "Storage busy");
        char dir[20];
        snprintf(dir, sizeof(dir), "/spiffs/%.3s", prefix + 1);
        std::unique_ptr<DIR, decltype(&closedir)> d(opendir(dir), closedir);
        if (d) {
            int count = 0;
            while (count < 50) {
                auto* ent = readdir(d.get());
                if (!ent) break;
                if (!nameOk(ent->d_name)) continue;
                char path[48];
                snprintf(path, sizeof(path), "%s/%.26s", dir, ent->d_name);
                struct stat st{};
                if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
                auto* f = append(files);
                add(f, "name", path + strlen("/spiffs"));
                add(f, "size", st.st_size);
                ++count;
            }
        }
    }
    return json(r, doc.get());
}

esp_err_t WebServer::handleFileDownload(Request r, const char* prefix) {
    char name[100];
    if (!query(r, "name", name, sizeof(name))) return message(r, 400, "Missing name");
    size_t n = strlen(prefix);
    if (!decode(name) || strncmp(name, prefix, n) || !nameOk(name + n)) return message(r, 403, "Invalid filename");
    char path[48];
    snprintf(path, sizeof(path), "/spiffs%.31s", name);
    std::unique_ptr<FILE, decltype(&fclose)> file(nullptr, fclose);
    size_t remaining;
    {
        StorageLock lock;
        if (!lock.held) return message(r, 503, "Storage busy");
        struct stat st{};
        if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) return message(r, 404, "File not found");
        file.reset(fopen(path, "rb"));
        if (!file) return message(r, 404, "File not found");
        remaining = st.st_size;
    }
    char disposition[72];
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"%.26s\"", name + n);
    httpd_resp_set_type(r, "application/octet-stream");
    httpd_resp_set_hdr(r, "Content-Disposition", disposition);
    char buf[2048];
    while (remaining) {
        size_t len = std::min(remaining, sizeof(buf));
        {
            StorageLock lock;
            if (!lock.held || fread(buf, 1, len, file.get()) != len) return ESP_FAIL;
        }
        if (httpd_resp_send_chunk(r, buf, len) != ESP_OK) return ESP_FAIL;
        remaining -= len;
    }
    return httpd_resp_send_chunk(r, nullptr, 0);
}

// 崩溃取证：拉取 flash coredump（WDT/panic 现场），下载成功后即擦除，
// 避免旧 dump 与下一次崩溃混淆；diag 的 cd 字段提示是否已有 dump。
// 已知盲区：ROLLBACK 的 PENDING_VERIFY 窗（OTA 后首启 ≤60s）内 panic
// 不写 dump，该场景由镜像回滚兜底。
esp_err_t WebServer::handleCoredump(Request r) {
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK || !size)
        return message(r, 404, "No coredump");
    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
    if (!part || addr < part->address || addr + size > part->address + part->size)
        return message(r, 404, "No coredump");
    httpd_resp_set_type(r, "application/octet-stream");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=\"coredump.bin\"");
    char buf[2048];
    for (uint32_t done = 0; done < size;) {
        size_t len = std::min<uint32_t>(size - done, sizeof(buf));
        if (esp_partition_read(part, addr - part->address + done, buf, len) != ESP_OK) return ESP_FAIL;
        if (httpd_resp_send_chunk(r, buf, len) != ESP_OK) return ESP_FAIL;
        done += len;
    }
    esp_core_dump_image_erase();
    return httpd_resp_send_chunk(r, nullptr, 0);
}
