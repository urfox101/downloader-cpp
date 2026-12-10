#pragma once

#include "dlcore/engine.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dlcore {

struct NewDownload {
    std::string url;
    DownloadKind kind{DownloadKind::Auto};
    std::optional<std::filesystem::path> dir;
    std::optional<std::string> suggested_name;
    std::optional<std::uint32_t> connections;
    std::optional<std::uint64_t> speed_limit;
    std::optional<Checksum> checksum;
    std::int32_t priority{0};
    std::optional<std::string> referer;
    std::optional<std::string> cookie;
    std::optional<std::string> authorization;
    HeaderList headers;
    std::optional<std::string> user_agent;
    std::vector<std::string> mirrors;
    std::vector<std::string> checksum_urls;
    std::optional<ConflictPolicy> conflict;
    bool start{true};
    bool unique{false};
};

struct Snapshot {
    std::uint64_t id{0};
    std::string url;
    std::string name;
    std::filesystem::path path;
    std::optional<std::uint64_t> total;
    std::uint64_t downloaded{0};
    double speed{0.0};
    std::optional<std::uint64_t> eta;
    Status status{Status::Queued};
    Category category{Category::Other};
    std::optional<std::string> error;
    std::vector<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>> segments;
    std::uint32_t connections{8};
    std::uint32_t active_connections{0};
    std::uint64_t speed_limit{0};
    std::int32_t priority{0};
    bool resumable{false};
    std::optional<Verification> verification;
    float verify_progress{0.0f};
    DownloadKind kind{DownloadKind::Auto};
    std::vector<std::string> log;
};

struct ImportReport {
    std::vector<std::uint64_t> added;
    std::vector<std::pair<std::string, std::string>> skipped;
};

class Manager final {
public:
    explicit Manager(
        std::filesystem::path state_dir,
        std::shared_ptr<IHttpClient> http = nullptr);
    ~Manager() noexcept;

    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    void set_on_change(std::function<void()> cb);

    [[nodiscard]] Settings settings() const;
    // Module approvals are never taken from `s` (only `s.modules.enabled` is): they change
    // only through approve_module / revoke_module. A revocation or disable made in
    // settings.json by another tool (dlxctl) since the last save always wins.
    [[nodiscard]] std::optional<std::string> set_settings(Settings s);

    // External modules in <state dir>/modules (rescanned on every call), built-ins first.
    // Usable for GET /modules, "dlxctl modules list" and the GUI Modules tab.
    [[nodiscard]] std::vector<modules::ModuleInfo> modules();
    [[nodiscard]] std::filesystem::path modules_dir() const;
    // Trust the module's current module.json (optionally only if it has `expected_sha256`).
    [[nodiscard]] Result<modules::ManifestSummary> approve_module(
        std::string_view id, std::optional<std::string_view> expected_sha256 = std::nullopt);
    [[nodiscard]] Result<void> revoke_module(std::string_view id);
    [[nodiscard]] Result<void> set_modules_enabled(bool enabled);

    [[nodiscard]] Result<std::uint64_t> try_add(NewDownload d);
    void start(std::uint64_t id);
    void pause(std::uint64_t id);
    void start_all();
    void pause_all();
    void remove(std::uint64_t id, bool delete_file);
    std::size_t clear_completed();

    void set_priority(std::uint64_t id, std::int32_t priority);
    void set_speed_limit(std::uint64_t id, std::uint64_t bps);
    void set_connections(std::uint64_t id, std::uint32_t count);

    [[nodiscard]] std::vector<Snapshot> snapshots() const;
    [[nodiscard]] std::optional<Snapshot> snapshot(std::uint64_t id) const;

    [[nodiscard]] std::string export_queue() const;
    [[nodiscard]] Result<ImportReport> import_queue(std::string_view json_text, bool start);

    void save_now();
    void shutdown();

private:
    struct Entry {
        std::shared_ptr<Task> task;
        std::shared_ptr<std::mutex> task_mu;
        std::shared_ptr<RateLimiter> limiter;
        std::stop_source cancel;
        std::jthread worker;
        std::shared_ptr<std::atomic<bool>> finished{std::make_shared<std::atomic<bool>>(true)};
        double speed{0.0};
        std::uint64_t last_bytes{0};
        // Snapshot::path for the (dir, display name) it was built from: building a
        // std::filesystem::path costs more than the rest of a snapshot together.
        // Guarded by entries_mu_ (snapshots run under it).
        struct PathCache {
            std::filesystem::path::string_type dir;
            std::string name;
            std::filesystem::path path;
        } path_cache;
    };

    // URLs of the unfinished tasks, so a bulk import checks duplicates in O(1).
    struct UrlIndex {
        std::unordered_set<std::string> urls;
        std::size_t entry_count{static_cast<std::size_t>(-1)};
    };

    // Validates and queues one download without saving, dispatching or notifying.
    [[nodiscard]] Result<std::uint64_t> add_entry(NewDownload d, const Settings& cfg, UrlIndex* index);
    [[nodiscard]] bool has_unfinished_url_locked(const std::string& url) const;

    void load_tasks();
    void tick_loop(std::stop_token st);
    void tick(double dt);
    void dispatch();
    void notify_change();
    [[nodiscard]] ModuleSettings synced_modules(std::optional<bool> enabled) const;
    [[nodiscard]] std::optional<std::string> apply_settings(Settings s);
    void reload_modules();
    [[nodiscard]] std::shared_ptr<const modules::Registry> module_registry() const;

    std::filesystem::path state_dir_;
    std::shared_ptr<IHttpClient> http_;
    mutable std::mutex entries_mu_;
    mutable std::mutex settings_mu_;
    mutable std::mutex save_mu_;
    mutable std::mutex cb_mu_;
    std::vector<std::unique_ptr<Entry>> entries_;
    Settings settings_;
    std::shared_ptr<RateLimiter> global_limiter_;
    std::atomic<std::uint64_t> next_id_{1};
    std::atomic<bool> shut_down_{false};
    std::string last_saved_bytes_;
    std::function<void()> on_change_;
    mutable std::mutex modules_mu_;
    std::shared_ptr<const modules::Registry> modules_;
    modules::HookDispatcher hooks_;
    std::jthread ticker_;
};

[[nodiscard]] std::optional<HeaderList> headers_from_json(const json::Value& value);
[[nodiscard]] json::Value task_to_json(const Task& t, bool for_export = false);
// Appends exactly json::dump_compact(task_to_json(t, false)), without building a tree.
void append_task_state_json(std::string& out, const Task& t);
[[nodiscard]] Task task_from_json(const json::Value& v);
[[nodiscard]] json::Value snapshot_to_json(const Snapshot& s);

}  // namespace dlcore
