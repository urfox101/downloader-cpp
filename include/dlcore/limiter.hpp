#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stop_token>

namespace dlcore {

class RateLimiter {
public:
    using Clock = std::chrono::steady_clock;
    using Duration = std::chrono::nanoseconds;

    explicit RateLimiter(std::uint64_t bytes_per_sec = 0) noexcept;
    RateLimiter(const RateLimiter&) = delete;
    RateLimiter& operator=(const RateLimiter&) = delete;

    [[nodiscard]] std::uint64_t rate() const noexcept;
    void set_rate(std::uint64_t bytes_per_sec);

    [[nodiscard]] Duration reserve(std::uint64_t bytes);
    [[nodiscard]] bool acquire(std::uint64_t bytes, std::stop_token stop = {});
    [[nodiscard]] static bool acquire_dual(
        RateLimiter& local,
        RateLimiter& global,
        std::uint64_t bytes,
        std::stop_token stop = {});

private:
    enum class Wake { Elapsed, RateChanged, Stopped };
    // Sleeps up to `wait`. Returns early with RateChanged once the generation of this
    // limiter differs from `gen` or that of `other` from `other_gen` (a set_rate() since
    // the caller's reserve()), and with Stopped when `stop` is requested.
    [[nodiscard]] Wake sleep_cancellable(Duration wait, std::stop_token stop, std::uint64_t gen,
                                         const RateLimiter* other = nullptr,
                                         std::uint64_t other_gen = 0);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::uint64_t rate_{0};
    double tokens_{0.0};
    Clock::time_point last_refill_{Clock::now()};
    // Bumped by set_rate(); a sleeper whose generation changed stops waiting.
    std::atomic<std::uint64_t> generation_{0};
};

}  // namespace dlcore
