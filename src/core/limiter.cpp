#include "dlcore/limiter.hpp"

#include <algorithm>

namespace dlcore {

RateLimiter::RateLimiter(std::uint64_t bytes_per_sec) noexcept
    : rate_(bytes_per_sec), tokens_(0.0), last_refill_(Clock::now()) {}

std::uint64_t RateLimiter::rate() const noexcept {
    std::lock_guard lock(mutex_);
    return rate_;
}

void RateLimiter::set_rate(std::uint64_t bytes_per_sec) {
    {
        std::lock_guard lock(mutex_);
        rate_ = bytes_per_sec;
        tokens_ = 0.0;
        last_refill_ = Clock::now();
    }
    cv_.notify_all();
}

RateLimiter::Duration RateLimiter::reserve(std::uint64_t bytes) {
    std::lock_guard lock(mutex_);
    if (rate_ == 0 || bytes == 0) {
        return Duration::zero();
    }
    const auto now = Clock::now();
    const double elapsed_sec =
        std::chrono::duration<double>(now - last_refill_).count();
    last_refill_ = now;
    const double rate_d = static_cast<double>(rate_);
    const double burst = std::max(rate_d / 8.0, 16384.0);
    tokens_ = std::min(burst, tokens_ + elapsed_sec * rate_d);
    tokens_ -= static_cast<double>(bytes);
    if (tokens_ >= 0.0) {
        return Duration::zero();
    }
    const double wait_sec = (-tokens_) / rate_d;
    return std::chrono::duration_cast<Duration>(std::chrono::duration<double>(wait_sec));
}

bool RateLimiter::sleep_cancellable(Duration wait, std::stop_token stop) {
    if (wait <= Duration::zero()) {
        return !stop.stop_requested();
    }
    std::unique_lock lock(mutex_);
    const bool stopped = cv_.wait_for(lock, stop, wait, [&] {
        return stop.stop_requested();
    });
    return !stopped;
}

bool RateLimiter::acquire(std::uint64_t bytes, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const auto wait = reserve(bytes);
    return sleep_cancellable(wait, stop);
}

bool RateLimiter::acquire_dual(
    RateLimiter& local,
    RateLimiter& global,
    std::uint64_t bytes,
    std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const auto w1 = local.reserve(bytes);
    const auto w2 = global.reserve(bytes);
    const auto wait = std::max(w1, w2);
    if (wait <= Duration::zero()) return true;
    return local.sleep_cancellable(wait, stop);
}

}  // namespace dlcore
