#include "http_common.h"
#include "service_memory.h"
#include <iostream>
#include <fstream>
using namespace web;

void web::initDiagnostics() {}
const string sessionToken(32, 'a');
int WebServer::authenticate(Request r, Peer* peer) {
    if (peer && !r->token.empty()) {
        assert(r->token == sessionToken);
        strcpy(peer->token, r->token.c_str());
    }
    return r->auth;
}
WebServer::Session* WebServer::session(View token, bool touch) {
    assert(token == sessionToken);
    ++ws.checks;
    if (ws.revoked) return nullptr;
    if (touch) ++ws.touches;
    return &sessions[0];
}
cJSON* WebServer::telemetry(View path) {
    assert(path == "/ws");
    auto doc = own(cJSON_CreateObject());
    add(doc.get(), "sample", ++ws.snapshots);
    return doc.release();
}
int WebServer::auth(Request, View, const cJSON*) { return ESP_FAIL; }
int WebServer::handleRoot(Request, View) { return ESP_FAIL; }
int WebServer::handleApiRequest(Request, View) { return ESP_FAIL; }
int WebServer::handleFileList(Request, const char*) { return ESP_FAIL; }
int WebServer::handleFileDownload(Request, const char*) { return ESP_FAIL; }
int WebServer::handleMetricsRequest(Request) { return ESP_FAIL; }
int WebServer::handleCalibration(Request, const cJSON*) { return ESP_FAIL; }
int WebServer::handleSaveConfig(Request, const cJSON*) { return ESP_FAIL; }
int WebServer::handleWebhook(Request, View, const cJSON*) { return ESP_FAIL; }

int cases = 0;
struct Test : httpd_req_t {
    explicit Test(string data, const char* path = "/firmware") {
        dev = Device{};
        uri = path;
        body = std::move(data);
        content_len = body.size();
    }
    Json check(int expected, string events = "", int rc = ESP_FAIL) {
        ++cases;
        auto route = routes[method];
        user_ctx = route.user_ctx;
        int result = route.handler(this);
        string actual = dev.events;
        if (expected == 200) actual.erase(std::unique(actual.begin(), actual.end(),
            [](char a, char b) { return a == 'W' && b == 'W'; }), actual.end());
        if (status != expected || actual != events || result != rc) {
            std::cerr << "case " << cases << ' ' << uri << ": expected " << expected << ' ' << events
                      << " rc=" << rc << ", got " << status << ' ' << dev.events << " rc=" << result << ' ' << response << '\n';
            std::abort();
        }
        assert(out["Cache-Control"] == "no-store" && out["X-Content-Type-Options"] == "nosniff");
        assert(mime == "application/json");
        auto j = own(cJSON_ParseWithOpts(response.c_str(), nullptr, true));
        assert(cJSON_IsObject(j.get()));
        auto ok = get(j.get(), "success");
        assert(expected == 200 ? cJSON_IsTrue(ok) : cJSON_IsFalse(ok));
        if (expected != 200) assert(text(j.get(), "message") && *text(j.get(), "message"));
        return j;
    }
    void uploaded(const string& image) {
        check(200, "SBWEVPR", ESP_OK);
        assert(pos == content_len && dev.flash == image && dev.reboot == 3000000);
        assert(dev.boot == &target && !dev.restarted);
    }
};

const string prefix = "SIG:OPENUPS-ESP32S3:VER:";
string image(size_t size = 5000, string version = "1.0.2", size_t offset = 512) {
    string bytes(size, '\x95');
    esp_image_header_t header;
    esp_app_desc_t app;
    memcpy(bytes.data(), &header, sizeof(header));
    memcpy(bytes.data()+32, &app, sizeof(app));
    string tag = prefix + version + '\0';
    assert(offset + tag.size() <= size);
    bytes.replace(offset, tag.size(), tag);
    return bytes;
}

Test form(const string& data, string boundary = "AaB03x", bool crlf = true, size_t padding = 0) {
    Test r("--" + boundary + "\r\nContent-Disposition: form-data; name=\"firmware\"; filename=\"" +
           string(padding, 'x') + "app.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n" +
           data + "\r\n--" + boundary + "--" + (crlf ? "\r\n" : ""));
    r.headers["Content-Type"] = "multipart/form-data; boundary=" + boundary;
    return r;
}

void targets() {
    Test(image(4095)).check(400);
    Test(image(4096)).uploaded(image(4096));
    Test binary(image(8192));
    binary.headers["Content-Type"] = "Application/X-Binary";
    binary.chunk = 1;
    binary.uploaded(binary.body);
    for (int index : {0,12,23,32,80,87}) {
        Test r(image());
        r.body[index] ^= 1;
        r.check(400);
    }
    Test old(image());
    dev.app.secure_version++;
    old.check(400);
    Test upgrade(image());
    dev.app.secure_version--;
    upgrade.uploaded(upgrade.body);
    Test other(image());
    strcpy(dev.app.project_name,"other");
    other.check(400);
    for (auto v : {"", "0.1.2", "1.2", "1..2", "1.2.", "1.2.3.4", "123456.0.1", "1.2.3x"})
        Test(image(5000,v)).check(400,"SBWWA");
    Test missing(image());
    missing.body[512] = 'X';
    missing.check(400,"SBWWA");
    for (size_t i = 1; i <= prefix.size()+5; ++i) {
        Test r(image(5000,"1.2.3",4096-i));
        r.uploaded(r.body);
    }
}

void multipart() {
    for (bool crlf : {false,true}) {
        for (size_t n : {4096,4097,4098,8190,8191,8192}) {
            auto data = image(n);
            data.replace(900,12,"\r\n--AaB03x--");
            auto r = form(data,"AaB03x",crlf);
            r.chunk = 3;
            r.uploaded(data);
        }
    }
    string boundary(70,'x');
    auto quoted = form(image(),boundary);
    quoted.headers["Content-Type"] = "Multipart/Form-Data;\tBOUNDARY=\"" + boundary + "\"";
    quoted.uploaded(image());
    auto header = form(image(),"b").body.find("\r\n\r\n") + 4;
    for (size_t end : {255,256,257,258,259,260,1280}) form(image(),"b",true,end-header).uploaded(image());
    form(image(),"b",true,1281-header).check(400);
    for (string b : {string(),string(71,'x'),string("bad space"),string("a;b")}) form(image(),b).check(400);
    form(image(),"b",true,1300).check(400);
    for (auto field : {"--AaB03x", "Content-Disposition", "firmware", "filename"}) {
        auto r = form(image());
        r.body.at(r.body.find(field)) = 'X';
        r.check(400);
    }
    auto nul = form(image());
    nul.body[nul.body.find("app.bin")] = 0;
    nul.check(400);
    auto broken = form(image());
    broken.body.back() = 'X';
    broken.check(400,"SBWA");
    auto shortTail = form(image());
    shortTail.body.pop_back();
    shortTail.check(400,"SBWA");
    auto shortHead = form(image());
    shortHead.body.resize(30);
    shortHead.check(400);
}

void errors() {
    heapFree = 16383;
    Test(image()).check(503);
    heapFree = 65536;
    heapBlock = 4095;
    Test(image()).check(503);
    heapBlock = 32768;
    service_memory::Lease lease;
    assert(lease.acquire(false, 36, 8));
    Test(image()).check(503);
    lease.release();
    Test missing(image());
    missing.headers.clear();
    missing.check(400);
    Test wrong(image());
    wrong.headers["Content-Type"] = "text/plain";
    wrong.check(400);
    Test unavailable(image());
    dev.next = nullptr;
    unavailable.check(503);
    Test running(image());
    dev.next = &current;
    running.check(503);
    Test huge(image(9793));
    huge.check(413);
    assert(!huge.pos);
    Test(image(8195)).check(413);
    Test(image(8193)).check(413,"SBWWA");
    Test interrupted(image());
    interrupted.body.resize(4110);
    interrupted.eof = -1;
    interrupted.check(400,"SBWA");
    Test slow(image());
    slow.chunk = 4096;
    slow.delay = 180001;
    slow.check(400,"SBWA");
    struct Failure { char fault; int code; const char* events; };
    for (auto f : {Failure{'B',500,"SB"}, {'W',500,"SBWA"}, {'E',400,"SBWWE"},
                   {'V',400,"SBWWEV"}, {'L',400,"SBWWEV"}, {'P',500,"SBWWEVP"}, {'R',500,"SBWWEVPRC"}}) {
        Test r(image());
        dev.fault = f.fault;
        r.check(f.code,f.events,f.fault == 'R' ? ESP_OK : ESP_FAIL);
        assert(!dev.reboot && dev.boot == &current && !dev.restarted);
    }
    Test restore(image());
    dev.fault = 'R';
    dev.restoreFails = true;
    auto j = restore.check(500,"SBWWEVPRC",ESP_OK);
    assert(strstr(text(j.get(),"message"),"unable to restore") && !dev.reboot && dev.boot == &target);
}

void power(SystemManagement& system) {
    for (int i = 0; i < 5; ++i) {
        Test r(image());
        system.refresh = false;
        if (i == 0) system.state.power_mode = 0;
        if (i == 1) system.state.power.ac_present = false;
        if (i == 2) system.state.power.bq24780s_connected = false;
        if (i == 3) system.state.power.last_update_time = 0;
        if (i == 4) dev.time += 2001;
        r.check(403);
        assert(!r.pos && !dev.reboot);
        system = SystemManagement{};
    }
    Test stale(image());
    system.refresh = false;
    stale.chunk = 4096;
    stale.delay = 2001;
    stale.check(403);
    system.refresh = true;
    struct Loss { char event; const char* events; size_t size; };
    for (auto loss : {Loss{'S',"S",5000}, {'B',"SBA",5000}, {'W',"SBWA",5000},
                      {'W',"SBWA",4096}, {'V',"SBWWEV",5000}}) {
        Test r(image(loss.size));
        dev.loseAcAfter = loss.event;
        r.check(403,loss.events);
        assert(dev.boot == &current && !dev.reboot && !dev.restarted);
    }
    for (bool online : {false,true}) {
        Test r(image());
        r.uploaded(r.body);
        system.state.power.ac_present = online;
        dev.time += dev.reboot / 1000;
        dev.reboot = 0;
        rebootTimer.callback(rebootTimer.arg);
        assert(dev.restarted == online);
        system.state.power.ac_present = true;
    }
}

void api() {
    for (int status : {401,403,429}) {
        Test r(image());
        r.auth = status;
        r.check(status);
        assert(!r.pos);
        if (status == 429) assert(r.out["Retry-After"] == "60");
    }
    Test cross(image());
    cross.headers["Origin"] = "http://other";
    cross.headers["Host"] = "ups";
    cross.check(403);
    assert(!cross.pos);
    Test pending(image());
    dev.reboot = 1;
    pending.check(409);
    Test getPair("", "/api/miot/pair");
    getPair.method = HTTP_GET;
    getPair.check(405,"",ESP_OK);
    assert(getPair.out["Allow"] == "POST");
    const char* lang = "/api/set-lang";
    for (const char* bad : {"[]", "{}{}", "{", R"({"lang":"en","lang":"zh"})",
                            R"({"lang":"en","obj":{"a":1,"a":2}})", R"({"lang":"en\u0000x"})",
                            R"({"lang":"en","a":[[[[[[[[[[1]]]]]]]]]]})"}) {
        Test r(bad,lang);
        auto j = r.check(400,"",ESP_OK);
        assert(is("Invalid JSON object",text(j.get(),"message")) && !dev.language);
    }
    Test("", lang).check(400,"",ESP_OK);
    Test(R"({"lang":"ja"})",lang).check(400,"",ESP_OK);
    Test(string(1025,' '),lang).check(413);
    Test(string(6145,' '),"/save").check(413);
    Test(string(12289,' '),"/api/webhook").check(413);
    Test timeout("{}",lang);
    timeout.delay = 10001;
    timeout.check(408);
    Test valid(R"({"lang":"zh"})","/api/set-lang?from=test");
    valid.chunk = 1;
    valid.headers["Origin"] = "http://UPS";
    valid.headers["Host"] = "ups";
    auto j = valid.check(200,"",ESP_OK);
    assert(dev.language == LANG_ZH && is("zh",text(j.get(),"lang")));
}

struct Client : httpd_req_t {
    explicit Client(int socket) {
        fd = socket;
        handle = routes;
        method = HTTP_GET;
        uri = "/ws";
        user_ctx = wsRoute.user_ctx;
        headers = {{"Host", "ups"}, {"Origin", "http://UPS"}};
        assert(ws.clients.emplace(fd, this).second);
    }
    Client(const Client&) = delete;
    ~Client() {
        ws.clients.erase(fd);
        if (sess_ctx) free_ctx(sess_ctx);
    }
    void reject(int expected) {
        assert(wsRoute.ws_pre_handshake_cb(this) == ESP_FAIL);
        assert(status == expected && !sess_ctx && !free_ctx);
        auto j = own(cJSON_Parse(response.c_str()));
        assert(cJSON_IsFalse(get(j.get(), "success")));
        ++cases;
    }
    void connect() {
        assert(wsRoute.ws_pre_handshake_cb(this) == ESP_OK && sess_ctx && free_ctx);
        upgraded = true;
        int sample = ws.snapshots + 1;
        assert(wsRoute.ws_post_handshake_cb(this) == (failSend ? ESP_FAIL : ESP_OK));
        assert(sent.size() == 1 && sent.front() == "{\"sample\":" + std::to_string(sample) + "}");
        ++cases;
    }
    void frame(int type, string data, int rc) {
        frameType = type;
        body = std::move(data);
        assert(wsRoute.handler(this) == rc);
        ++cases;
    }
};

void handshakes(WebServer& server) {
    assert(wsRoute.is_websocket && wsRoute.method == HTTP_GET && is("/ws", wsRoute.uri));
    assert(wsRoute.user_ctx == &server && wsRoute.handler && wsRoute.ws_pre_handshake_cb && wsRoute.ws_post_handshake_cb);
    for (int status : {401,403,429}) {
        Client denied(10);
        denied.auth = status;
        denied.reject(status);
        if (status == 429) assert(denied.out["Retry-After"] == "60");
    }
    Client cross(11), payload(12), plain(13), failed(14);
    cross.headers["Origin"] = "http://other";
    cross.reject(403);
    payload.content_len = 1;
    payload.reject(403);
    plain.frame(HTTPD_WS_TYPE_TEXT, "get", ESP_OK);
    assert(plain.status == 400 && !plain.reads);
    failed.failSend = true;
    failed.connect();
}

void pushes(WebServer& server) {
    Client first(10), second(11), plain(12);
    first.connect();
    second.connect();
    int initial = ws.snapshots;
    first.frame(HTTPD_WS_TYPE_PONG, "get", ESP_OK);
    { Client invalid(13); invalid.connect(); invalid.frame(HTTPD_WS_TYPE_BINARY, "get", ESP_FAIL); }
    { Client invalid(13); invalid.connect(); invalid.frame(HTTPD_WS_TYPE_TEXT, string(65,'x'), ESP_FAIL); }
    { Client invalid(13); invalid.connect(); invalid.frame(HTTPD_WS_TYPE_PONG, string(126,'x'), ESP_FAIL); }
    initial = ws.snapshots;
    first.frame(HTTPD_WS_TYPE_TEXT, string(64,'x'), ESP_OK);
    first.frame(HTTPD_WS_TYPE_TEXT, "get!", ESP_OK);
    assert(ws.snapshots == initial);
    first.frame(HTTPD_WS_TYPE_TEXT, "get", ESP_OK);
    assert(ws.snapshots == initial + 1 && first.sent.size() == 2 && second.sent.size() == 2);
    assert(first.sent.back() == second.sent.back());
    dev.time += 999;
    server.notifyClients();
    server.notifyClients();
    assert(ws.queued == 1 && ws.snapshots == initial + 1);
    ws.run();
    assert(ws.snapshots == initial + 1);
    ++dev.time;
    server.notifyClients();
    ws.run();
    assert(ws.snapshots == initial + 2);
    server.notifyClients();
    server.notifyClients(true);
    server.notifyClients();
    assert(ws.queued == 3 && ws.snapshots == initial + 2);
    ws.run();
    assert(ws.snapshots == initial + 3);
    server.notifyClients();
    ws.run();
    assert(ws.snapshots == initial + 3);
    ws.failQueue = true;
    server.notifyClients(true);
    assert(!ws.work && ws.queued == 5);
    ws.failQueue = false;
    server.notifyClients();
    ws.run();
    assert(ws.snapshots == initial + 4);
    ws.failList = true;
    server.notifyClients(true);
    ws.run();
    assert(ws.snapshots == initial + 4 && !first.closes && !second.closes);
    ws.failList = false;
    first.failSend = true;
    server.notifyClients(true);
    ws.run();
    assert(first.closes == 1 && !second.closes && !plain.closes && plain.sent.empty());
    assert(first.sent.size() == 6 && second.sent.size() == 6 && first.sent.back() == second.sent.back());
}

void sessions(WebServer& server, ConfigManager& config) {
    Client basic(10), cookie(11), missing(12);
    missing.upgraded = true;
    basic.connect();
    cookie.token = sessionToken;
    cookie.connect();
    int initial = ws.snapshots;
    dev.time += 86400000 - 1;
    basic.frame(HTTPD_WS_TYPE_PONG, "", ESP_OK);
    cookie.frame(HTTPD_WS_TYPE_PONG, "", ESP_OK);
    assert(ws.touches == 1 && ws.checks == 1);
    ++dev.time;
    basic.frame(HTTPD_WS_TYPE_TEXT, "get", ESP_FAIL);
    assert(basic.reads == 1);
    server.cleanupWsClients();
    assert(!basic.closes && !missing.closes);
    ws.run();
    assert(basic.closes == 1 && missing.closes == 1 && !cookie.closes);
    assert(ws.snapshots == initial && ws.touches == 1 && ws.checks == 2);
    server.notifyClients(true);
    ws.run();
    assert(cookie.sent.size() == 2 && basic.sent.size() == 1 && missing.sent.empty());
    assert(ws.touches == 1 && ws.checks == 3);
    ws.revoked = true;
    cookie.frame(HTTPD_WS_TYPE_TEXT, "get", ESP_FAIL);
    assert(cookie.reads == 1);
    server.notifyClients(true);
    ws.run();
    assert(cookie.closes == 1 && ws.snapshots == initial + 1);
    ws.revoked = false;
    Client fresh(13);
    fresh.connect();
    config.hasHash = false;
    fresh.frame(HTTPD_WS_TYPE_PONG, "", ESP_FAIL);
    server.cleanupWsClients();
    ws.run();
    assert(!fresh.reads && fresh.closes == 1 && fresh.sent.size() == 1);
    config.hasHash = true;
}

void releaseImages(const char* ota, const char* factory) {
    auto load=[](const char* path) {
        std::ifstream input(path,std::ios::binary);
        assert(input);
        return string(std::istreambuf_iterator<char>(input),{});
    };
    target = {0x490000,0x480000};
    const auto data=load(ota);
    assert(data.size()>4096 && data.size()<=target.size);
    Test raw(data);
    dev.app.secure_version=0;
    raw.uploaded(data);
    auto upload=form(data);
    dev.app.secure_version=0;
    upload.uploaded(data);
    Test wrong(load(factory));
    dev.app.secure_version=0;
    wrong.check(400);
    assert(dev.flash.empty() && dev.boot==&current);
}

int main(int argc, char** argv) {
    assert(argc==1 || argc==3);
    ConfigManager config;
    SystemManagement system;
    WebServer server(&config,&system);
    server.notifyClients(true);
    server.cleanupWsClients();
    assert(!ws.queued);
    assert(server.begin());
    targets();
    multipart();
    errors();
    power(system);
    api();
    handshakes(server);
    pushes(server);
    sessions(server,config);
    assert(ws.clients.empty() && !ws.work);
    if (argc==3) releaseImages(argv[1],argv[2]);
    WebServer configOnly(&config,nullptr);
    assert(configOnly.begin());
    Test noSystem(image());
    noSystem.check(403);
    assert(!noSystem.pos && !dev.reboot);
    std::cout << "HTTP/OTA/WebSocket: " << cases << " cases passed\n";
}
