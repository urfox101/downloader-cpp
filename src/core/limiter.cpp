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
        // Under mutex_, so a sleeper cannot check its predicate between this and the
        // notification and miss both. The debt it is sleeping off was just cleared.
        generation_.fetch_add(1, std::memory_order_acq_rel);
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
    // Converting a double beyond the range of nanoseconds (about 292 years) is undefined
    // behaviour, and on x86-64 it produced a negative wait: saturate instead.
    constexpr double kMaxWaitSec = 9.0e9;
    if (!(wait_sec < kMaxWaitSec)) return Duration::max();
    return std::chrono::duration_cast<Duration>(std::chrono::duration<double>(wait_sec));
}

RateLimiter::Wake RateLimiter::sleep_cancellable(
    Duration wait, std::stop_token stop, std::uint64_t gen, const RateLimiter* other, std::uint64_t other_gen) {
    if (wait <= Duration::zero()) {
        return stop.stop_requested() ? Wake::Stopped : Wake::Elapsed;
    }
    auto rate_changed = [&] {
        return generation_.load(std::memory_order_acquire) != gen ||
               (other != nullptr && other->generation_.load(std::memory_order_acquire) != other_gen);
    };
    // set_rate() on `other` notifies only its own condition variable, so with a second
    // limiter the wait runs in short slices; alone, a slice only bounds each wait_for so
    // a saturated wait (Duration::max()) never overflows the clock arithmetic.
    const Duration slice = other != nullptr ? Duration(std::chrono::milliseconds(50))
                                            : Duration(std::chrono::hours(1));
    const auto start = Clock::now();
    std::unique_lock lock(mutex_);
    while (true) {
        if (stop.stop_requested()) return Wake::Stopped;
        if (rate_changed()) return Wake::RateChanged;
        const auto elapsed = std::chrono::duration_cast<Duration>(Clock::now() - start);
        if (elapsed >= wait) return Wake::Elapsed;
        const Duration left = wait - elapsed;
        cv_.wait_for(lock, stop, std::min(left, slice), [&] {
            return stop.stop_requested() || rate_changed();
        });
    }
}

// A set_rate() during the sleep clears the debt being slept off (tokens_ = 0), so the
// bytes are charged again at the new rate: removing a limit releases the sleeper at once,
// lowering it makes the sleeper wait for what the new rate allows.
bool RateLimiter::acquire(std::uint64_t bytes, std::stop_token stop) {
    while (true) {
        if (stop.stop_requested()) return false;
        // Read before reserve(): a set_rate() in between then ends the sleep at once
        // instead of being missed.
        const auto gen = generation_.load(std::memory_order_acquire);
        const auto wait = reserve(bytes);
        switch (sleep_cancellable(wait, stop, gen)) {
            case Wake::Elapsed: return true;
            case Wake::Stopped: return false;
            case Wake::RateChanged: break;
        }
    }
}

bool RateLimiter::acquire_dual(
    RateLimiter& local,
    RateLimiter& global,
    std::uint64_t bytes,
    std::stop_token stop) {
    if (stop.stop_requested()) return false;
    auto local_gen = local.generation_.load(std::memory_order_acquire);
    auto global_gen = global.generation_.load(std::memory_order_acquire);
    auto w1 = local.reserve(bytes);
    auto w2 = global.reserve(bytes);
    while (true) {
        const auto wait = std::max(w1, w2);
        if (wait <= Duration::zero()) return true;
        const auto start = Clock::now();
        switch (local.sleep_cancellable(wait, stop, local_gen, &global, global_gen)) {
            case Wake::Elapsed: return true;
            case Wake::Stopped: return false;
            case Wake::RateChanged: break;
        }
        // Only the limiter whose rate changed lost its charge; the other keeps the
        // remainder of its wait.
        const auto slept = std::chrono::duration_cast<Duration>(Clock::now() - start);
        w1 -= std::min(w1, slept);
        w2 -= std::min(w2, slept);
        if (const auto g = local.generation_.load(std::memory_order_acquire); g != local_gen) {
            local_gen = g;
            w1 = local.reserve(bytes);
        }
        if (const auto g = global.generation_.load(std::memory_order_acquire); g != global_gen) {
            global_gen = g;
            w2 = global.reserve(bytes);
        }
    }
}

}  // namespace dlcore
