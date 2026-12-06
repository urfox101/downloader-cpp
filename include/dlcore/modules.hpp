#pragma once

// External modules (docs/modules.md): `<state dir>/modules/<id>/module.json`.
//
// A *resolver* turns a link into the real download link; a *hook* is told when a
// download completes or fails. Modules are off by default and each one runs only
// while its exact module.json bytes match the SHA-256 approved in settings.json.
// Programs start from an argument list (never a shell) with a clean environment,
// a timeout and bounded output; see process contract in docs/modules.md.

#include "dlcore/http_client.hpp"
#include "dlcore/json.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dlcore::modules {

inline constexpr std::size_t kMaxManifestBytes = 64U * 1024U;
inline constexpr std::uint64_t kDefaultTimeoutMs = 10'000;
inline constexpr std::uint64_t kMaxTimeoutMs = 60'000;
inline constexpr std::size_t kMaxStdout = 64U * 1024U;
inline constexpr std::size_t kMaxConcurrentProcesses = 4;
inline constexpr std::size_t kMaxModules = 64;
inline constexpr std::size_t kMaxPendingHooks = 32;
inline constexpr std::size_t kMaxResolverMirrors = 16;
// dlx waits at most a hook's timeout plus this grace period for it to exit.
inline constexpr std::chrono::milliseconds kKillGrace{5000};

inline constexpr std::string_view kChangedProblem =
    "module.json changed since it was approved; approve it again";

// ---------------------------------------------------------------------------
// Manifest

struct Manifest {
    std::uint64_t schema{1};
    std::string id;
    std::string name;
    std::string version;
    std::vector<std::string> kinds;    // "resolver", "hook"
    std::vector<std::string> schemes;  // match.schemes
    std::vector<std::string> hosts;    // match.hosts
    std::vector<std::string> command;
    std::optional<std::uint64_t> timeout_ms;
    std::vector<std::string> events;   // "completed", "failed"
};

// A manifest that passed every check, with its program resolved to a canonical path.
struct CheckedModule {
    Manifest manifest;
    std::filesystem::path program;
    std::filesystem::path dir;
    std::string sha256;

    [[nodiscard]] std::chrono::milliseconds timeout() const noexcept;
    [[nodiscard]] bool has_kind(std::string_view kind) const noexcept;
    [[nodiscard]] bool subscribes(std::string_view event) const noexcept;
    // Whether a resolver claims this URL (scheme and host pattern both match).
    [[nodiscard]] bool claims(const ParsedUrl& url) const;
};

[[nodiscard]] bool valid_id(std::string_view id) noexcept;
[[nodiscard]] bool valid_sha256(std::string_view hash) noexcept;
// `example.com` matches exactly; `*.example.org` matches subdomains, not the apex.
[[nodiscard]] bool host_matches(std::string_view pattern, std::string_view host) noexcept;
[[nodiscard]] std::string sha256_hex(std::string_view bytes);

// Read `<module dir>/module.json` (size-capped) and return its bytes.
[[nodiscard]] Result<std::string> read_manifest(const std::filesystem::path& module_dir);
// Parse and validate manifest bytes found in `module_dir` (whose name must equal the id).
[[nodiscard]] Result<CheckedModule> check_manifest(
    const std::filesystem::path& module_dir, std::string_view bytes);

// What a user approves: the manifest's hash and the program it will start.
struct ManifestSummary {
    std::string id;
    std::string name;
    std::string version;
    std::vector<std::string> kinds;
    std::vector<std::string> command;  // exactly as written in module.json
    std::filesystem::path program;     // canonical path of command[0]
    std::string sha256;
};

// Validate `<modules_dir>/<id>/module.json`; errors start with "module <id>: ".
[[nodiscard]] Result<ManifestSummary> inspect_manifest(
    const std::filesystem::path& modules_dir, std::string_view id);
[[nodiscard]] json::Value summary_to_json(const ManifestSummary& s);

// `<state dir>/modules`; modules_dir() uses default_state_dir().
[[nodiscard]] std::filesystem::path modules_dir_for(const std::filesystem::path& state_dir);
[[nodiscard]] std::filesystem::path modules_dir();

// ---------------------------------------------------------------------------
// Listing and approval management (used by Manager, dlxctl, GET /modules, GUI)

struct ModuleInfo {
    std::string id;
    std::string name;
    std::string version;
    bool builtin{false};
    std::vector<std::string> kinds;  // "protocol" for built-ins
    std::string sha256;              // of module.json; empty when unreadable or built-in
    bool approved{false};            // stored approval matches the current bytes
    bool enabled{false};             // the global modules switch
    bool runnable{false};            // enabled && approved && valid
    std::optional<std::string> problem;
};

// Built-in protocol modules first, then external folders (by name, at most 64).
// Never fails: problems are reported in ModuleInfo::problem.
[[nodiscard]] std::vector<ModuleInfo> list_modules(
    const ModuleSettings& settings, const std::filesystem::path& modules_dir);
// JSON keys follow upstream: id, name, version, builtin, kinds, approved, error,
// manifest_sha256, plus enabled and runnable.
[[nodiscard]] json::Value module_info_to_json(const ModuleInfo& info);
[[nodiscard]] json::Value module_list_to_json(const std::vector<ModuleInfo>& list);

// Approve the module's current module.json in `settings` (nothing is saved). With
// `expected_sha256`, the approval is refused unless it equals the current hash.
[[nodiscard]] Result<ManifestSummary> approve(
    ModuleSettings& settings,
    const std::filesystem::path& modules_dir,
    std::string_view id,
    std::optional<std::string_view> expected_sha256 = std::nullopt);
// Drop the approval; returns whether there was one. Invalid ids are refused.
[[nodiscard]] Result<bool> revoke(ModuleSettings& settings, std::string_view id);
void set_enabled(ModuleSettings& settings, bool enabled) noexcept;

// Load/modify/save helpers on a settings.json file, for offline tools (dlxctl).
[[nodiscard]] Result<ManifestSummary> approve_in_file(
    const std::filesystem::path& settings_json,
    const std::filesystem::path& modules_dir,
    std::string_view id,
    std::optional<std::string_view> expected_sha256 = std::nullopt);
[[nodiscard]] Result<bool> revoke_in_file(
    const std::filesystem::path& settings_json, std::string_view id);
[[nodiscard]] Result<void> set_enabled_in_file(
    const std::filesystem::path& settings_json, bool enabled);

// ---------------------------------------------------------------------------
// Running modules

// Whether a built-in protocol (FTP, magnet, .torrent, .metalink/.meta4, .m3u8,
// RTSP/MMS, website-video mode) takes this link, so no resolver is asked.
[[nodiscard]] bool builtin_protocol_handles(std::string_view url, DownloadKind kind);
// A resolver output URL must be plain http(s) without credentials that the HTTP
// engine (not a built-in protocol) takes.
[[nodiscard]] Result<void> check_output_url(std::string_view url);
// Module-provided text shown to users: single line, at most 300 characters, trimmed.
[[nodiscard]] std::string clean_text(std::string_view text);

// The only place module processes start. Returns the first stdout line (at most
// 64 KiB, without newline), or nullopt when `stop` fired first. The process is
// killed before this returns. Re-checks the module.json hash before starting.
[[nodiscard]] Result<std::optional<std::string>> call_module(
    const CheckedModule& module, std::string_view request, std::stop_token stop);
// Deliver one hook event: stdout is drained and discarded; the process is killed
// when it outlives its timeout or `stop` fires.
[[nodiscard]] Result<void> deliver_event(
    const CheckedModule& module, std::string_view request, std::stop_token stop);

struct HookEvent {
    std::string event;  // "completed" or "failed"
    std::uint64_t id{0};
    std::string url;
    std::filesystem::path path;
    std::optional<std::uint64_t> size;
    std::optional<std::string> error;

    [[nodiscard]] std::string to_line() const;
    // The event for a finished run; nullopt when it was paused or cancelled.
    [[nodiscard]] static std::optional<HookEvent> completed(const Task& task);
    [[nodiscard]] static std::optional<HookEvent> failed(const Task& task, std::string error);
};

// Loaded modules. Immutable after load: share it and rebuild it to reload.
class Registry final {
public:
    Registry() = default;
    [[nodiscard]] static std::shared_ptr<const Registry> load(
        const ModuleSettings& settings, const std::filesystem::path& modules_dir);

    [[nodiscard]] const std::vector<ModuleInfo>& list() const noexcept { return infos_; }
    [[nodiscard]] const std::vector<CheckedModule>& runnable() const noexcept { return runnable_; }

    // Let a matching resolver rewrite the task before it downloads. A no-op when a
    // built-in protocol takes the link or no enabled, approved resolver claims it.
    // Returns ok without changes when `stop` fires. Errors read "module <id>: ...".
    // Does NOT clear earlier results: the engine does that at the start of every run.
    [[nodiscard]] Result<void> prepare(Task& task, std::mutex& task_mu, std::stop_token stop) const;

    [[nodiscard]] std::vector<const CheckedModule*> hook_targets(std::string_view event) const;
    // Deliver to every subscribed hook concurrently and wait for all (bounded by each
    // module's timeout plus kKillGrace). Failures are ignored. Used by dlx.
    void notify_wait(const HookEvent& event, std::stop_token stop) const;

private:
    std::vector<ModuleInfo> infos_;
    std::vector<CheckedModule> runnable_;
};

// Background hook delivery for long-running hosts (Manager). Bounded: at most
// kMaxPendingHooks deliveries waiting or running; later events are dropped.
// The destructor kills running hook processes and joins the workers.
class HookDispatcher final {
public:
    HookDispatcher() = default;
    ~HookDispatcher();
    HookDispatcher(const HookDispatcher&) = delete;
    HookDispatcher& operator=(const HookDispatcher&) = delete;

    // Queue `event` for each subscribed hook of `registry`. Returns how many were queued.
    std::size_t notify(const Registry& registry, const HookEvent& event);
    // Stop accepting events, kill running deliveries and join the workers.
    void shutdown();

private:
    struct Job {
        CheckedModule module;
        std::string line;
    };
    void worker_loop(std::stop_token st);

    std::mutex mu_;
    std::condition_variable_any cv_;
    std::deque<Job> queue_;
    std::size_t running_{0};
    bool closed_{false};
    std::vector<std::jthread> workers_;
};

}  // namespace dlcore::modules
