#pragma once
#include <cassert>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <openssl/sha.h>

using nvs_handle_t = int;
using esp_err_t = int;
constexpr int ESP_OK = 0, NVS_READWRITE = 0, ESP_ERR_NVS_NOT_FOUND = 1, ESP_ERR_NVS_INVALID_LENGTH = 2,
              ESP_ERR_NVS_TYPE_MISMATCH = 3, pdTRUE = 1;
using SemaphoreHandle_t = void*;
inline int pdMS_TO_TICKS(int x) { return x; }
inline int xSemaphoreTake(void*, int) { return pdTRUE; }
inline void xSemaphoreGive(void*) {}
inline bool mounted = true;
inline unsigned mountChecks, infoChecks;
inline bool esp_spiffs_mounted(const char* label) {
    assert(label && !strcmp(label, "spiffs"));
    ++mountChecks;
    return mounted;
}
inline int esp_spiffs_info(const char* label, size_t* total, size_t* used) {
    assert(label && !strcmp(label, "spiffs"));
    ++infoChecks;
    *total = 100000;
    *used = 0;
    return 0;
}
#define ESP_LOGW(tag, ...) (void)tag
#define ESP_LOGE(tag, ...) (void)tag
inline uint32_t esp_random() { static unsigned seed; return ++seed; }
inline void mbedtls_platform_zeroize(void* p, size_t len) { memset(p, 0, len); }
inline int mbedtls_sha256(const unsigned char* src, size_t len, unsigned char* out, int) {
    return SHA256(src, len, out) ? 0 : -1;
}
inline std::map<std::string, std::vector<uint8_t>> db;
inline std::string fail, failRead;
inline bool corruptHashReadback;
inline unsigned plaintextWrites;
inline int nvs_open(const char* name, int, int* h) {
    assert(!strcmp(name, "ups_config"));
    *h = 1;
    return 0;
}
inline void nvs_close(int) {}
inline int nvs_commit(int) { return 0; }
inline int nvs_get_blob(int, const char* key, void* dst, size_t* len) {
    if (failRead == key) return -1;
    if (!db.count(key)) return ESP_ERR_NVS_NOT_FOUND;
    auto& bytes = db.at(key);
    if (*len < bytes.size()) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(dst, bytes.data(), bytes.size());
    if (corruptHashReadback && !strcmp(key, "web_pass_sha")) static_cast<uint8_t*>(dst)[0] ^= 1;
    *len = bytes.size();
    return 0;
}
inline int nvs_get_u8(int h, const char* key, uint8_t* dst) {
    size_t size = 1;
    return nvs_get_blob(h, key, dst, &size);
}
inline int nvs_set_blob(int, const char* key, const void* src, size_t len) {
    if (fail == key) return -1;
    if (!strcmp(key, "web_pass")) ++plaintextWrites;
    auto p = static_cast<const uint8_t*>(src);
    db[key] = {p, p + len};
    return 0;
}
inline int nvs_set_u8(int h, const char* key, uint8_t value) { return nvs_set_blob(h, key, &value, 1); }
inline int nvs_erase_key(int, const char* key) {
    if (fail == key) return -1;
    return db.erase(key) ? 0 : ESP_ERR_NVS_NOT_FOUND;
}
