#include "dlcore/json.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/manager.hpp"

#include <algorithm>
#include <array>
#include <barrier>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <thread>

using namespace dlcore;
namespace fs = std::filesystem;

namespace {
bool json_numbers() {
    std::mt19937_64 rng(0xa57a);
    for (unsigned i = 0; i < 256; ++i) {
        const auto u = rng() | (std::uint64_t{1} << 63);
        if (json::Value(u).as_i64()) return false;
        auto decimal = json::Value(std::ldexp(1.0 + (rng() & 0xffff) / 65536.0, 64 + i % 30));
        if (decimal.as_u64() || decimal.as_i64()) return false;
    }
    return json::Value(-1).as_u64() == std::nullopt
        && json::Value(1.5).as_i64() == 1
        && json::Value(std::int64_t{INT64_MIN}).as_i64() == INT64_MIN;
}

bool limiter_durations() {
    RateLimiter unlimited;
    if (unlimited.reserve(UINT64_MAX) != RateLimiter::Duration::zero()) return false;
    for (unsigned rate = 1; rate < 64; ++rate) {
        RateLimiter limiter(rate);
        if (limiter.reserve(UINT64_MAX) != RateLimiter::Duration::max()) return false;
    }
    return true;
}

struct Fixture {
    fs::path dir = fs::temp_directory_path() / ("dlx-id-test-" + generate_random_hex(8));
    Fixture() { if (!fs::create_directory(dir)) throw std::runtime_error("cannot create test directory"); }
    ~Fixture() { std::error_code ec; fs::remove_all(dir, ec); }
};

NewDownload request(unsigned i) {
    NewDownload d;
    d.url = "https://example.invalid/" + std::to_string(i);
    d.start = false;
    return d;
}

bool hash_partitions() {
    std::array<std::uint8_t, 1025> bytes;
    std::mt19937 rng(533);
    for (auto& b : bytes) b = static_cast<std::uint8_t>(rng());
    const auto check = [&](auto hasher, HashAlgo algo) {
        const auto data = std::span<const std::uint8_t>(bytes);
        const auto expected = hash_bytes(data, algo);
        for (std::size_t width : {1, 55, 64, 65, 127, 128, 129, 255}) {
            auto stream = hasher;
            for (std::size_t i = 0; i < data.size(); i += width) {
                stream.update(data.subspan(i, std::min(width, data.size() - i)));
                stream.update({});
            }
            if (to_hex_lower(stream.finalize()) != expected) return false;
        }
        return true;
    };
    return check(Md5Hasher{}, HashAlgo::Md5) && check(Sha1Hasher{}, HashAlgo::Sha1)
        && check(Sha256Hasher{}, HashAlgo::Sha256) && check(Sha512Hasher{}, HashAlgo::Sha512);
}

bool token_equality() {
    // All strings of length 0..3 over two byte values, including embedded NUL.
    std::vector<std::string> strings{""};
    for (unsigned length = 1; length <= 3; ++length) {
        for (unsigned bits = 0; bits < (1U << length); ++bits) {
            std::string value(length, '\0');
            for (unsigned j = 0; j < length; ++j) {
                if (bits & (1U << j)) value[j] = static_cast<char>(0xff);
            }
            strings.push_back(std::move(value));
        }
    }
    for (const auto& a : strings) {
        for (const auto& b : strings) {
            if (constant_time_equal(a, b) != (a == b)) return false;
        }
    }
    return true;
}

bool returned_ids() {
    Fixture fixture;
    Manager manager(fixture.dir);
    constexpr unsigned n = 12;
    std::barrier ready(n);
    std::array<std::uint64_t, n> ids{};
    {
        std::vector<std::jthread> jobs;
        for (unsigned i = 0; i < n; ++i) {
            jobs.emplace_back([&, i] {
                ready.arrive_and_wait();
                auto result = manager.try_add(request(i));
                if (result) ids[i] = result.value();
            });
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        const auto item = manager.snapshot(ids[i]);
        if (!item || item->url != request(i).url) return false;
    }
    return true;
}

bool failed_save_preserves_destination() {
    Fixture fixture;
    Manager manager(fixture.dir);
    // Deliberately obstruct publication inside this disposable fixture.
    const auto destination = fixture.dir / "downloads.json";
    fs::create_directory(destination);
    manager.save_now();
    if (!fs::is_directory(destination)) return false;
    fs::remove(destination);
    manager.save_now();
    std::ifstream in(destination);
    std::string saved;
    return std::getline(in, saved) && saved == "[]";
}

bool exhausted_ids() {
    Fixture fixture;
    Task task;
    task.url = request(0).url;
    task.id = UINT64_MAX;
    task.status = Status::Paused;
    {
        std::ofstream out(fixture.dir / "downloads.json", std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << json::dump_compact(json::Array{task_to_json(task)});
    }
    Manager manager(fixture.dir);
    return !manager.try_add(request(1)) && manager.snapshots().size() == 1;
}
}

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        if (!ok) { std::cerr << "failed: " << name << '\n'; ++failures; }
    };
    check(hash_partitions(), "streaming hash is independent of chunk boundaries");
    check(token_equality(), "binary token equality");
    check(json_numbers(), "integer accessors reject unrepresentable values");
    check(limiter_durations(), "large positive debt saturates at maximum wait");
    check(returned_ids(), "each concurrent caller receives its own task ID");
    check(failed_save_preserves_destination(), "failed save keeps its destination and can retry");
    check(exhausted_ids(), "exhausted persisted IDs cannot wrap to zero");
    return failures != 0;
}
