#pragma once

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
    [[nodiscard]] bool sleep_cancellable(Duration wait, std::stop_token stop);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::uint64_t rate_{0};
    double tokens_{0.0};
    Clock::time_point last_refill_{Clock::now()};
};

}  // namespace dlcore
