#pragma once
// Opt-in, token-authenticated HTTP control of a Manager's queue (parity with
// upstream Downloader core/src/remote.rs). No settings or automation routes.
//
// Routes (all JSON; every request needs "Authorization: Bearer <token>"):
//   GET    /version                 -> {"version": "..."}
//   GET    /downloads               -> [snapshot...]
//   GET    /downloads/{id}          -> snapshot | 404
//   POST   /downloads               -> body NewDownload fields -> {"id": N} (201)
//   POST   /downloads/{id}/start    -> {"ok": true}
//   POST   /downloads/{id}/pause    -> {"ok": true}
//   DELETE /downloads/{id}          -> {"ok": true}
//   POST   /start-all, /pause-all   -> {"ok": true}
//   GET    /export                  -> queue JSON
//   POST   /import?start=0|1        -> {"added": [...], "skipped": [{"url","reason"}]}
//   GET    /modules                 -> module listing (read-only; approvals never accepted)
// Errors: {"error": "<message>", "code": "<class>"} with 400/401/404/408/409/413.
// POST /downloads fields: url (required), dir, name (alias file_name),
// connections 1-32, speed_limit, priority, checksum, referer, headers
// ({"N":"v"} or [["N","v"]]), user_agent, mirrors (<=8 http(s)), conflict
// rename|overwrite|skip, kind auto|video|audio, start (default true), unique.
// Unknown fields are rejected (400). /import starts imports unless start=0|false.

#include "dlcore/json.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/util.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace dlcore {

class Manager;
struct Snapshot;

inline constexpr std::string_view kDefaultRemoteEndpoint = "http://127.0.0.1:8765";
inline constexpr std::size_t kRemoteMaxBodyBytes = 4U * 1024U * 1024U;
inline constexpr std::size_t kRemoteMaxHeaderBytes = 16U * 1024U;
inline constexpr std::chrono::milliseconds kRemoteReadTimeout{5000};
inline constexpr std::size_t kRemoteMaxConnections = 32;

// 256-bit random token, lowercase hex (64 chars). Uses BCryptGenRandom / /dev/urandom.
[[nodiscard]] Result<std::string> generate_remote_token();

// Snapshot -> JSON object used by GET /downloads and dlxctl list/status.
[[nodiscard]] json::Value snapshot_to_json(const Snapshot& s);

// Pure request router, testable without sockets. `authorization` is the raw
// Authorization header value (may be empty). Returns {http_status, body}.
struct RemoteResponse {
    int status{200};
    json::Value body;
};
[[nodiscard]] RemoteResponse route_remote_request(
    Manager& manager, std::string_view expected_token,
    std::string_view method, std::string_view target,
    std::string_view authorization, std::string_view body);

class RemoteServer {
public:
    RemoteServer(const RemoteServer&) = delete;
    RemoteServer& operator=(const RemoteServer&) = delete;
    ~RemoteServer() noexcept;

    // Validates settings (token 16..512 visible ASCII, bind host:port), binds,
    // and serves on a background thread. Port 0 picks a free port. Fails when
    // settings.enabled is false. A request whose head/body is not fully read
    // within `read_timeout` gets 408; bodies over kRemoteMaxBodyBytes get 413.
    // `manager` must outlive the server.
    [[nodiscard]] static Result<std::unique_ptr<RemoteServer>> start(
        Manager& manager, const RemoteSettings& settings,
        std::chrono::milliseconds read_timeout = kRemoteReadTimeout);

    // Actual bound address, e.g. "127.0.0.1:8765".
    [[nodiscard]] std::string address() const;
    void stop() noexcept;

private:
    RemoteServer() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dlcore
