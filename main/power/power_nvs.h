#pragma once
#include <nvs.h>
#include <esp_log.h>

class PowerNvs {
    nvs_handle_t handle_{};
    uint8_t batch_depth_ = 0;
    bool dirty_ = false;

    void commit(esp_err_t result) {
        if (result != ESP_OK) {
            ESP_LOGE("power", "NVS write failed: %s", esp_err_to_name(result));
            return;
        }
        if (batch_depth_) {
            dirty_ = true;   // 批量写：收尾统一 commit，省 flash 磨损
            return;
        }
        if (nvs_commit(handle_) != ESP_OK) ESP_LOGE("power", "NVS commit failed");
    }

public:
    class Batch {
        PowerNvs& n_;

    public:
        explicit Batch(PowerNvs& n) : n_(n) { ++n_.batch_depth_; }
        ~Batch() { n_.endBatch(); }
    };

    void endBatch() {
        if (batch_depth_) --batch_depth_;
        if (!batch_depth_ && dirty_) {
            dirty_ = false;
            if (nvs_commit(handle_) != ESP_OK) ESP_LOGE("power", "NVS commit failed");
        }
    }

    PowerNvs() = default;
    PowerNvs(const PowerNvs&) = delete;
    PowerNvs& operator=(const PowerNvs&) = delete;
    ~PowerNvs() { if (handle_) nvs_close(handle_); }

    void open(const char* name) {
        esp_err_t result = nvs_open(name, NVS_READWRITE, &handle_);
        if (result != ESP_OK) ESP_LOGE("power", "NVS %s: %s", name, esp_err_to_name(result));
    }

    uint8_t getUChar(const char* key, uint8_t fallback) const {
        uint8_t value;
        return nvs_get_u8(handle_, key, &value) == ESP_OK ? value : fallback;
    }

    uint32_t getUInt(const char* key, uint32_t fallback) const {
        uint32_t value;
        return nvs_get_u32(handle_, key, &value) == ESP_OK ? value : fallback;
    }

    uint64_t getULong64(const char* key, uint64_t fallback) const {
        uint64_t value;
        return nvs_get_u64(handle_, key, &value) == ESP_OK ? value : fallback;
    }

    bool getBytes(const char* key, void* data, size_t len) const {
        size_t size = 0;
        return nvs_get_blob(handle_, key, nullptr, &size) == ESP_OK && size == len &&
               nvs_get_blob(handle_, key, data, &size) == ESP_OK;
    }

    float getFloat(const char* key, float fallback) const {
        float value;
        return getBytes(key, &value, sizeof(value)) ? value : fallback;
    }

    void putUChar(const char* key, uint8_t value) { commit(nvs_set_u8(handle_, key, value)); }
    void putUInt(const char* key, uint32_t value) { commit(nvs_set_u32(handle_, key, value)); }
    void putULong64(const char* key, uint64_t value) { commit(nvs_set_u64(handle_, key, value)); }
    void putBytes(const char* key, const void* data, size_t size) { commit(nvs_set_blob(handle_, key, data, size)); }
    void putFloat(const char* key, float value) { putBytes(key, &value, sizeof(value)); }
};
