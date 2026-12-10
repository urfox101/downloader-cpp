// Benchmarks and equivalence checks against the public dlcore API (not built by CMake).
//
// Build (MinGW, from the repo root, after building dlcore into build/):
//   g++ -O2 -std=c++20 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX
//       -D_WIN32_WINNT=0x0A00 -Iinclude tests/bench/bench_core.cpp build/libdlcore.a
//       -lwinhttp -lws2_32 -ladvapi32 -lshell32 -lbcrypt -o bench_core.exe
// Usage:
//   bench_core TMPDIR digest|json|manager|seeded|seeded-noimport|limiter|all [N...]
//   bench_core TMPDIR vectors | python tests/bench/vectors.py   (digests vs hashlib)
//   bench_core TMPDIR writer     (append_task_state_json == dump_compact(task_to_json))
//   bench_core http URL BUF_KIB  (receive throughput of the native HTTP client)
#include "dlcore/checksum.hpp"
#include "dlcore/json.hpp"
#include "dlcore/limiter.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/segments.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace dlcore;
using Clock = std::chrono::steady_clock;

static double secs(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

class NoHttp final : public IHttpClient {
public:
    Result<HttpResponse> send(const HttpRequest&, std::stop_token) override {
        return Result<HttpResponse>::err("network error: offline bench");
    }
};

static std::vector<std::uint8_t> random_bytes(std::size_t n) {
    std::vector<std::uint8_t> v(n);
    std::mt19937_64 rng(42);
    for (std::size_t i = 0; i + 8 <= n; i += 8) {
        const auto x = rng();
        std::memcpy(v.data() + i, &x, 8);
    }
    return v;
}

static void bench_hash(const std::filesystem::path& tmp) {
    const std::size_t n = 256u << 20;
    const auto data = random_bytes(n);
    const char* names[] = {"md5", "sha1", "sha256", "sha512", "blake2b"};
    for (int a = 0; a < 5; ++a) {
        const auto algo = static_cast<HashAlgo>(a);
        double best = 1e9;
        std::string d;
        for (int rep = 0; rep < 3; ++rep) {
            const auto t0 = Clock::now();
            d = hash_bytes(data, algo);
            best = std::min(best, secs(t0, Clock::now()));
        }
        std::printf("hash_bytes %-8s %8.1f MB/s  (%s...)\n", names[a], (n / 1048576.0) / best,
                    d.substr(0, 16).c_str());
    }
    // hash_file on a 1 GiB file (page cache warm after first write)
    const auto file = tmp / "hash_1g.bin";
    {
        std::ofstream out(file, std::ios::binary);
        for (int i = 0; i < 4; ++i) out.write(reinterpret_cast<const char*>(data.data()), data.size());
    }
    for (int a = 0; a < 5; ++a) {
        const auto algo = static_cast<HashAlgo>(a);
        double best = 1e9;
        std::string d;
        for (int rep = 0; rep < 2; ++rep) {
            std::atomic<std::uint64_t> prog{0};
            const auto t0 = Clock::now();
            auto r = hash_file(file, algo, &prog);
            best = std::min(best, secs(t0, Clock::now()));
            d = r ? r.value() : r.error();
        }
        std::printf("hash_file  %-8s %8.1f MB/s  (%s...)\n", names[a], 1024.0 / best, d.substr(0, 16).c_str());
    }
    std::filesystem::remove(file);
}

static Task make_task(std::uint64_t id, const std::filesystem::path& dir) {
    Task t;
    t.id = id;
    t.url = "https://downloads.example.com/releases/v1.2.3/some-fairly-long-product-name-" +
            std::to_string(id) + "-x86_64-installer.zip?token=abcdef0123456789&sig=Zm9vYmFy";
    t.dir = dir;
    t.file_name = "some-fairly-long-product-name-" + std::to_string(id) + "-x86_64-installer.zip";
    t.total = 1234567890ULL + id;
    t.etag = "\"5f2b-6a7c9d1e2f3a4\"";
    t.last_modified = "Wed, 21 Oct 2025 07:28:00 GMT";
    t.resumable = true;
    t.status = Status::Paused;
    t.connections = 8;
    t.added = 1760000000 + static_cast<std::int64_t>(id);
    t.referer = "https://example.com/download-page";
    t.user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64)";
    t.headers = {{"X-Requested-With", "bench"}};
    t.segments = plan_segments(*t.total, 8);
    for (auto& s : t.segments) s.pos = s.start + (s.end - s.start) / 3;
    return t;
}

static void bench_json(const std::filesystem::path& tmp, std::size_t n) {
    std::vector<Task> tasks;
    for (std::size_t i = 0; i < n; ++i) tasks.push_back(make_task(i + 1, tmp));
    const int reps = n >= 10000 ? 3 : 10;
    double best_ser = 1e9, best_parse = 1e9;
    std::string bytes;
    for (int r = 0; r < reps; ++r) {
        const auto t0 = Clock::now();
        json::Array arr;
        for (const auto& t : tasks) arr.push_back(task_to_json(t, false));
        bytes = json::dump_compact(json::Value(std::move(arr)));
        best_ser = std::min(best_ser, secs(t0, Clock::now()));
    }
    std::size_t parsed_n = 0;
    for (int r = 0; r < reps; ++r) {
        const auto t0 = Clock::now();
        auto p = json::parse(bytes);
        std::vector<Task> back;
        for (const auto& v : *p.value->as_array()) back.push_back(task_from_json(v));
        parsed_n = back.size();
        best_parse = std::min(best_parse, secs(t0, Clock::now()));
    }
    // Breakdown: tree build / dump / parse / from_json
    double b_build = 1e9, b_dump = 1e9, b_p = 1e9, b_from = 1e9;
    for (int r = 0; r < reps; ++r) {
        auto t0 = Clock::now();
        json::Array arr;
        for (const auto& t : tasks) arr.push_back(task_to_json(t, false));
        json::Value v(std::move(arr));
        auto t1 = Clock::now();
        std::string s = json::dump_compact(v);
        auto t2 = Clock::now();
        auto p = json::parse(s);
        auto t3 = Clock::now();
        std::vector<Task> back;
        for (const auto& x : *p.value->as_array()) back.push_back(task_from_json(x));
        auto t4 = Clock::now();
        b_build = std::min(b_build, secs(t0, t1));
        b_dump = std::min(b_dump, secs(t1, t2));
        b_p = std::min(b_p, secs(t2, t3));
        b_from = std::min(b_from, secs(t3, t4));
    }
    std::printf("json n=%zu bytes=%zu  serialize %.2f ms  parse %.2f ms (%zu tasks) | build %.2f dump %.2f "
                "parse %.2f from %.2f\n",
                n, bytes.size(), best_ser * 1e3, best_parse * 1e3, parsed_n, b_build * 1e3, b_dump * 1e3,
                b_p * 1e3, b_from * 1e3);
}

static void bench_manager(const std::filesystem::path& tmp, std::size_t n) {
    const auto state = tmp / ("state_" + std::to_string(n));
    std::filesystem::remove_all(state);
    std::filesystem::create_directories(state);
    const auto dl = tmp / "dl";
    double t_add = 0, t_snap = 0, t_snap1 = 0, t_save = 0, t_load = 0, t_import = 0, t_export = 0;
    std::string exported;
    {
        Manager m(state, std::make_shared<NoHttp>());
        std::atomic<std::uint64_t> changes{0};
        m.set_on_change([&] { changes.fetch_add(1, std::memory_order_relaxed); });
        const auto t0 = Clock::now();
        for (std::size_t i = 0; i < n; ++i) {
            NewDownload d;
            d.url = "https://downloads.example.com/releases/v1.2.3/file-" + std::to_string(i) + ".zip";
            d.dir = dl;
            d.start = false;
            auto r = m.try_add(std::move(d));
            if (!r) { std::printf("add failed: %s\n", r.error().c_str()); return; }
        }
        t_add = secs(t0, Clock::now());
        // snapshots()
        const int reps = 20;
        auto t1 = Clock::now();
        std::size_t total = 0;
        for (int r = 0; r < reps; ++r) total += m.snapshots().size();
        t_snap = secs(t1, Clock::now()) / reps;
        t1 = Clock::now();
        for (int r = 0; r < reps; ++r) total += m.snapshot(n / 2).has_value();
        t_snap1 = secs(t1, Clock::now()) / reps;
        // forced save: mutate one task to defeat the unchanged-bytes shortcut
        t1 = Clock::now();
        for (int r = 0; r < 5; ++r) {
            m.set_priority(1, r + 1);
            m.save_now();
        }
        t_save = secs(t1, Clock::now()) / 5;
        t1 = Clock::now();
        exported = m.export_queue();
        t_export = secs(t1, Clock::now());
        (void)total;
        m.shutdown();
    }
    {
        const auto t0 = Clock::now();
        Manager m(state, std::make_shared<NoHttp>());
        t_load = secs(t0, Clock::now());
        m.shutdown();
    }
    {
        const auto state2 = tmp / ("import_" + std::to_string(n));
        std::filesystem::remove_all(state2);
        std::filesystem::create_directories(state2);
        Manager m(state2, std::make_shared<NoHttp>());
        const auto t0 = Clock::now();
        auto rep = m.import_queue(exported, false);
        t_import = secs(t0, Clock::now());
        if (!rep || rep.value().added.size() != n) std::printf("import mismatch\n");
        m.shutdown();
        std::filesystem::remove_all(state2);
    }
    std::printf(
        "manager n=%zu  add-all %.1f ms (%.1f us/add)  snapshots %.3f ms  snapshot(id) %.3f ms  "
        "save %.2f ms  export %.2f ms  load %.2f ms  import %.1f ms\n",
        n, t_add * 1e3, t_add * 1e6 / n, t_snap * 1e3, t_snap1 * 1e3, t_save * 1e3, t_export * 1e3,
        t_load * 1e3, t_import * 1e3);
    std::filesystem::remove_all(state);
}

// Seeds downloads.json with n realistic tasks, then measures load / snapshots / save / import.
static void bench_manager_load(const std::filesystem::path& tmp, std::size_t n, bool do_import) {
    const auto state = tmp / ("seed_" + std::to_string(n));
    std::filesystem::remove_all(state);
    std::filesystem::create_directories(state);
    {
        json::Array arr;
        for (std::size_t i = 0; i < n; ++i) arr.push_back(task_to_json(make_task(i + 1, tmp / "dl"), false));
        std::ofstream o(state / "downloads.json", std::ios::binary);
        o << json::dump_compact(json::Value(std::move(arr)));
    }
    auto t0 = Clock::now();
    Manager m(state, std::make_shared<NoHttp>());
    const double t_load = secs(t0, Clock::now());
    const int reps = 20;
    auto t1 = Clock::now();
    std::size_t total = 0;
    for (int r = 0; r < reps; ++r) total += m.snapshots().size();
    const double t_snap = secs(t1, Clock::now()) / reps;
    t1 = Clock::now();
    for (int r = 0; r < reps; ++r) total += m.snapshot(n / 2).has_value();
    const double t_snap1 = secs(t1, Clock::now()) / reps;
    t1 = Clock::now();
    for (int r = 0; r < 5; ++r) {
        m.set_priority(1, r + 1);
        m.save_now();
    }
    const double t_save = secs(t1, Clock::now()) / 5;
    t1 = Clock::now();
    const std::string exported = m.export_queue();
    const double t_export = secs(t1, Clock::now());
    m.shutdown();
    double t_import = -1;
    if (do_import) {
        const auto state2 = tmp / ("seedimp_" + std::to_string(n));
        std::filesystem::remove_all(state2);
        std::filesystem::create_directories(state2);
        Manager m2(state2, std::make_shared<NoHttp>());
        t1 = Clock::now();
        auto rep = m2.import_queue(exported, false);
        t_import = secs(t1, Clock::now());
        if (!rep || rep.value().added.size() != n) std::printf("import mismatch\n");
        m2.shutdown();
        std::filesystem::remove_all(state2);
    }
    (void)total;
    std::printf("seeded manager n=%zu  load %.1f ms  snapshots %.3f ms  snapshot(id) %.3f ms  save %.2f ms  "
                "export %.1f ms  import %.1f ms\n",
                n, t_load * 1e3, t_snap * 1e3, t_snap1 * 1e3, t_save * 1e3, t_export * 1e3, t_import * 1e3);
    std::filesystem::remove_all(state);
}

static void bench_limiter() {
    // Accuracy: 8 threads pulling 32 KiB chunks through a 20 MB/s global limiter for 2 s.
    RateLimiter g(20u << 20);
    RateLimiter l(0);
    std::atomic<std::uint64_t> bytes{0};
    std::stop_source stop;
    const auto t0 = Clock::now();
    std::vector<std::jthread> th;
    for (int i = 0; i < 8; ++i) {
        th.emplace_back([&] {
            while (!stop.stop_requested()) {
                if (!RateLimiter::acquire_dual(l, g, 32768, stop.get_token())) break;
                bytes += 32768;
            }
        });
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));
    stop.request_stop();
    th.clear();
    const double el = secs(t0, Clock::now());
    std::printf("limiter 20 MiB/s x8 threads: achieved %.2f MiB/s\n", bytes.load() / el / 1048576.0);
}

// Pure receive throughput of the native HTTP client (no disk), one stream.
static void bench_http(const std::string& url, std::size_t bufsz) {
    auto http = make_native_http_client();
    HttpRequest req;
    req.url = url;
    const auto t0 = Clock::now();
    auto resp = http->send(req, {});
    if (!resp) { std::printf("http error %s\n", resp.error().c_str()); return; }
    std::vector<std::uint8_t> buf(bufsz);
    std::uint64_t total = 0, calls = 0;
    while (true) {
        auto r = resp.value().body->read(buf, {});
        if (!r) { std::printf("read error %s\n", r.error().c_str()); return; }
        if (r.value() == 0) break;
        total += r.value();
        ++calls;
    }
    const double el = secs(t0, Clock::now());
    std::printf("http recv buf=%zu KiB: %.1f MiB/s (%.0f bytes/read avg)\n", bufsz / 1024,
                total / el / 1048576.0, double(total) / double(calls));
}

// Prints "algo len path hex" for deterministic inputs; checked against hashlib by vectors.py.
template <typename H>
static std::string chunked(std::span<const std::uint8_t> d, std::mt19937& rng) {
    H h;
    std::size_t off = 0;
    while (off < d.size()) {
        const std::size_t n = std::min<std::size_t>(d.size() - off, rng() % 300);
        h.update(d.subspan(off, n));
        off += n;
    }
    const auto out = h.finalize();
    return to_hex_lower(out);
}

static void vectors(const std::filesystem::path& tmp) {
    std::vector<std::size_t> lens;
    for (std::size_t i = 0; i <= 300; ++i) lens.push_back(i);
    for (std::size_t x : {511u, 512u, 513u, 1000u, 4096u, 65537u, (1u << 20) + 13u}) lens.push_back(x);
    std::mt19937 rng(7);
    const char* names[] = {"md5", "sha1", "sha256", "sha512", "blake2b"};
    for (auto n : lens) {
        std::vector<std::uint8_t> d(n);
        for (std::size_t i = 0; i < n; ++i) d[i] = static_cast<std::uint8_t>(i * 7 + 3);
        for (int a = 0; a < 5; ++a) std::printf("%s %zu bytes %s\n", names[a], n, hash_bytes(d, HashAlgo(a)).c_str());
        std::printf("md5 %zu class %s\n", n, chunked<Md5Hasher>(d, rng).c_str());
        std::printf("sha1 %zu class %s\n", n, chunked<Sha1Hasher>(d, rng).c_str());
        std::printf("sha256 %zu class %s\n", n, chunked<Sha256Hasher>(d, rng).c_str());
        std::printf("sha512 %zu class %s\n", n, chunked<Sha512Hasher>(d, rng).c_str());
        std::printf("blake2b %zu class %s\n", n, chunked<Blake2b512Hasher>(d, rng).c_str());
        if (n == 65537) {
            const auto f = tmp / "vec.bin";
            { std::ofstream o(f, std::ios::binary); o.write(reinterpret_cast<const char*>(d.data()), d.size()); }
            for (int a = 0; a < 5; ++a) {
                auto r = hash_file(f, HashAlgo(a));
                std::printf("%s %zu file %s\n", names[a], n, r ? r.value().c_str() : "ERR");
            }
            std::filesystem::remove(f);
        }
    }
}

// Randomised byte-identity check: append_task_state_json vs dump_compact(task_to_json).
static void writer_check(std::size_t iters) {
    std::mt19937_64 rng(99);
    auto rs = [&](std::size_t maxlen) {
        std::string s;
        const std::size_t n = rng() % maxlen;
        for (std::size_t i = 0; i < n; ++i) {
            const int k = static_cast<int>(rng() % 10);
            if (k == 0) s.push_back(static_cast<char>(rng() % 32));            // control
            else if (k == 1) s.push_back("\"\\/"[rng() % 3]);
            else if (k == 2) s.append("\xe4\xb8\xad");                          // UTF-8
            else s.push_back(static_cast<char>('a' + rng() % 26));
        }
        return s;
    };
    std::size_t bad = 0;
    for (std::size_t it = 0; it < iters; ++it) {
        Task t;
        t.id = rng();
        t.url = rs(80);
        t.kind = DownloadKind(rng() % 3);
        t.dir = std::filesystem::path("C:/tmp/" + std::string(1, char('a' + rng() % 26)));
        t.file_name = rs(30);
        if (rng() & 1) t.total = rng();
        if (rng() & 1) t.etag = rs(20);
        if (rng() & 1) t.last_modified = rs(20);
        t.resumable = rng() & 1;
        t.status = Status(rng() % 6);
        t.connections = static_cast<std::uint32_t>(rng() % 33);
        t.speed_limit = rng();
        t.priority = static_cast<std::int32_t>(rng());
        t.category = Category(rng() % 7);
        t.added = static_cast<std::int64_t>(rng());
        t.conflict = ConflictPolicy(rng() % 3);
        t.had_cookie = rng() & 1;
        if (rng() & 1) t.error = rs(40);
        if (rng() & 1) t.referer = rs(40);
        if (rng() & 1) t.suggested_name = rs(40);
        if (rng() & 1) t.user_agent = rs(40);
        if (rng() & 1) t.checksum = Checksum{HashAlgo(rng() % 5), rs(64), rs(10)};
        for (auto k = rng() % 3; k > 0; --k) t.mirrors.push_back(rs(40));
        for (auto k = rng() % 3; k > 0; --k) t.headers.emplace_back(rs(10), rs(20));
        for (auto k = rng() % 5; k > 0; --k) t.segments.push_back(Seg{rng(), rng(), rng(), false});
        std::string a;
        append_task_state_json(a, t);
        const std::string b = json::dump_compact(task_to_json(t, false));
        if (a != b && bad++ < 3) std::printf("MISMATCH\n%s\n%s\n", a.c_str(), b.c_str());
    }
    std::printf("writer_check: %zu tasks, %zu mismatches\n", iters, bad);
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[2]) == "vectors") { vectors(argv[1]); return 0; }
    if (argc >= 3 && std::string(argv[2]) == "writer") { writer_check(200000); return 0; }
    if (argc >= 4 && std::string(argv[1]) == "http") {
        bench_http(argv[2], std::stoul(argv[3]) * 1024);
        return 0;
    }
    if (argc < 2) return 2;
    const std::filesystem::path tmp = argv[1];
    std::filesystem::create_directories(tmp);
    const std::string what = argc > 2 ? argv[2] : "all";
    std::vector<std::size_t> ns;
    for (int i = 3; i < argc; ++i) ns.push_back(std::stoul(argv[i]));
    if (ns.empty()) ns = {1000, 10000};
    if (what == "digest" || what == "all") bench_hash(tmp);
    if (what == "json" || what == "all") for (auto n : ns) bench_json(tmp, n);
    if (what == "manager" || what == "all") for (auto n : ns) bench_manager(tmp, n);
    if (what == "seeded") for (auto n : ns) bench_manager_load(tmp, n, true);
    if (what == "seeded-noimport") for (auto n : ns) bench_manager_load(tmp, n, false);
    if (what == "limiter" || what == "all") bench_limiter();
    return 0;
}
