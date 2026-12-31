#pragma once

#include "web_server.h"
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <type_traits>

namespace web {
using Request = httpd_req_t*;
using View = std::string_view;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
inline Json own(cJSON* j) { return Json(j, cJSON_Delete); }
inline cJSON* get(const cJSON* j, const char* key) { return cJSON_GetObjectItemCaseSensitive(j, key); }
inline const char* text(const cJSON* j, const char* key) { return cJSON_GetStringValue(get(j, key)); }
inline bool is(View a, const char* b) { return b && a == b; }
inline bool number(const cJSON* j, double lo, double hi, bool integral = true) {
    return cJSON_IsNumber(j) && j->valuedouble >= lo && j->valuedouble <= hi &&
           (!integral || std::trunc(j->valuedouble) == j->valuedouble);
}
inline bool credentials(const char* user, const char* pass) {
    return user && pass && *user && strlen(user) <= 32 && strlen(pass) >= 8 && strlen(pass) <= 64;
}
inline void add(cJSON* j, const char* key, const char* value) { if (j) cJSON_AddStringToObject(j, key, value ? value : ""); }
inline void add(cJSON* j, const char* key, bool value) { if (j) cJSON_AddBoolToObject(j, key, value); }
template<class T, std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>, int> = 0>
void add(cJSON* j, const char* key, T value) { if (j) cJSON_AddNumberToObject(j, key, static_cast<double>(value)); }
inline cJSON* append(cJSON* arr) {
    if (!arr) return nullptr;
    auto obj = own(cJSON_CreateObject());
    return cJSON_AddItemToArray(arr, obj.get()) ? obj.release() : nullptr;
}
// 以下构造器全部判空容忍：一旦某层分配失败返回 nullptr，后续对它的 add/append/array/object
// 都静默跳过；因此 array()/object() 只允许在"自身返回的对象"上继续构建，不得跨失败层续挂
inline cJSON* array(cJSON* j, const char* key) { return j ? cJSON_AddArrayToObject(j, key) : nullptr; }
inline cJSON* object(cJSON* j, const char* key) { return j ? cJSON_AddObjectToObject(j, key) : nullptr; }
inline int64_t now() { return esp_timer_get_time() / 1000; }
esp_err_t send(Request, int status, const char* body, const char* mime = "application/json");
esp_err_t json(Request, const cJSON*, int status = 200);
esp_err_t message(Request, int status, const char* msg);
esp_err_t denied(Request, int status);
bool query(Request, const char* key, char* out, size_t cap);
bool originOk(Request);
void initDiagnostics();
}
