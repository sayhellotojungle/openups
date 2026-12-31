#pragma once
#include "cJSON.h"
#include <string>
#include <type_traits>

namespace notify {
class Json {
    cJSON *doc = cJSON_CreateObject();
    bool valid = doc != nullptr;
    cJSON *check(cJSON *value) {
        valid &= value != nullptr;
        return value;
    }
    void append(cJSON *array, cJSON *value) {
        if (!value || !cJSON_AddItemToArray(array, value)) {
            cJSON_Delete(value);
            valid = false;
        }
    }
public:
    Json() = default;
    Json(const Json &) = delete;
    Json &operator=(const Json &) = delete;
    ~Json() { cJSON_Delete(doc); }
    cJSON *root() { return doc; }
    cJSON *object(cJSON *parent, const char *name) {
        return valid ? check(cJSON_AddObjectToObject(parent, name)) : nullptr;
    }
    cJSON *array(cJSON *parent, const char *name) {
        return valid ? check(cJSON_AddArrayToObject(parent, name)) : nullptr;
    }
    template<typename T> void add(cJSON *parent, const char *name, T value) {
        if (!valid) return;
        if constexpr (std::is_same_v<T, bool>) check(cJSON_AddBoolToObject(parent, name, value));
        else if constexpr (std::is_arithmetic_v<T>) check(cJSON_AddNumberToObject(parent, name, value));
        else check(cJSON_AddStringToObject(parent, name, value));
    }
    void number(cJSON *array, double value) { if (valid) append(array, cJSON_CreateNumber(value)); }
    void string(cJSON *array, const char *value) { if (valid) append(array, cJSON_CreateString(value)); }
    std::string render() const {
        char *text = valid ? cJSON_PrintUnformatted(doc) : nullptr;
        std::string result = text ? text : "";
        cJSON_free(text);
        return result;
    }
};
}
