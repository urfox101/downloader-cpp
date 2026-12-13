#pragma once

#include "dlcore/http_client.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/segments.hpp"
#include "dlcore/task.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

namespace dlcore {

enum class Outcome : std::uint8_t {
    Completed = 0,
    Paused = 1,
    Failed = 2,
};

struct EngineCtx {
    std::shared_ptr<IHttpClient> http;
    std::shared_ptr<RateLimiter> global_limiter;
    std::shared_ptr<RateLimiter> task_limiter;
    std::uint32_t retries{5};
    bool auto_verify{true};
    std::string proxy;
    std::stop_token stop;
    // Approved resolver modules, asked after the built-in site resolvers (null: none).
    std::shared_ptr<const modules::Registry> modules;
    // Called on the downloading thread with a line worth showing at once, such as an X
    // variant that failed and the next one tried (also in the task's log). May be empty.
    std::function<void(const std::string&)> on_notice;
};

[[nodiscard]] Result<ProbeResult> probe_url(
    IHttpClient& http, const Source& src, const std::string& proxy, std::stop_token stop);

[[nodiscard]] Outcome download_task(
    Task& task, std::mutex& task_mu, const EngineCtx& ctx);

[[nodiscard]] Verification verify_downloaded_file(
    Task& task,
    std::mutex& task_mu,
    IHttpClient& http,
    bool auto_verify,
    const std::string& proxy,
    std::stop_token stop);

}  // namespace dlcore
