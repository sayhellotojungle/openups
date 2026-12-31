#include "http_common.h"
#include "system_management.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include <algorithm>
#include <cstdio>
#include <new>
#include <strings.h>

using namespace web;

namespace {
struct Upload {
    char block[4096];
    char trailer[80];
    size_t trailerSize = 0;
    size_t size = 0;
    size_t used = 0;
    int64_t deadline = now() + 180000;
    esp_ota_handle_t handle{};
    bool active = false;
    ~Upload() { if (active) esp_ota_abort(handle); }

    bool read(Request r, char* dst, size_t count) {
        while (count) {
            if (now() > deadline) return false;
            int n = httpd_req_recv(r, dst, count);
            if (n <= 0) return false;
            dst += n;
            count -= n;
        }
        return true;
    }

    bool parse(Request r) {
        char type[192];
        if (httpd_req_get_hdr_value_str(r, "Content-Type", type, sizeof(type)) != ESP_OK) return false;
        size = r->content_len;
        if (!strcasecmp(type, "application/octet-stream") || !strcasecmp(type, "application/x-binary")) return true;
        constexpr View form = "multipart/form-data;";
        if (strncasecmp(type, form.data(), form.size())) return false;
        const char* p = type + form.size();
        p += strspn(p, " \t");
        if (strncasecmp(p, "boundary=", 9)) return false;
        View boundary(p + 9);
        if (boundary.size() >= 2 && boundary.front() == '"' && boundary.back() == '"') {
            boundary.remove_prefix(1);
            boundary.remove_suffix(1);
        }
        if (boundary.empty() || boundary.size() > 70 || boundary.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'()+_,-./:=?") != View::npos) return false;
        trailerSize = snprintf(trailer, sizeof(trailer), "\r\n--%.*s--", int(boundary.size()), boundary.data());
        while (used < std::min<size_t>(size, 1280)) {
            size_t n = std::min<size_t>(size - used, 256);
            if (!read(r, block + used, n)) return false;
            used += n;
            View head(block, used);
            size_t pos = head.find("\r\n\r\n");
            if (pos == View::npos) continue;
            head = head.substr(0, pos);
            if (head.substr(0, 2) != "--" || head.substr(2, boundary.size()) != boundary ||
                head.substr(boundary.size() + 2, 2) != "\r\n" || head.find('\0') != View::npos ||
                head.find("Content-Disposition: form-data;") == View::npos ||
                head.find(" name=\"firmware\"") == View::npos || head.find("filename=\"") == View::npos) return false;
            size -= pos + 4;
            used -= pos + 4;
            memmove(block, block + pos + 4, used);
            return size >= trailerSize;
        }
        return false;
    }
};

bool correctTarget(const char* data) {
    esp_image_header_t header{};
    esp_app_desc_t app{};
    memcpy(&header, data, sizeof(header));
    memcpy(&app, data + sizeof(header) + sizeof(esp_image_segment_header_t), sizeof(app));
    const auto* running = esp_app_get_description();
    return header.magic == ESP_IMAGE_HEADER_MAGIC && header.chip_id == ESP_CHIP_ID_ESP32S3 &&
           header.hash_appended == 1 && app.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           app.secure_version >= running->secure_version &&
           !strncmp(app.project_name, "openups", sizeof(app.project_name)) &&
           !strncmp(app.project_name, running->project_name, sizeof(app.project_name));
}

struct VersionTag {
    static constexpr View prefix = "SIG:OPENUPS-ESP32S3:VER:";
    size_t matched = 0;
    size_t digits = 0;
    unsigned dots = 0;
    bool major = false;
    bool valid = false;
    void scan(View bytes) {
        for (char c : bytes) {
            if (valid) return;
            if (matched < prefix.size()) {
                matched = c == prefix[matched] ? matched + 1 : size_t(c == prefix.front());
                continue;
            }
            if (c >= '0' && c <= '9' && digits < 5) {
                if (!dots && c != '0') major = true;
                ++digits;
            } else if (c == '.' && dots < 2 && digits) {
                ++dots;
                digits = 0;
            } else {
                valid = major && dots == 2 && digits && !c;
                matched = c == prefix.front();
                digits = dots = 0;
                major = false;
            }
        }
    }
};
}

esp_err_t WebServer::handleFirmwareUpload(Request r) {
    auto fail = [r](int code, const char* msg) {
        message(r, code, msg);
        return ESP_FAIL;
    };
    auto noAc = [&] { return fail(403, "AC power required for firmware update"); };
    if (!acOnline()) return noAc();
    const auto* running = esp_ota_get_running_partition();
    const auto* part = esp_ota_get_next_update_partition(nullptr);
    if (!running || !part || part == running) return fail(503, "OTA partition unavailable");
    if (r->content_len > part->size + 1600) return fail(413, "Image too large");
    auto u = std::unique_ptr<Upload>(new(std::nothrow) Upload);
    if (!u) return fail(503, "Low memory");
    if (!u->parse(r) || u->size < sizeof(u->block) + u->trailerSize) return fail(400, "Invalid upload");
    size_t remaining = u->size - u->trailerSize;
    if (remaining > part->size + 2) return fail(413, "Image too large");
    VersionTag tag;
    size_t written = 0;
    while (remaining) {
        size_t n = std::min(remaining, sizeof(u->block));
        if (u->trailerSize && remaining == n + 1) n -= 2;
        if (!u->read(r, u->block + u->used, n - u->used)) return fail(400, "Upload interrupted");
        u->used = 0;
        remaining -= n;
        if (!remaining && u->trailerSize) {
            char tail[80];
            if (!u->read(r, tail, u->trailerSize)) return fail(400, "Incomplete upload");
            if (memcmp(tail, u->trailer, u->trailerSize)) {
                if (n < 2 || memcmp(u->block + n - 2, "\r\n", 2) ||
                    memcmp(tail, u->trailer + 2, u->trailerSize - 2) || memcmp(tail + u->trailerSize - 2, "\r\n", 2))
                    return fail(400, "Invalid multipart ending");
                n -= 2;
            }
        }
        if (!written) {
            if (!correctTarget(u->block)) return fail(400, "Incompatible application image");
            if (!acOnline()) return noAc();
            systemManager->saveAllData();
            if (!acOnline()) return noAc();
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &u->handle) != ESP_OK) return fail(500, "OTA begin failed");
            u->active = true;
        }
        if (written + n > part->size) return fail(413, "Image too large");
        tag.scan(View(u->block, n));
        if (!acOnline()) return noAc();
        if (n && esp_ota_write(u->handle, u->block, n) != ESP_OK) return fail(500, "OTA write failed");
        written += n;
    }
    if (!tag.valid) return fail(400, "Missing or invalid OpenUPS version");
    if (!acOnline()) return noAc();
    u->active = false;
    if (esp_ota_end(u->handle) != ESP_OK) return fail(400, "Image verification failed");
    esp_partition_pos_t pos{part->address, part->size};
    esp_image_metadata_t metadata{};
    metadata.start_addr = part->address;
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &metadata) != ESP_OK || metadata.image_len != written)
        return fail(400, "Image length or integrity mismatch");
    if (!acOnline()) return noAc();
    if (esp_ota_set_boot_partition(part) != ESP_OK) return fail(500, "Unable to select boot partition");
    requireAc = true;
    if (esp_timer_start_once(reboot, 3000000) != ESP_OK) {
        requireAc = false;
        if (esp_ota_set_boot_partition(running) != ESP_OK)
            return message(r, 500, "Restart scheduling failed; unable to restore boot partition");
        return message(r, 500, "Restart scheduling failed; running partition selected for next boot");
    }
    return message(r, 200, "Firmware update successful. Device will reboot in 3 seconds...");
}
