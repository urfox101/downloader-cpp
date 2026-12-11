#pragma once

#include "dlcore/json.hpp"
#include "dlcore/util.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dlcore {

inline constexpr std::string_view kAppVersion = "0.12.1-cpp";
inline constexpr std::string_view kNativeHostName = "io.github.stevenke1981.downloader";
inline constexpr std::string_view kExtensionId = "dikofgcelgoincfekonbdlmodjehgaah";

struct IpcEndpoint {
    std::uint16_t port{0};
    std::string token;
};

struct IpcAddItem {
    std::string url;
    std::optional<std::string> referrer;
    std::optional<std::string> filename;
    std::optional<std::string> checksum;
    std::optional<std::string> cookie;
    std::vector<std::string> checksum_urls;
};

struct IpcCommand {
    std::string cmd;  // "ping", "show", "add"
    std::vector<IpcAddItem> downloads;
};

class IpcServer {
public:
    using Handler = std::function<void(const IpcCommand&)>;

    IpcServer(std::filesystem::path state_dir, Handler handler);
    ~IpcServer() noexcept;

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    [[nodiscard]] Result<IpcEndpoint> start();
    void stop();

private:
    std::filesystem::path state_dir_;
    Handler handler_;
    IpcEndpoint endpoint_;
    std::intptr_t listen_sock_{-1};
    std::jthread thread_;
};

[[nodiscard]] Result<IpcEndpoint> read_ipc_endpoint(const std::filesystem::path& state_dir);
[[nodiscard]] Result<json::Value> send_ipc_request(
    const IpcEndpoint& ep, const json::Value& request_with_cmd);

namespace browser {

enum class BrowserKind : std::uint8_t {
    Chrome = 0,
    Brave = 1,
    Edge = 2,
    Chromium = 3,
};

struct RegistrationStatus {
    bool registered{false};
    std::filesystem::path manifest_path;
    std::string host_path;
    std::string detail;
};

[[nodiscard]] Result<std::vector<std::filesystem::path>> register_native_host(
    const std::filesystem::path& state_dir,
    const std::filesystem::path& host_exe_path);

[[nodiscard]] Result<void> unregister_native_host(const std::filesystem::path& state_dir);

[[nodiscard]] RegistrationStatus check_registration(
    const std::filesystem::path& state_dir, BrowserKind kind);

}  // namespace browser

}  // namespace dlcore
