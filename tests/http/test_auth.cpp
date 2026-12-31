// auth.cpp 真实逻辑覆盖：Basic 认证、失败锁定、锁定条目不参与淘汰（m13）、Cookie 会话签发/吊销
// web_server.h 以 private→public 包含：仅访问级差异，成员顺序与布局不变
#define private public
#include "web_server.h"
#undef private
#include "http_common.h"
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <cstdlib>
#include <iostream>
using namespace web;

void web::initDiagnostics() {}
cJSON* WebServer::telemetry(View) { return nullptr; }
int WebServer::handleRoot(Request, View) { return ESP_FAIL; }
int WebServer::handleApiRequest(Request, View) { return ESP_FAIL; }
int WebServer::handleFileList(Request, const char*) { return ESP_FAIL; }
int WebServer::handleFileDownload(Request, const char*) { return ESP_FAIL; }
int WebServer::handleMetricsRequest(Request) { return ESP_FAIL; }
int WebServer::handleCalibration(Request, const cJSON*) { return ESP_FAIL; }
int WebServer::handleSaveConfig(Request, const cJSON*) { return ESP_FAIL; }
int WebServer::handleWebhook(Request, View, const cJSON*) { return ESP_FAIL; }

// lwip/sockets.h 垫片把 getpeername 重命名到此伪实现（见 run.py）
static sockaddr_in currentPeer;
int ups_fake_getpeername(int, sockaddr* addr, socklen_t* size) {
    memcpy(addr, &currentPeer, sizeof(currentPeer));
    *size = sizeof(currentPeer);
    return 0;
}

static const char* kUser = "admin";
static const char* kPass = "correct-horse";
static int cases;

static void check(bool ok) {
    if (!ok) {
        std::cerr << "auth case " << ++cases << " failed\n";
        std::abort();
    }
    ++cases;
}

static void peer(unsigned index) {
    currentPeer = {};
    currentPeer.sin_family = AF_INET;
    currentPeer.sin_addr.s_addr = htonl(0x0A000001u + index);
}

static std::string basic(const char* user, const char* pass) {
    char pair[80], encoded[120];
    snprintf(pair, sizeof(pair), "%s:%s", user, pass);
    size_t n = 0;
    assert(!mbedtls_base64_encode(reinterpret_cast<unsigned char*>(encoded), sizeof(encoded), &n,
                                  reinterpret_cast<const unsigned char*>(pair), strlen(pair)));
    return "Basic " + std::string(encoded, n);
}

static int attempt(WebServer& server, unsigned index, const char* user, const char* pass) {
    peer(index);
    httpd_req_t r;
    r.fd = 3;
    r.headers["Authorization"] = basic(user, pass);
    return server.authenticate(&r);
}

static int withCookie(WebServer& server, unsigned index, const std::string& cookie) {
    peer(index);
    httpd_req_t r;
    r.fd = 3;
    r.headers["Cookie"] = cookie;
    return server.authenticate(&r);
}

static std::string login(WebServer& server, unsigned index) {
    peer(index);
    httpd_req_t r;
    r.fd = 3;
    auto body = own(cJSON_CreateObject());
    cJSON_AddStringToObject(body.get(), "username", kUser);
    cJSON_AddStringToObject(body.get(), "password", kPass);
    check(server.auth(&r, "/api/auth/login", body.get()) == ESP_OK && r.status == 200);
    const auto& value = r.out["Set-Cookie"];
    const auto begin = value.find('=');
    const auto end = value.find(';');
    check(!value.empty() && begin != std::string::npos && end == begin + 33);   // 32 位十六进制 token
    return value.substr(begin + 1, end - begin - 1);
}

int main() {
    ConfigManager config;
    SystemManagement system;
    config.hasher = [](const char* pass, uint8_t out[32]) {
        return !mbedtls_sha256(reinterpret_cast<const unsigned char*>(pass), strlen(pass), out, 0);
    };
    check(!mbedtls_sha256(reinterpret_cast<const unsigned char*>(kPass), strlen(kPass), config.hash, 0));
    WebServer server(&config, &system);
    assert(server.begin());

    dev.time = 10000;
    check(attempt(server, 0, kUser, kPass) == 200);                 // 口令正确
    check(attempt(server, 0, "root", kPass) == 401);                // 用户名错
    check(attempt(server, 0, kUser, "wrong-pass") == 401);
    check(withCookie(server, 0, "UPSSESSION=deadbeef") == 401);     // 无 Authorization 的坏 cookie

    // 失败锁出：累计 5 次失败后连正确口令也拒绝，60s 后解锁
    for (int i = 0; i < 3; ++i) check(attempt(server, 0, kUser, "bad-password") == 401);
    check(attempt(server, 0, kUser, kPass) == 429);
    dev.time += 61000;
    check(attempt(server, 0, kUser, kPass) == 200);

    // m13 淘汰：表内 ip0（未锁、last 最旧）+ ip1..11（各 5 败已锁）。新 ip 只能淘汰未锁的 ip0；
    // 若误逐锁定条目，ip1..5 的失败计数会被清空重开，此处以“全表锁→429→到期恢复”闭环验证
    for (unsigned i = 1; i <= 11; ++i)
        for (int f = 0; f < 5; ++f) {
            dev.time += 50;
            check(attempt(server, i, kUser, "bad-password") == 401);
        }
    dev.time += 50;
    check(attempt(server, 20, kUser, "bad-password") == 401);       // 驱逐 ip0 而非锁定条目
    for (int f = 0; f < 4; ++f) check(attempt(server, 20, kUser, "bad-password") == 401);
    check(attempt(server, 21, kUser, kPass) == 429);                // 12 条目全锁：宁可 429 不逐锁
    dev.time += 61000;
    check(attempt(server, 21, kUser, kPass) == 200);                // 锁全部到期后可淘汰
    // 表满时 cookie 命中不占也不逐 tracker：重新登录拿 token 后从陌生 ip 走 cookie 恒 200
    const auto wsToken = login(server, 50);
    check(withCookie(server, 60, "UPSSESSION=" + wsToken) == 200);

    // 会话：登录签发的 cookie 可免 Basic；前缀混排仍可解析；登出即吊销
    const auto token = login(server, 30);
    check(withCookie(server, 31, "UPSSESSION=" + token) == 200);
    check(withCookie(server, 32, "X=1; UPSSESSION=" + token) == 200);
    check(withCookie(server, 33, "UPSSESSION=" + std::string(31, 'f') + "0") == 401);
    peer(34);
    {
        httpd_req_t r;
        r.fd = 3;
        r.headers["Cookie"] = "UPSSESSION=" + token;
        check(server.auth(&r, "/api/auth/logout", nullptr) == ESP_OK && r.status == 200);
        check(r.out["Set-Cookie"].find("Max-Age=0") != std::string::npos);
    }
    check(withCookie(server, 35, "UPSSESSION=" + token) == 401);    // 登出后旧 token 失效

    // setup 仅在凭据未配置时开放；成功后签发会话并清空旧凭据态
    config.hasCreds = false;
    peer(40);
    {
        httpd_req_t r;
        r.fd = 3;
        auto body = own(cJSON_CreateObject());
        cJSON_AddStringToObject(body.get(), "username", kUser);
        cJSON_AddStringToObject(body.get(), "password", "another-pass");
        check(server.auth(&r, "/api/auth/setup", body.get()) == ESP_OK && r.status == 200);
        check(config.user == kUser && config.hasHash);
    }
    config.hasCreds = true;                                           // setup 成功后凭据即就绪
    check(attempt(server, 41, kUser, kPass) == 401);                  // 旧口令不再有效
    check(attempt(server, 41, kUser, "another-pass") == 200);
    peer(42);
    {
        httpd_req_t r;
        r.fd = 3;
        check(server.auth(&r, "/api/auth/setup", nullptr) == ESP_OK && r.status == 403);
    }
    config.hasCreds = false;
    check(attempt(server, 43, kUser, "another-pass") == 403);       // 无凭据时 authenticate 直接 403

    std::cout << "Auth: " << cases << " cases passed\n";
}
