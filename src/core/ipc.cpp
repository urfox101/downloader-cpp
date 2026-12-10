#include "dlcore/ipc.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace dlcore {

namespace {

#ifdef _WIN32
struct WsaGuard {
    WsaGuard() {
        WSADATA d{};
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};
void ensure_wsa() {
    static WsaGuard guard;
}
void close_sock(std::intptr_t s) noexcept {
    if (s >= 0 && static_cast<SOCKET>(s) != INVALID_SOCKET) {
        closesocket(static_cast<SOCKET>(s));
    }
}
#else
void ensure_wsa() {}
void close_sock(std::intptr_t s) noexcept {
    if (s >= 0) ::close(static_cast<int>(s));
}
#endif

Result<void> publish_endpoint(const std::filesystem::path& path, const std::string& payload) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return Result<void>::err("cannot create IPC state directory: " + ec.message());

    auto temp = path;
#ifdef _WIN32
    temp += "." + generate_random_hex(8) + ".tmp";
    const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return Result<void>::err("cannot create temporary IPC endpoint (" +
                                 std::to_string(GetLastError()) + ")");
    }
    DWORD written{};
    const auto length = static_cast<DWORD>(payload.size());
    const bool write_ok = WriteFile(file, payload.data(), length, &written, nullptr) &&
                          written == length;
    const bool close_ok = CloseHandle(file) != 0;
    if (write_ok && close_ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        return Result<void>::ok();
    }
#else
    // Set private permissions at creation, and publish only after the file is complete.
    std::string temp_name = temp.string() + ".tmp.XXXXXX";
    const int file = ::mkstemp(temp_name.data());
    if (file < 0) {
        return Result<void>::err("cannot create private IPC endpoint: " +
                                 std::error_code(errno, std::generic_category()).message());
    }
    temp = temp_name;
    std::size_t written = 0;
    while (written < payload.size()) {
        const auto count = ::write(file, payload.data() + written, payload.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        written += static_cast<std::size_t>(count);
    }
    const bool close_ok = ::close(file) == 0;
    if (written == payload.size() && close_ok) {
        std::filesystem::rename(temp, path, ec);
        if (!ec) return Result<void>::ok();
    }
#endif
    std::filesystem::remove(temp, ec);
    return Result<void>::err("cannot write or replace IPC endpoint file");
}

}  // namespace

IpcServer::IpcServer(std::filesystem::path state_dir, Handler handler)
    : state_dir_(std::move(state_dir)), handler_(std::move(handler)) {}

IpcServer::~IpcServer() noexcept {
    stop();
}

Result<IpcEndpoint> IpcServer::start() {
    if (listen_sock_ >= 0) return Result<IpcEndpoint>::err("IPC server is already listening");
    ensure_wsa();
    const auto sock = ::socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
    if (sock == INVALID_SOCKET) return Result<IpcEndpoint>::err("IPC socket creation failed");
#else
    if (sock < 0) return Result<IpcEndpoint>::err("IPC socket creation failed");
#endif
    listen_sock_ = static_cast<std::intptr_t>(sock);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(sock, 16) != 0) {
        close_sock(listen_sock_);
        listen_sock_ = -1;
        return Result<IpcEndpoint>::err("IPC bind/listen failed");
    }

    socklen_t len = sizeof(addr);
    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        close_sock(listen_sock_);
        listen_sock_ = -1;
        return Result<IpcEndpoint>::err("IPC getsockname failed");
    }

    endpoint_.port = ntohs(addr.sin_port);
    endpoint_.token = generate_random_hex(32);

    json::Object obj;
    obj["port"] = static_cast<std::uint64_t>(endpoint_.port);
    obj["token"] = endpoint_.token;
    const auto published = publish_endpoint(
        state_dir_ / "ipc.json", json::dump_compact(json::Value(std::move(obj))) + "\n");
    if (!published) {
        close_sock(listen_sock_);
        listen_sock_ = -1;
        return Result<IpcEndpoint>::err(published.error());
    }

    thread_ = std::jthread([this](std::stop_token st) {
        while (!st.stop_requested()) {
#ifdef _WIN32
            WSAPOLLFD pfd{};
            pfd.fd = static_cast<SOCKET>(listen_sock_);
            pfd.events = POLLIN;
            const int rc = WSAPoll(&pfd, 1, 200);
#else
            pollfd pfd{static_cast<int>(listen_sock_), POLLIN, 0};
            const int rc = ::poll(&pfd, 1, 200);
#endif
            if (rc <= 0) continue;

            sockaddr_in cli{};
            socklen_t clen = sizeof(cli);
            const auto cs = ::accept(
                static_cast<std::remove_const_t<decltype(sock)>>(listen_sock_),
                reinterpret_cast<sockaddr*>(&cli), &clen);
#ifdef _WIN32
            if (cs == INVALID_SOCKET) continue;
#else
            if (cs < 0) continue;
#endif
            // One thread serves every connection, so a client that connects and sends
            // nothing (or never finishes its line) must not hold it: the request has to
            // arrive within kRequestTimeout, and stop() is honoured while waiting.
            constexpr auto kRequestTimeout = std::chrono::seconds(5);
            const auto deadline = std::chrono::steady_clock::now() + kRequestTimeout;
            std::string line;
            std::array<char, 4096> buf{};
            while (line.size() < 8 * 1024 * 1024 && !st.stop_requested()) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now());
                if (left.count() <= 0) break;
                const int wait_ms = static_cast<int>(std::min<std::int64_t>(left.count(), 200));
#ifdef _WIN32
                WSAPOLLFD cpfd{};
                cpfd.fd = cs;
                cpfd.events = POLLIN;
                const int ready = WSAPoll(&cpfd, 1, wait_ms);
#else
                pollfd cpfd{static_cast<int>(cs), POLLIN, 0};
                const int ready = ::poll(&cpfd, 1, wait_ms);
#endif
                if (ready < 0) break;
                if (ready == 0) continue;
                const auto n = ::recv(cs, buf.data(), static_cast<int>(buf.size()), 0);
                if (n <= 0) break;
                line.append(buf.data(), static_cast<std::size_t>(n));
                if (line.find('\n') != std::string::npos) break;
            }
            if (const auto nl = line.find('\n'); nl != std::string::npos) {
                line.resize(nl);
            }

            json::Object reply;
            const auto parsed = json::parse(line);
            if (!parsed || !parsed.value->is_object()) {
                reply["ok"] = false;
                reply["error"] = "invalid json";
            } else {
                const auto* tok = parsed.value->get("token");
                if (!tok || !tok->as_string() ||
                    !constant_time_equal(*tok->as_string(), endpoint_.token)) {
                    reply["ok"] = false;
                    reply["error"] = "bad token";
                } else {
                    IpcCommand cmd;
                    if (const auto* c = parsed.value->get("cmd"); c && c->as_string()) {
                        cmd.cmd = std::string(*c->as_string());
                    }
                    if (const auto* dls = parsed.value->get("downloads"); dls && dls->as_array()) {
                        for (const auto& item : *dls->as_array()) {
                            if (!item.is_object()) continue;
                            IpcAddItem ai;
                            if (const auto* u = item.get("url"); u && u->as_string()) {
                                ai.url = std::string(*u->as_string());
                            }
                            if (const auto* r = item.get("referrer"); r && r->as_string()) {
                                ai.referrer = std::string(*r->as_string());
                            }
                            if (const auto* f = item.get("filename"); f && f->as_string()) {
                                ai.filename = std::string(*f->as_string());
                            }
                            if (const auto* ch = item.get("checksum"); ch && ch->as_string()) {
                                ai.checksum = std::string(*ch->as_string());
                            }
                            if (const auto* ck = item.get("cookie"); ck && ck->as_string()) {
                                ai.cookie = std::string(*ck->as_string());
                            }
                            if (!ai.url.empty()) cmd.downloads.push_back(std::move(ai));
                        }
                    }
                    if (handler_) handler_(cmd);
                    reply["ok"] = true;
                    reply["version"] = std::string(kAppVersion);
                }
            }
            const std::string out = json::dump_compact(json::Value(std::move(reply))) + "\n";
#ifdef _WIN32
            ::send(cs, out.data(), static_cast<int>(out.size()), 0);
            closesocket(cs);
#else
            ::send(cs, out.data(), out.size(), MSG_NOSIGNAL);
            ::close(cs);
#endif
        }
    });

    return Result<IpcEndpoint>::ok(endpoint_);
}

void IpcServer::stop() {
    thread_.request_stop();
    if (thread_.joinable()) thread_.join();
    if (listen_sock_ >= 0) {
        close_sock(listen_sock_);
        listen_sock_ = -1;
        const auto published = read_ipc_endpoint(state_dir_);
        if (published && published.value().token == endpoint_.token) {
            std::error_code ec;
            std::filesystem::remove(state_dir_ / "ipc.json", ec);
        }
    }
}

Result<IpcEndpoint> read_ipc_endpoint(const std::filesystem::path& state_dir) {
    std::ifstream in(state_dir / "ipc.json");
    if (!in) return Result<IpcEndpoint>::err("IPC endpoint not found (app not running)");
    std::ostringstream oss;
    oss << in.rdbuf();
    const auto parsed = json::parse(oss.str());
    if (!parsed || !parsed.value->is_object()) {
        return Result<IpcEndpoint>::err("invalid ipc.json");
    }
    const auto* p = parsed.value->get("port");
    const auto* t = parsed.value->get("token");
    if (!p || !p->as_u64() || !t || !t->as_string()) {
        return Result<IpcEndpoint>::err("incomplete ipc.json");
    }
    return Result<IpcEndpoint>::ok(
        IpcEndpoint{static_cast<std::uint16_t>(*p->as_u64()), std::string(*t->as_string())});
}

Result<json::Value> send_ipc_request(
    const IpcEndpoint& ep, const json::Value& request_with_cmd) {
    ensure_wsa();
    const auto sock = ::socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
    if (sock == INVALID_SOCKET) return Result<json::Value>::err("network error: socket failed");
#else
    if (sock < 0) return Result<json::Value>::err("network error: socket failed");
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(ep.port);
    if (::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_sock(static_cast<std::intptr_t>(sock));
        return Result<json::Value>::err("network error: IPC connect failed");
    }

    json::Object req_obj;
    if (const auto* o = request_with_cmd.as_object()) req_obj = *o;
    req_obj["token"] = ep.token;
    const std::string payload = json::dump_compact(json::Value(std::move(req_obj))) + "\n";
#ifdef _WIN32
    ::send(sock, payload.data(), static_cast<int>(payload.size()), 0);
#else
    ::send(sock, payload.data(), payload.size(), MSG_NOSIGNAL);
#endif

    std::string resp;
    std::array<char, 4096> buf{};
    while (resp.size() < 1024 * 1024) {
        const auto n = ::recv(sock, buf.data(), static_cast<int>(buf.size()), 0);
        if (n <= 0) break;
        resp.append(buf.data(), static_cast<std::size_t>(n));
        if (resp.find('\n') != std::string::npos) break;
    }
    close_sock(static_cast<std::intptr_t>(sock));
    if (const auto nl = resp.find('\n'); nl != std::string::npos) resp.resize(nl);
    const auto parsed = json::parse(resp);
    if (!parsed) return Result<json::Value>::err("invalid IPC response");
    return Result<json::Value>::ok(*parsed.value);
}

namespace browser {

namespace {

json::Value make_manifest(const std::filesystem::path& host_exe_path) {
    json::Object obj;
    obj["name"] = std::string(kNativeHostName);
    obj["description"] = "Downloader Native Messaging Host (C++20)";
    std::string p = host_exe_path.string();
    if (p.starts_with("\\\\?\\")) p = p.substr(4);
    obj["path"] = p;
    obj["type"] = "stdio";
    json::Array origins;
    origins.emplace_back("chrome-extension://" + std::string(kExtensionId) + "/");
    obj["allowed_origins"] = std::move(origins);
    return json::Value(std::move(obj));
}

#ifdef _WIN32
const wchar_t* reg_subkey_for(BrowserKind k) noexcept {
    switch (k) {
        case BrowserKind::Chrome:
            return L"Software\\Google\\Chrome\\NativeMessagingHosts\\io.github.stevenke1981.downloader";
        case BrowserKind::Brave:
            return L"Software\\BraveSoftware\\Brave-Browser\\NativeMessagingHosts\\io.github.stevenke1981.downloader";
        case BrowserKind::Edge:
            return L"Software\\Microsoft\\Edge\\NativeMessagingHosts\\io.github.stevenke1981.downloader";
        case BrowserKind::Chromium:
            return L"Software\\Chromium\\NativeMessagingHosts\\io.github.stevenke1981.downloader";
    }
    return L"Software\\Google\\Chrome\\NativeMessagingHosts\\io.github.stevenke1981.downloader";
}
#else
std::filesystem::path xdg_manifest_for(BrowserKind k) {
    std::filesystem::path base;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / ".config";
    } else {
        base = std::filesystem::temp_directory_path();
    }
    std::string sub;
    switch (k) {
        case BrowserKind::Chrome: sub = "google-chrome"; break;
        case BrowserKind::Brave: sub = "BraveSoftware/Brave-Browser"; break;
        case BrowserKind::Edge: sub = "microsoft-edge"; break;
        case BrowserKind::Chromium: sub = "chromium"; break;
    }
    return base / sub / "NativeMessagingHosts" / (std::string(kNativeHostName) + ".json");
}
#endif

}  // namespace

Result<std::vector<std::filesystem::path>> register_native_host(
    const std::filesystem::path& state_dir,
    const std::filesystem::path& host_exe_path) {
    const std::string content = json::dump_pretty(make_manifest(host_exe_path)) + "\n";
    std::vector<std::filesystem::path> written;

#ifdef _WIN32
    std::error_code ec;
    std::filesystem::create_directories(state_dir, ec);
    const auto manifest_path = state_dir / (std::string(kNativeHostName) + ".json");
    {
        std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
        if (!out) return Result<std::vector<std::filesystem::path>>::err("cannot write manifest");
        out << content;
    }
    const std::wstring wpath = manifest_path.wstring();
    for (BrowserKind k : {BrowserKind::Chrome, BrowserKind::Brave, BrowserKind::Edge, BrowserKind::Chromium}) {
        for (REGSAM view : {KEY_WOW64_32KEY, KEY_WOW64_64KEY}) {
            HKEY hkey = nullptr;
            if (RegCreateKeyExW(
                    HKEY_CURRENT_USER, reg_subkey_for(k), 0, nullptr, 0,
                    KEY_WRITE | view, nullptr, &hkey, nullptr) == ERROR_SUCCESS) {
                RegSetValueExW(
                    hkey, nullptr, 0, REG_SZ,
                    reinterpret_cast<const BYTE*>(wpath.c_str()),
                    static_cast<DWORD>((wpath.size() + 1) * sizeof(wchar_t)));
                RegCloseKey(hkey);
            }
        }
    }
    written.push_back(manifest_path);
#else
    (void)state_dir;
    for (BrowserKind k : {BrowserKind::Chrome, BrowserKind::Brave, BrowserKind::Edge, BrowserKind::Chromium}) {
        const auto mpath = xdg_manifest_for(k);
        std::error_code ec;
        std::filesystem::create_directories(mpath.parent_path(), ec);
        std::ofstream out(mpath, std::ios::binary | std::ios::trunc);
        if (out) {
            out << content;
            written.push_back(mpath);
        }
    }
#endif
    return Result<std::vector<std::filesystem::path>>::ok(std::move(written));
}

Result<void> unregister_native_host(const std::filesystem::path& state_dir) {
    std::error_code ec;
#ifdef _WIN32
    for (BrowserKind k : {BrowserKind::Chrome, BrowserKind::Brave, BrowserKind::Edge, BrowserKind::Chromium}) {
        for (REGSAM view : {KEY_WOW64_32KEY, KEY_WOW64_64KEY}) {
            RegDeleteKeyExW(HKEY_CURRENT_USER, reg_subkey_for(k), view, 0);
        }
    }
    std::filesystem::remove(state_dir / (std::string(kNativeHostName) + ".json"), ec);
#else
    (void)state_dir;
    for (BrowserKind k : {BrowserKind::Chrome, BrowserKind::Brave, BrowserKind::Edge, BrowserKind::Chromium}) {
        std::filesystem::remove(xdg_manifest_for(k), ec);
    }
#endif
    return Result<void>::ok();
}

RegistrationStatus check_registration(
    const std::filesystem::path& state_dir, BrowserKind kind) {
    RegistrationStatus st;
#ifdef _WIN32
    (void)state_dir;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER, reg_subkey_for(kind), 0,
            KEY_READ | KEY_WOW64_32KEY, &hkey) == ERROR_SUCCESS) {
        wchar_t buf[1024]{};
        DWORD sz = sizeof(buf);
        if (RegQueryValueExW(hkey, nullptr, nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS) {
            st.manifest_path = std::filesystem::path(buf);
        }
        RegCloseKey(hkey);
    }
#else
    (void)state_dir;
    st.manifest_path = xdg_manifest_for(kind);
#endif
    if (st.manifest_path.empty() || !std::filesystem::exists(st.manifest_path)) {
        st.detail = "manifest not found";
        return st;
    }
    std::ifstream in(st.manifest_path);
    std::ostringstream oss;
    oss << in.rdbuf();
    const auto parsed = json::parse(oss.str());
    if (!parsed || !parsed.value->is_object()) {
        st.detail = "invalid manifest JSON";
        return st;
    }
    if (const auto* p = parsed.value->get("path"); p && p->as_string()) {
        st.host_path = std::string(*p->as_string());
        st.registered = std::filesystem::exists(st.host_path);
        st.detail = st.registered ? "ok" : "host executable missing";
    }
    return st;
}

}  // namespace browser

}  // namespace dlcore
