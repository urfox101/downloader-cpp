// Unit tests for the Remote Control HTTP API (src/core/remote.cpp).
#include "dlcore/http_client.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/remote.hpp"
#include "dlcore/util.hpp"

#include <array>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL at line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define EXPECT(x) expect((x), #x, __LINE__)

constexpr std::string_view kToken = "0123456789abcdef0123456789abcdef";
constexpr std::string_view kAuth = "Bearer 0123456789abcdef0123456789abcdef";

// Never touches the network: every request fails immediately.
class FailingHttpClient final : public dlcore::IHttpClient {
public:
    dlcore::Result<dlcore::HttpResponse> send(const dlcore::HttpRequest&, std::stop_token) override {
        return dlcore::Result<dlcore::HttpResponse>::err("network error: offline test client");
    }
};

struct TempDir {
    std::filesystem::path path;
    TempDir()
        : path(std::filesystem::temp_directory_path() /
               ("dlcpp_remote_" + dlcore::generate_random_hex(8))) {
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

std::string_view code_of(const dlcore::RemoteResponse& r) {
    const auto* c = r.body.get("code");
    return c && c->as_string() ? *c->as_string() : std::string_view{};
}

dlcore::RemoteResponse call(dlcore::Manager& m, std::string_view method, std::string_view target,
                            std::string_view body = {}) {
    return dlcore::route_remote_request(m, kToken, method, target, kAuth, body);
}

void test_token() {
    const auto a = dlcore::generate_remote_token();
    const auto b = dlcore::generate_remote_token();
    EXPECT(a.is_ok() && b.is_ok());
    if (!a || !b) return;
    EXPECT(a.value().size() == 64);
    EXPECT(a.value() != b.value());
    EXPECT(a.value().find_first_not_of("0123456789abcdef") == std::string::npos);
    dlcore::RemoteSettings s;
    s.enabled = true;
    s.token = a.value();
    EXPECT(!s.validate().has_value());
}

void test_auth(dlcore::Manager& m) {
    for (const std::string_view auth :
         {std::string_view{}, std::string_view{"Bearer wrong"}, std::string_view{kToken},
          std::string_view{"Bearer 0123456789abcdef0123456789abcdeX"}}) {
        const auto r = dlcore::route_remote_request(m, kToken, "GET", "/version", auth, {});
        EXPECT(r.status == 401);
        EXPECT(code_of(r) == "auth");
        const auto* e = r.body.get("error");
        EXPECT(e && e->as_string() && *e->as_string() == "authentication required");
    }
    // An empty configured token never authenticates.
    EXPECT(dlcore::route_remote_request(m, "", "GET", "/version", "Bearer ", {}).status == 401);
    // Auth is checked before routing.
    EXPECT(dlcore::route_remote_request(m, kToken, "GET", "/nope", "", {}).status == 401);

    const auto ok = call(m, "GET", "/version");
    EXPECT(ok.status == 200);
    const auto* v = ok.body.get("version");
    EXPECT(v && v->as_string() && !v->as_string()->empty());
}

void test_routes(dlcore::Manager& m, const std::filesystem::path& dir) {
    const std::string dir_json = dlcore::json::dump_compact(dlcore::json::Value(dir.string()));

    auto list = call(m, "GET", "/downloads");
    EXPECT(list.status == 200 && list.body.as_array() && list.body.as_array()->empty());
    EXPECT(call(m, "GET", "/modules").status == 200);
    EXPECT(call(m, "GET", "/modules").body.as_array() != nullptr);

    const std::string add_body = R"({"url":"http://127.0.0.1:9/a.bin","start":false,"dir":)" +
                                 dir_json +
                                 R"(,"name":"a.bin","connections":4,"priority":2,)"
                                 R"("headers":{"X-Test":"1"},"kind":"video","conflict":"skip",)"
                                 R"("mirrors":["https://example.com/a.bin"],"unique":true})";
    const auto added = call(m, "POST", "/downloads", add_body);
    EXPECT(added.status == 201);
    const auto* idv = added.body.get("id");
    EXPECT(idv && idv->as_u64());
    if (!idv || !idv->as_u64()) return;
    const std::string id = std::to_string(*idv->as_u64());

    const auto status = call(m, "GET", "/downloads/" + id);
    EXPECT(status.status == 200);
    const auto* st = status.body.get("status");
    EXPECT(st && st->as_string() && *st->as_string() == "paused");
    const auto* conn = status.body.get("connections");
    EXPECT(conn && conn->as_u64() && *conn->as_u64() == 4);
    const auto* prio = status.body.get("priority");
    EXPECT(prio && prio->as_i64() && *prio->as_i64() == 2);

    list = call(m, "GET", "/downloads");
    EXPECT(list.body.as_array() && list.body.as_array()->size() == 1);

    // unique duplicate -> 409 duplicate
    const auto dup = call(m, "POST", "/downloads",
                          R"({"url":"http://127.0.0.1:9/a.bin","start":false,"unique":true})");
    EXPECT(dup.status == 409);
    EXPECT(code_of(dup) == "duplicate");

    // Validation failures -> 400 invalid
    for (const std::string_view bad :
         {std::string_view{"{not json"}, std::string_view{"[]"}, std::string_view{"{}"},
          std::string_view{R"({"url":"http://x/a","connections":0})"},
          std::string_view{R"({"url":"http://x/a","connections":33})"},
          std::string_view{R"({"url":"http://x/a","bogus":1})"},
          std::string_view{R"({"url":"http://x/a","kind":"tape"})"},
          std::string_view{R"({"url":"http://x/a","conflict":"merge"})"},
          std::string_view{R"({"url":"http://x/a","checksum":"zz"})"},
          std::string_view{R"({"url":"http://x/a","mirrors":["ftp://x/a"]})"},
          std::string_view{R"({"url":"http://x/a","headers":"X: y"})"},
          std::string_view{R"({"url":"http://x/a","start":"no"})"}}) {
        const auto r = call(m, "POST", "/downloads", bad);
        EXPECT(r.status == 400);
        EXPECT(code_of(r) == "invalid");
    }
    const std::string nine = R"({"url":"http://x/a","mirrors":[)" + [] {
        std::string s;
        for (int i = 0; i < 9; ++i) s += std::string(i ? "," : "") + "\"http://m/" + std::to_string(i) + "\"";
        return s;
    }() + "]}";
    EXPECT(call(m, "POST", "/downloads", nine).status == 400);
    // headers as a list of pairs is accepted
    const auto pairs = call(m, "POST", "/downloads",
                            R"({"url":"http://127.0.0.1:9/b.bin","start":false,"dir":)" + dir_json +
                                R"(,"headers":[["X-A","1"]],"checksum":"sha256:)" +
                                std::string(64, 'a') + R"("})");
    EXPECT(pairs.status == 201);

    // Pause / start / remove; unknown ids and routes 404
    EXPECT(call(m, "POST", "/downloads/" + id + "/pause").status == 200);
    EXPECT(call(m, "POST", "/pause-all").status == 200);
    EXPECT(call(m, "GET", "/downloads/999999").status == 404);
    EXPECT(code_of(call(m, "GET", "/downloads/999999")) == "invalid");
    EXPECT(call(m, "GET", "/downloads/abc").status == 404);
    EXPECT(call(m, "POST", "/downloads/" + id + "/explode").status == 404);
    EXPECT(call(m, "GET", "/nope").status == 404);
    EXPECT(call(m, "PUT", "/downloads").status == 404);

    // Export, then import into the same manager (paused) and check the report.
    const auto exported = call(m, "GET", "/export");
    EXPECT(exported.status == 200);
    const auto* dls = exported.body.get("downloads");
    EXPECT(dls && dls->as_array() && dls->as_array()->size() == 2);
    const std::string text = dlcore::json::dump_compact(exported.body);
    const auto imported = call(m, "POST", "/import?start=0", text);
    EXPECT(imported.status == 200);
    const auto* imp_added = imported.body.get("added");
    const auto* imp_skipped = imported.body.get("skipped");
    // Imports are unique: both entries are already queued here.
    EXPECT(imp_added && imp_added->as_array() && imp_added->as_array()->empty());
    EXPECT(imp_skipped && imp_skipped->as_array() && imp_skipped->as_array()->size() == 2);
    if (imp_skipped && imp_skipped->as_array() && !imp_skipped->as_array()->empty()) {
        const auto& first = imp_skipped->as_array()->front();
        EXPECT(first.get("url") && first.get("reason"));
    }
    {
        const TempDir other;
        dlcore::Manager fresh(other.path, std::make_shared<FailingHttpClient>());
        const auto into_fresh = call(fresh, "POST", "/import?start=0", text);
        EXPECT(into_fresh.status == 200);
        const auto* fresh_added = into_fresh.body.get("added");
        EXPECT(fresh_added && fresh_added->as_array() && fresh_added->as_array()->size() == 2);
        const auto fresh_list = call(fresh, "GET", "/downloads");
        EXPECT(fresh_list.body.as_array() && fresh_list.body.as_array()->size() == 2);
        if (fresh_list.body.as_array() && !fresh_list.body.as_array()->empty()) {
            const auto* st2 = fresh_list.body.as_array()->front().get("status");
            EXPECT(st2 && st2->as_string() && *st2->as_string() == "paused");
        }
        fresh.shutdown();
    }
    const auto bad_import = call(m, "POST", "/import", "nope");
    EXPECT(bad_import.status == 400);
    EXPECT(code_of(bad_import) == "invalid");

    EXPECT(call(m, "DELETE", "/downloads/" + id).status == 200);
    EXPECT(call(m, "GET", "/downloads/" + id).status == 404);
    EXPECT(call(m, "GET", "/downloads").body.as_array()->size() == 1);
}

#ifdef _WIN32
using RawSocket = SOCKET;
void close_raw(RawSocket s) { closesocket(s); }
#else
using RawSocket = int;
void close_raw(RawSocket s) { ::close(s); }
#endif

// Sends `request` to 127.0.0.1:port and returns the whole response (or "" on failure).
std::string http_exchange(std::uint16_t port, std::string_view request) {
    const RawSocket s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_raw(s);
        return {};
    }
    ::send(s, request.data(), static_cast<int>(request.size()), 0);
    std::string out;
    std::array<char, 4096> buf{};
    while (true) {
        const auto n = ::recv(s, buf.data(), static_cast<int>(buf.size()), 0);
        if (n <= 0) break;
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    close_raw(s);
    return out;
}

void test_socket_round_trip(dlcore::Manager& m) {
    dlcore::RemoteSettings disabled;
    disabled.token = std::string(kToken);
    EXPECT(!dlcore::RemoteServer::start(m, disabled));

    dlcore::RemoteSettings s;
    s.enabled = true;
    s.bind = "127.0.0.1:0";
    s.token = std::string(kToken);
    auto started = dlcore::RemoteServer::start(m, s, std::chrono::milliseconds(300));
    EXPECT(started.is_ok());
    if (!started) {
        std::cerr << started.error() << '\n';
        return;
    }
    const auto& server = started.value();
    const std::string address = server->address();
    EXPECT(address.rfind("127.0.0.1:", 0) == 0);
    const auto port = static_cast<std::uint16_t>(std::stoul(address.substr(address.rfind(':') + 1)));
    EXPECT(port != 0);

    const std::string ok = http_exchange(
        port, "GET /version HTTP/1.1\r\nHost: x\r\nAuthorization: " + std::string(kAuth) + "\r\n\r\n");
    EXPECT(ok.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    EXPECT(ok.find("Content-Type: application/json\r\n") != std::string::npos);
    EXPECT(ok.find("Connection: close\r\n") != std::string::npos);
    const auto body_at = ok.find("\r\n\r\n");
    EXPECT(body_at != std::string::npos);
    if (body_at != std::string::npos) {
        const std::string body = ok.substr(body_at + 4);
        EXPECT(ok.find("Content-Length: " + std::to_string(body.size()) + "\r\n") != std::string::npos);
        const auto parsed = dlcore::json::parse(body);
        EXPECT(parsed && parsed.value->get("version"));
    }

    const std::string post_body = R"({"url":"http://127.0.0.1:9/sock.bin","start":false})";
    const std::string created = http_exchange(
        port, "POST /downloads HTTP/1.1\r\nAuthorization: " + std::string(kAuth) +
                  "\r\nContent-Length: " + std::to_string(post_body.size()) + "\r\n\r\n" + post_body);
    EXPECT(created.rfind("HTTP/1.1 201 Created\r\n", 0) == 0);

    const std::string unauth = http_exchange(port, "GET /downloads HTTP/1.1\r\n\r\n");
    EXPECT(unauth.rfind("HTTP/1.1 401 Unauthorized\r\n", 0) == 0);
    EXPECT(unauth.find(R"("code":"auth")") != std::string::npos);

    const std::string too_big = http_exchange(
        port, "POST /import HTTP/1.1\r\nAuthorization: " + std::string(kAuth) +
                  "\r\nContent-Length: " + std::to_string(dlcore::kRemoteMaxBodyBytes + 1) + "\r\n\r\n");
    EXPECT(too_big.rfind("HTTP/1.1 413 ", 0) == 0);

    const std::string bad_line = http_exchange(port, "garbage\r\n\r\n");
    EXPECT(bad_line.rfind("HTTP/1.1 400 ", 0) == 0);

    // Incomplete head: the server answers 408 after the (shortened) read timeout.
    const std::string slow = http_exchange(port, "GET /version HTTP/1.1\r\n");
    EXPECT(slow.rfind("HTTP/1.1 408 ", 0) == 0);
    EXPECT(slow.find(R"("code":"network")") != std::string::npos);

    server->stop();
    EXPECT(http_exchange(port, "GET /version HTTP/1.1\r\n\r\n").empty());
}

}  // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    test_token();
    {
        const TempDir tmp;
        dlcore::Manager manager(tmp.path / "state", std::make_shared<FailingHttpClient>());
        test_auth(manager);
        test_routes(manager, tmp.path / "dl");
        test_socket_round_trip(manager);
        manager.shutdown();
    }
    if (g_failures == 0) {
        std::cout << "test_remote: all tests passed\n";
        return 0;
    }
    std::cerr << "test_remote: " << g_failures << " failure(s)\n";
    return 1;
}
