#include "dlcore/remote.hpp"

#include "dlcore/modules.hpp"

#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/manager.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <list>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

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
#include <bcrypt.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace dlcore {

namespace {

// ---------------------------------------------------------------- sockets ---

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
struct WsaGuard {
    WsaGuard() {
        WSADATA d{};
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};
void ensure_wsa() {
    static WsaGuard guard;
}
void close_socket(SocketHandle s) noexcept {
    if (s != kInvalidSocket) closesocket(s);
}
int poll_one(SocketHandle s, short events, int timeout_ms) noexcept {
    WSAPOLLFD pfd{};
    pfd.fd = s;
    pfd.events = events;
    return WSAPoll(&pfd, 1, timeout_ms);
}
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
void ensure_wsa() {}
void close_socket(SocketHandle s) noexcept {
    if (s >= 0) ::close(s);
}
int poll_one(SocketHandle s, short events, int timeout_ms) noexcept {
    pollfd pfd{s, events, 0};
    return ::poll(&pfd, 1, timeout_ms);
}
#endif

// Owns one socket handle.
class Socket {
public:
    Socket() = default;
    explicit Socket(SocketHandle h) noexcept : h_(h) {}
    ~Socket() noexcept { close_socket(h_); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& o) noexcept : h_(std::exchange(o.h_, kInvalidSocket)) {}
    Socket& operator=(Socket&& o) noexcept {
        if (this != &o) {
            close_socket(h_);
            h_ = std::exchange(o.h_, kInvalidSocket);
        }
        return *this;
    }
    [[nodiscard]] SocketHandle get() const noexcept { return h_; }
    [[nodiscard]] bool valid() const noexcept { return h_ != kInvalidSocket; }

private:
    SocketHandle h_{kInvalidSocket};
};

void send_all(SocketHandle s, std::string_view data) noexcept {
    while (!data.empty()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(data.size(), 64U * 1024U));
#ifdef _WIN32
        const int n = ::send(s, data.data(), chunk, 0);
#elif defined(MSG_NOSIGNAL)
        const auto n = ::send(s, data.data(), static_cast<std::size_t>(chunk), MSG_NOSIGNAL);
#else
        const auto n = ::send(s, data.data(), static_cast<std::size_t>(chunk), 0);
#endif
        if (n <= 0) return;
        data.remove_prefix(static_cast<std::size_t>(n));
    }
}

void set_send_timeout(SocketHandle s, std::chrono::milliseconds timeout) noexcept {
#ifdef _WIN32
    const DWORD ms = static_cast<DWORD>(timeout.count());
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
#else
    timeval tv{};
    tv.tv_sec = static_cast<decltype(tv.tv_sec)>(timeout.count() / 1000);
    tv.tv_usec = static_cast<decltype(tv.tv_usec)>((timeout.count() % 1000) * 1000);
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

// ------------------------------------------------------------- responses ---

json::Value error_json(std::string_view message, std::string_view code) {
    json::Object obj;
    obj["error"] = std::string(message);
    obj["code"] = std::string(code);
    return json::Value(std::move(obj));
}

RemoteResponse error_response(int status, std::string_view message, std::string_view code) {
    return RemoteResponse{status, error_json(message, code)};
}

// Error from the manager, classified like upstream (`util::error_code`).
RemoteResponse manager_error(std::string_view message, bool conflict_is_409) {
    const std::string_view code = error_code(message);
    const int status = conflict_is_409 && (code == "duplicate" || code == "conflict") ? 409 : 400;
    return RemoteResponse{status, error_json(message, code)};
}

RemoteResponse ok_response() {
    json::Object obj;
    obj["ok"] = true;
    return RemoteResponse{200, json::Value(std::move(obj))};
}

std::string_view reason_phrase(int status) noexcept {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "Error";
    }
}

std::string serialize_response(const RemoteResponse& r) {
    const std::string body = json::dump_compact(r.body);
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " +
                      std::string(reason_phrase(r.status)) +
                      "\r\nContent-Type: application/json\r\nContent-Length: " +
                      std::to_string(body.size()) +
                      "\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n";
    out += body;
    return out;
}

// ---------------------------------------------------------- POST /downloads ---

std::optional<std::uint64_t> as_integer_u64(const json::Value& v) noexcept {
    if (const auto* u = std::get_if<std::uint64_t>(&v.data)) return *u;
    if (const auto* i = std::get_if<std::int64_t>(&v.data); i && *i >= 0) {
        return static_cast<std::uint64_t>(*i);
    }
    return std::nullopt;
}

std::optional<std::int64_t> as_integer_i64(const json::Value& v) noexcept {
    if (const auto* i = std::get_if<std::int64_t>(&v.data)) return *i;
    if (const auto* u = std::get_if<std::uint64_t>(&v.data);
        u && *u <= static_cast<std::uint64_t>(INT64_MAX)) {
        return static_cast<std::int64_t>(*u);
    }
    return std::nullopt;
}

std::optional<std::string> as_owned_string(const json::Value& v) {
    if (const auto s = v.as_string()) return std::string(*s);
    return std::nullopt;
}

std::optional<HeaderList> parse_headers(const json::Value& v) {
    HeaderList out;
    if (const auto* obj = v.as_object()) {
        for (const auto& [name, value] : *obj) {
            const auto s = value.as_string();
            if (!s) return std::nullopt;
            out.emplace_back(name, std::string(*s));
        }
        return out;
    }
    if (const auto* arr = v.as_array()) {
        for (const auto& pair : *arr) {
            const auto* p = pair.as_array();
            if (!p || p->size() != 2) return std::nullopt;
            const auto name = (*p)[0].as_string();
            const auto value = (*p)[1].as_string();
            if (!name || !value) return std::nullopt;
            out.emplace_back(std::string(*name), std::string(*value));
        }
        return out;
    }
    return std::nullopt;
}

std::optional<DownloadKind> parse_kind(const json::Value& v) {
    if (const auto s = v.as_string()) {
        const std::string k = to_lower_ascii(*s);
        if (k == "auto") return DownloadKind::Auto;
        if (k == "video") return DownloadKind::Video;
        if (k == "audio") return DownloadKind::Audio;
    }
    return std::nullopt;
}

std::optional<ConflictPolicy> parse_conflict(const json::Value& v) {
    if (const auto s = v.as_string()) {
        const std::string k = to_lower_ascii(*s);
        if (k == "rename") return ConflictPolicy::Rename;
        if (k == "overwrite") return ConflictPolicy::Overwrite;
        if (k == "skip") return ConflictPolicy::Skip;
    }
    return std::nullopt;
}

bool valid_mirror(std::string_view mirror) {
    const auto parsed = parse_url(mirror);
    if (!parsed) return false;
    const std::string scheme = to_lower_ascii(parsed->scheme);
    return (scheme == "http" || scheme == "https") && validate_source(mirror).is_ok();
}

constexpr std::string_view kInvalidFields = "invalid download fields";

// Parses the body into a NewDownload, or returns the 400 response to send.
std::variant<NewDownload, RemoteResponse> parse_new_download(std::string_view body) {
    const auto bad = [] { return error_response(400, kInvalidFields, "invalid"); };
    const auto parsed = json::parse(body);
    if (!parsed || !parsed.value->is_object()) return bad();

    NewDownload d;
    bool has_url = false;
    std::vector<std::string> mirrors;
    for (const auto& [key, value] : *parsed.value->as_object()) {
        // Like serde's Option<T>, an explicit null means "absent".
        if (value.is_null() && key != "url") continue;
        if (key == "url") {
            auto s = as_owned_string(value);
            if (!s) return bad();
            d.url = std::move(*s);
            has_url = true;
        } else if (key == "dir") {
            auto s = as_owned_string(value);
            if (!s) return bad();
            if (!is_valid_utf8(*s)) return bad();
            if (!s->empty()) d.dir = path_from_utf8(*s);
        } else if (key == "name" || key == "file_name") {
            auto s = as_owned_string(value);
            if (!s) return bad();
            if (!s->empty()) d.suggested_name = std::move(*s);
        } else if (key == "connections") {
            const auto n = as_integer_u64(value);
            if (!n) return bad();
            if (*n < 1 || *n > 32) {
                return error_response(400, "connections must be 1–32", "invalid");
            }
            d.connections = static_cast<std::uint32_t>(*n);
        } else if (key == "speed_limit") {
            const auto n = as_integer_u64(value);
            if (!n) return bad();
            d.speed_limit = *n;
        } else if (key == "priority") {
            const auto n = as_integer_i64(value);
            if (!n || *n < INT32_MIN || *n > INT32_MAX) return bad();
            d.priority = static_cast<std::int32_t>(*n);
        } else if (key == "checksum") {
            const auto s = value.as_string();
            if (!s) return bad();
            if (!s->empty()) {
                auto c = Checksum::guess(*s);
                if (!c) return error_response(400, "invalid checksum", "invalid");
                d.checksum = std::move(*c);
            }
        } else if (key == "referer") {
            auto s = as_owned_string(value);
            if (!s) return bad();
            d.referer = std::move(*s);
        } else if (key == "user_agent") {
            auto s = as_owned_string(value);
            if (!s) return bad();
            d.user_agent = std::move(*s);
        } else if (key == "headers") {
            auto h = parse_headers(value);
            if (!h) return bad();
            d.headers = std::move(*h);
        } else if (key == "mirrors") {
            const auto* arr = value.as_array();
            if (!arr) return bad();
            for (const auto& m : *arr) {
                const auto s = m.as_string();
                if (!s) return bad();
                mirrors.push_back(trim_ascii(*s));
            }
        } else if (key == "conflict") {
            const auto c = parse_conflict(value);
            if (!c) return bad();
            d.conflict = *c;
        } else if (key == "kind") {
            const auto k = parse_kind(value);
            if (!k) return bad();
            d.kind = *k;
        } else if (key == "start") {
            const auto b = value.as_bool();
            if (!b) return bad();
            d.start = *b;
        } else if (key == "unique") {
            const auto b = value.as_bool();
            if (!b) return bad();
            d.unique = *b;
        } else {
            return bad();  // deny unknown fields, like upstream
        }
    }
    if (!has_url) return bad();
    if (mirrors.size() > 8 || !std::all_of(mirrors.begin(), mirrors.end(), valid_mirror)) {
        return error_response(400, "mirrors must be at most 8 valid http(s) URLs", "invalid");
    }
    d.mirrors = std::move(mirrors);
    return d;
}

// ---------------------------------------------------------------- routing ---

std::optional<std::uint64_t> parse_id(std::string_view s) noexcept {
    std::uint64_t id = 0;
    const auto* end = s.data() + s.size();
    const auto [p, ec] = std::from_chars(s.data(), end, id);
    if (s.empty() || ec != std::errc() || p != end) return std::nullopt;
    return id;
}

std::vector<std::string_view> split_path(std::string_view path) {
    std::vector<std::string_view> parts;
    while (!path.empty() && path.front() == '/') path.remove_prefix(1);
    while (true) {
        const auto slash = path.find('/');
        parts.push_back(path.substr(0, slash));
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return parts;
}

bool query_disables_start(std::string_view query) noexcept {
    while (!query.empty()) {
        const auto amp = query.find('&');
        const auto item = query.substr(0, amp);
        if (item == "start=0" || item == "start=false") return true;
        if (amp == std::string_view::npos) break;
        query.remove_prefix(amp + 1);
    }
    return false;
}

json::Value import_report_json(const ImportReport& rep) {
    json::Array added;
    for (const auto id : rep.added) added.emplace_back(id);
    json::Array skipped;
    for (const auto& [url, reason] : rep.skipped) {
        json::Object o;
        o["url"] = url;
        o["reason"] = reason;
        skipped.emplace_back(std::move(o));
    }
    json::Object obj;
    obj["added"] = std::move(added);
    obj["skipped"] = std::move(skipped);
    return json::Value(std::move(obj));
}

RemoteResponse route_download_item(Manager& manager, std::string_view method,
                                   const std::vector<std::string_view>& parts) {
    const auto id = parts.size() >= 2 ? parse_id(parts[1]) : std::nullopt;
    std::optional<Snapshot> snap;
    if (parts.front() == "downloads" && id) snap = manager.snapshot(*id);
    if (!snap) return error_response(404, "unknown route or download", "invalid");

    if (parts.size() == 3 && method == "POST" && parts[2] == "start") {
        manager.start(*id);
        return ok_response();
    }
    if (parts.size() == 3 && method == "POST" && parts[2] == "pause") {
        manager.pause(*id);
        return ok_response();
    }
    if (parts.size() == 2 && method == "GET") return RemoteResponse{200, snapshot_to_json(*snap)};
    if (parts.size() == 2 && method == "DELETE") {
        manager.remove(*id, false);
        return ok_response();
    }
    return error_response(404, "unknown route", "invalid");
}

RemoteResponse route_authorized(Manager& manager, std::string_view method,
                                std::string_view target, std::string_view body) {
    const auto qpos = target.find('?');
    const std::string_view path = target.substr(0, qpos);
    const std::string_view query =
        qpos == std::string_view::npos ? std::string_view{} : target.substr(qpos + 1);

    if (method == "GET" && path == "/downloads") {
        json::Array arr;
        for (const auto& s : manager.snapshots()) arr.push_back(snapshot_to_json(s));
        return RemoteResponse{200, json::Value(std::move(arr))};
    }
    if (method == "POST" && path == "/downloads") {
        auto parsed = parse_new_download(body);
        if (auto* resp = std::get_if<RemoteResponse>(&parsed)) return std::move(*resp);
        auto added = manager.try_add(std::get<NewDownload>(std::move(parsed)));
        if (!added) return manager_error(added.error(), true);
        json::Object obj;
        obj["id"] = added.value();
        return RemoteResponse{201, json::Value(std::move(obj))};
    }
    if (method == "GET" && path == "/export") {
        auto parsed = json::parse(manager.export_queue());
        if (!parsed) return error_response(500, parsed.error, "error");
        return RemoteResponse{200, std::move(*parsed.value)};
    }
    if (method == "POST" && path == "/import") {
        auto rep = manager.import_queue(body, !query_disables_start(query));
        if (!rep) return manager_error(rep.error(), false);
        return RemoteResponse{200, import_report_json(rep.value())};
    }
    // Read-only: approvals are never accepted over the remote API.
    if (method == "GET" && path == "/modules") {
        return RemoteResponse{200, modules::module_list_to_json(manager.modules())};
    }
    if (method == "GET" && path == "/version") {
        json::Object obj;
        obj["version"] = std::string(kAppVersion);
        return RemoteResponse{200, json::Value(std::move(obj))};
    }
    if (method == "POST" && path == "/start-all") {
        manager.start_all();
        return ok_response();
    }
    if (method == "POST" && path == "/pause-all") {
        manager.pause_all();
        return ok_response();
    }
    return route_download_item(manager, method, split_path(path));
}

// ------------------------------------------------------------ HTTP parsing ---

struct ParsedRequest {
    std::string method;
    std::string target;
    std::string authorization;
    std::string body;
};

struct HeadInfo {
    std::string method;
    std::string target;
    std::string authorization;
    std::size_t content_length{0};
};

std::string_view trim_view(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// Parses "METHOD TARGET HTTP/1.x\r\nName: value\r\n..." (without the final blank line).
std::variant<HeadInfo, std::string> parse_head(std::string_view head) {
    HeadInfo info;
    auto next_line = [&head]() {
        const auto eol = head.find("\r\n");
        const auto line = head.substr(0, eol);
        head.remove_prefix(eol == std::string_view::npos ? head.size() : eol + 2);
        return line;
    };
    {
        std::string_view line = next_line();
        std::vector<std::string_view> tokens;
        while (!line.empty()) {
            const auto start = line.find_first_not_of(" \t");
            if (start == std::string_view::npos) break;
            line.remove_prefix(start);
            const auto end = line.find_first_of(" \t");
            tokens.push_back(line.substr(0, end));
            line.remove_prefix(end == std::string_view::npos ? line.size() : end);
        }
        if (tokens.size() != 3 || (tokens[2] != "HTTP/1.0" && tokens[2] != "HTTP/1.1") ||
            tokens[1].empty() || tokens[1].front() != '/') {
            return std::string("invalid request line");
        }
        info.method = std::string(tokens[0]);
        info.target = std::string(tokens[1]);
    }
    bool has_length = false;
    bool has_auth = false;
    while (!head.empty()) {
        const std::string_view line = next_line();
        if (line.empty()) continue;
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) return std::string("invalid header");
        const std::string name = to_lower_ascii(line.substr(0, colon));
        const std::string_view value = trim_view(line.substr(colon + 1));
        if (name == "content-length") {
            if (has_length) return std::string("duplicate Content-Length");
            has_length = true;
            std::size_t n = 0;
            const auto [p, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (value.empty() || ec != std::errc() || p != value.data() + value.size()) {
                return std::string("invalid Content-Length");
            }
            info.content_length = n;
        } else if (name == "authorization") {
            if (has_auth) return std::string("duplicate Authorization");
            has_auth = true;
            info.authorization = std::string(value);
        } else if (name == "transfer-encoding") {
            return std::string("Transfer-Encoding is not supported");
        }
    }
    return info;
}

enum class ReadOutcome : std::uint8_t { Ok, Timeout, Closed, Stopped };

// Reads more bytes into `buf`, waiting no later than `deadline`.
ReadOutcome read_some(SocketHandle s, std::string& buf,
                      std::chrono::steady_clock::time_point deadline,
                      const std::stop_token& stop) {
    using namespace std::chrono;
    while (true) {
        if (stop.stop_requested()) return ReadOutcome::Stopped;
        const auto left = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
        if (left <= 0) return ReadOutcome::Timeout;
        const int rc = poll_one(s, POLLIN, static_cast<int>(std::min<long long>(left, 200)));
        if (rc < 0) return ReadOutcome::Closed;
        if (rc == 0) continue;
        std::array<char, 8192> chunk{};
        const auto n = ::recv(s, chunk.data(), static_cast<int>(chunk.size()), 0);
        if (n <= 0) return ReadOutcome::Closed;
        buf.append(chunk.data(), static_cast<std::size_t>(n));
        return ReadOutcome::Ok;
    }
}

// Reads one request; on failure returns the error response to send (or nullopt
// to just close, when the server is stopping).
std::variant<ParsedRequest, RemoteResponse, std::monostate> read_request(
    SocketHandle s, std::chrono::milliseconds timeout, const std::stop_token& stop) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const auto timed_out = [] { return error_response(408, "request timed out", "network"); };
    std::string buf;
    std::size_t head_end = std::string::npos;
    while (true) {
        head_end = buf.find("\r\n\r\n");
        if (head_end != std::string::npos) break;
        if (buf.size() > kRemoteMaxHeaderBytes) {
            return error_response(400, "headers too large", "invalid");
        }
        switch (read_some(s, buf, deadline, stop)) {
            case ReadOutcome::Ok: break;
            case ReadOutcome::Timeout: return timed_out();
            case ReadOutcome::Closed: return error_response(400, "incomplete request", "invalid");
            case ReadOutcome::Stopped: return std::monostate{};
        }
    }
    if (head_end + 4 > kRemoteMaxHeaderBytes) {
        return error_response(400, "headers too large", "invalid");
    }
    auto head = parse_head(std::string_view(buf).substr(0, head_end));
    if (auto* err = std::get_if<std::string>(&head)) return error_response(400, *err, "invalid");
    auto& info = std::get<HeadInfo>(head);
    if (info.content_length > kRemoteMaxBodyBytes) {
        return error_response(413, "request body too large", "invalid");
    }
    const std::size_t body_start = head_end + 4;
    while (buf.size() < body_start + info.content_length) {
        switch (read_some(s, buf, deadline, stop)) {
            case ReadOutcome::Ok: break;
            case ReadOutcome::Timeout: return timed_out();
            case ReadOutcome::Closed:
                return error_response(400, "incomplete request body", "invalid");
            case ReadOutcome::Stopped: return std::monostate{};
        }
    }
    return ParsedRequest{std::move(info.method), std::move(info.target),
                         std::move(info.authorization),
                         buf.substr(body_start, info.content_length)};
}

// ------------------------------------------------------------- bind addr ---

struct BindAddr {
    std::string host;
    std::string port;
};

std::optional<BindAddr> split_bind(std::string_view bind) {
    std::string_view host;
    std::string_view port;
    if (!bind.empty() && bind.front() == '[') {
        const auto close = bind.find(']');
        if (close == std::string_view::npos || close + 1 >= bind.size() || bind[close + 1] != ':') {
            return std::nullopt;
        }
        host = bind.substr(1, close - 1);
        port = bind.substr(close + 2);
    } else {
        const auto colon = bind.rfind(':');
        if (colon == std::string_view::npos || bind.find(':') != colon) return std::nullopt;
        host = bind.substr(0, colon);
        port = bind.substr(colon + 1);
    }
    std::uint32_t p = 0;
    const auto [ptr, ec] = std::from_chars(port.data(), port.data() + port.size(), p);
    if (host.empty() || port.empty() || ec != std::errc() || ptr != port.data() + port.size() ||
        p > 65535) {
        return std::nullopt;
    }
    return BindAddr{std::string(host), std::string(port)};
}

std::string format_sockaddr(const sockaddr_storage& ss) {
    std::array<char, INET6_ADDRSTRLEN> text{};
    if (ss.ss_family == AF_INET6) {
        const auto& a6 = reinterpret_cast<const sockaddr_in6&>(ss);
        inet_ntop(AF_INET6, &a6.sin6_addr, text.data(), text.size());
        return "[" + std::string(text.data()) + "]:" + std::to_string(ntohs(a6.sin6_port));
    }
    const auto& a4 = reinterpret_cast<const sockaddr_in&>(ss);
    inet_ntop(AF_INET, &a4.sin_addr, text.data(), text.size());
    return std::string(text.data()) + ":" + std::to_string(ntohs(a4.sin_port));
}

}  // namespace

// ------------------------------------------------------------- public API ---

Result<std::string> generate_remote_token() {
    std::array<unsigned char, 32> bytes{};
#ifdef _WIN32
    const NTSTATUS status = BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) return Result<std::string>::err("system token generation failed");
#else
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return Result<std::string>::err("system token generation failed");
    std::size_t got = 0;
    while (got < bytes.size()) {
        const auto n = ::read(fd, bytes.data() + got, bytes.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (got != bytes.size()) return Result<std::string>::err("system token generation failed");
#endif
    static constexpr std::string_view kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const unsigned char b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return Result<std::string>::ok(std::move(out));
}

RemoteResponse route_remote_request(Manager& manager, std::string_view expected_token,
                                    std::string_view method, std::string_view target,
                                    std::string_view authorization, std::string_view body) {
    const std::string expected = "Bearer " + std::string(expected_token);
    if (expected_token.empty() || !constant_time_equal(authorization, expected)) {
        return error_response(401, "authentication required", "auth");
    }
    return route_authorized(manager, method, target, body);
}

struct RemoteServer::Impl {
    Manager* manager{nullptr};
    std::string token;
    std::chrono::milliseconds read_timeout{kRemoteReadTimeout};
    Socket listener;
    std::string address;

    struct Connection {
        std::shared_ptr<std::atomic<bool>> done{std::make_shared<std::atomic<bool>>(false)};
        std::jthread worker;
    };
    std::list<Connection> connections;  // touched only by the accept thread and stop()
    std::jthread accept_thread;

    void handle(SocketHandle raw, const std::stop_token& stop) const {
        const Socket client(raw);
        set_send_timeout(client.get(), kRemoteReadTimeout);
        auto request = read_request(client.get(), read_timeout, stop);
        if (std::holds_alternative<std::monostate>(request)) return;
        RemoteResponse response;
        if (auto* err = std::get_if<RemoteResponse>(&request)) {
            response = std::move(*err);
        } else {
            const auto& req = std::get<ParsedRequest>(request);
            response = route_remote_request(*manager, token, req.method, req.target,
                                            req.authorization, req.body);
        }
        send_all(client.get(), serialize_response(response));
#ifdef _WIN32
        ::shutdown(client.get(), SD_SEND);
#else
        ::shutdown(client.get(), SHUT_WR);
#endif
    }

    void reap() {
        connections.remove_if([](const Connection& c) { return c.done->load(); });
    }

    void accept_loop(const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            reap();
            const int rc = poll_one(listener.get(), POLLIN, 200);
            if (rc <= 0) continue;
            const SocketHandle cs = ::accept(listener.get(), nullptr, nullptr);
            if (cs == kInvalidSocket) continue;
            if (connections.size() >= kRemoteMaxConnections) {
                close_socket(cs);  // like upstream: drop when saturated
                continue;
            }
            Connection& c = connections.emplace_back();
            auto done = c.done;
            c.worker = std::jthread([this, cs, done](std::stop_token st) {
                handle(cs, st);
                done->store(true);
            });
        }
    }
};

RemoteServer::~RemoteServer() noexcept {
    stop();
}

Result<std::unique_ptr<RemoteServer>> RemoteServer::start(
    Manager& manager, const RemoteSettings& settings, std::chrono::milliseconds read_timeout) {
    using R = Result<std::unique_ptr<RemoteServer>>;
    if (auto err = settings.validate()) return R::err(*err);
    if (!settings.enabled) return R::err("remote control is disabled");
    const auto bind = split_bind(settings.bind);
    if (!bind) return R::err("invalid remote bind: must be an IP address and port");

    ensure_wsa();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST | AI_NUMERICSERV;
    addrinfo* res = nullptr;
    if (::getaddrinfo(bind->host.c_str(), bind->port.c_str(), &hints, &res) != 0 || !res) {
        return R::err("invalid remote bind: must be an IP address and port");
    }
    Socket sock(::socket(res->ai_family, res->ai_socktype, res->ai_protocol));
    if (!sock.valid()) {
        ::freeaddrinfo(res);
        return R::err("remote bind: socket creation failed");
    }
#ifdef _WIN32
    const BOOL excl = TRUE;
    ::setsockopt(sock.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&excl), sizeof(excl));
#else
    const int reuse = 1;
    ::setsockopt(sock.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
    const bool bound = ::bind(sock.get(), res->ai_addr, static_cast<int>(res->ai_addrlen)) == 0;
    ::freeaddrinfo(res);
    if (!bound || ::listen(sock.get(), 64) != 0) {
        return R::err("remote bind: cannot listen on " + settings.bind);
    }
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (::getsockname(sock.get(), reinterpret_cast<sockaddr*>(&ss), &len) != 0) {
        return R::err("remote bind: getsockname failed");
    }

    std::unique_ptr<RemoteServer> server(new RemoteServer());
    server->impl_ = std::make_unique<Impl>();
    Impl& impl = *server->impl_;
    impl.manager = &manager;
    impl.token = settings.token;
    impl.read_timeout = read_timeout;
    impl.listener = std::move(sock);
    impl.address = format_sockaddr(ss);
    impl.accept_thread = std::jthread([&impl](std::stop_token st) { impl.accept_loop(st); });
    return R::ok(std::move(server));
}

std::string RemoteServer::address() const {
    return impl_ ? impl_->address : std::string{};
}

void RemoteServer::stop() noexcept {
    if (!impl_) return;
    impl_->accept_thread.request_stop();
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
    impl_->connections.clear();  // jthread dtors request stop and join
    impl_->listener = Socket{};
}

}  // namespace dlcore
