#include "dlcore/manager.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>

using namespace dlcore;

namespace {

void check(bool ok, const char* property) {
    if (!ok) throw std::runtime_error(property);
}

void segment_planning() {
    std::mt19937_64 rng(413);
    for (unsigned trial = 0; trial < 500; ++trial) {
        const std::uint64_t size = trial == 0 ? 0 : trial == 1 ? UINT64_MAX : rng();
        auto segments = plan_segments(size, static_cast<std::uint32_t>(rng() % 48));
        check(segments.size() <= kMaxConnections, "initial connection cap");
        for (unsigned step = 0; step < 40; ++step) {
            if (auto i = claim_segment(segments, true)) {
                auto& seg = segments[*i];
                check(seg.busy && !seg.done(), "claimed an empty/idle segment");
                seg.pos += rng() % seg.remaining();
            }
        }
        std::sort(segments.begin(), segments.end(), [](auto a, auto b) { return a.start < b.start; });
        std::uint64_t end = 0;
        for (const auto& s : segments) {
            check(s.start == end && s.start < s.end && s.start <= s.pos && s.pos <= s.end,
                  "claim broke partition or cursor bounds");
            end = s.end;
        }
        check(end == size, "claim changed total length");
    }
}

// Independent per-byte oracle for ordered pairs of completed half-open intervals.
void exact_coverage() {
    for (unsigned size = 0; size <= 4; ++size) {
        for (unsigned a = 0; a <= size + 1; ++a)
        for (unsigned b = 0; b <= size + 1; ++b)
        for (unsigned c = 0; c <= size + 1; ++c)
        for (unsigned d = 0; d <= size + 1; ++d) {
            std::array<unsigned, 4> hits{};
            bool valid = a < b && c < d && b <= size && d <= size;
            if (valid) {
                for (unsigned i = a; i < b; ++i) ++hits[i];
                for (unsigned i = c; i < d; ++i) ++hits[i];
                valid = std::all_of(hits.begin(), hits.begin() + size, [](auto n) { return n == 1; });
            }
            check(verify_segment_coverage({{a,b,b,false}, {c,d,d,false}}, size).is_ok() == valid,
                  "coverage disagrees with per-byte oracle");
        }
    }
    check(!verify_segment_coverage({{0, 3, 2, false}}, 2), "cursor beyond segment end");
    check(verify_segment_coverage({}, 0).is_ok(), "empty known-size plan");
    check(verify_segment_coverage({Seg::make(0, 0)}, 0).is_ok(), "empty single stream at EOF");
}

void queue_properties() {
    std::mt19937_64 rng(9831);
    for (unsigned trial = 0; trial < 128; ++trial) {
        Task task;
        task.url = "https://example.com/file";
        task.dir = "downloads";
        task.file_name = "sample-" + std::to_string(trial);
        task.id = rng();
        task.added = static_cast<std::int64_t>(rng() >> 1);
        task.speed_limit = rng();
        task.connections = 1 + rng() % 32;
        task.total = 2 + rng() % 65536;
        task.segments = {{0, rng() % *task.total, *task.total, true}};
        task.cookie = "runtime-cookie";
        task.authorization = "runtime-auth";
        task.headers = {{"X-First", std::to_string(rng())}, {"X-First", "quoted \" value"}};
        for (bool exporting : {false, true}) {
            const auto bytes = json::dump_compact(task_to_json(task, exporting));
            const auto parsed = json::parse(bytes);
            check(bool(parsed), "queue serializer produced invalid JSON");
            const Task copy = task_from_json(*parsed.value);
            check(!copy.cookie && !copy.authorization, "queue restored ephemeral credentials");
            check(json::dump_compact(task_to_json(copy, exporting)) == bytes, "queue fields lost on reload");
            check(copy.headers == task.headers, "custom headers lost order or value");
            check(exporting ? copy.segments.empty() : !copy.segments.front().busy, "transient segment state");
        }
        task.total.reset();
        task.resumable = true;
        const auto invalid = task_from_json(task_to_json(task));
        check(!invalid.resumable && invalid.segments.empty(), "unknown-size state recovered finite ranges");
        task.segments = {{0, trial, kUnknownEnd, true}};
        const auto stream = task_from_json(task_to_json(task));
        check(!stream.resumable && stream.downloaded() == trial, "unknown-size stream progress lost");
    }
}

void filename_properties() {
    std::mt19937_64 rng(777);
    for (unsigned trial = 0; trial < 100; ++trial) {
        Task task;
        task.dir = "downloads";
        const auto leaf = "part-" + std::to_string(rng()) + ".bin";
        task.suggested_name = "album/" + leaf;
        check(task.final_path() == task.dir / leaf && task.part_path() == task.dir / (leaf + ".part"),
              "suggestion used as a subdirectory before resolution");
        auto saved = task_to_json(task);
        std::get<json::Object>(saved.data)["file_name"] = "album/" + leaf;
        const Task restored = task_from_json(saved);
        check(restored.display_name() == leaf && restored.final_path() == task.dir / leaf,
              "restored name is not a leaf");
        const std::string legacy_name = std::string(kMaxFileNameBytes, 'a') + " (1).bin";
        std::get<json::Object>(saved.data)["file_name"] = legacy_name;
        check(task_from_json(saved).file_name == legacy_name, "long legacy conflict suffix was lost");
    }
}

// Records the real worker's requested first byte. Each run uses one worker.
class Bytes final : public IHttpStream {
public:
    explicit Bytes(std::string data) : data_(std::move(data)) {}
    Result<std::size_t> read(std::span<std::uint8_t> out, std::stop_token) override {
        const auto count = std::min(out.size(), data_.size() - offset_);
        std::copy_n(data_.begin() + offset_, count, out.begin());
        offset_ += count;
        return Result<std::size_t>::ok(count);
    }
private:
    std::string data_;
    std::size_t offset_{};
};

class RangeOrigin final : public IHttpClient {
public:
    std::string data;
    std::vector<std::size_t> starts;
    Result<HttpResponse> send(const HttpRequest& req, std::stop_token) override {
        if (req.url.ends_with("/missing")) return Result<HttpResponse>::err("mirror fixture unavailable");
        if (!req.range || !req.range->starts_with("bytes="))
            return Result<HttpResponse>::err("expected ranged request");
        const auto dash = req.range->find('-');
        const auto start = static_cast<std::size_t>(std::stoull(req.range->substr(6, dash - 6)));
        const auto last = static_cast<std::size_t>(std::stoull(req.range->substr(dash + 1)));
        if (last < start || last >= data.size()) return Result<HttpResponse>::err("invalid byte range");
        starts.push_back(start);
        HttpResponse response;
        response.final_url = req.url;
        response.status_code = 206;
        const bool incompatible = req.url.ends_with("/incompatible");
        if (incompatible) response.headers.emplace_back("Content-Disposition", "attachment; filename=skip.bin");
        response.headers.emplace_back("Content-Range", "bytes " + std::to_string(start) + "-" +
                                      std::to_string(last) + "/" + std::to_string(data.size() + incompatible));
        response.body = std::make_unique<Bytes>(data.substr(start, last - start + 1));
        return Result<HttpResponse>::ok(std::move(response));
    }
};

enum class Partial { Valid, Truncated, Oversized, Sparse, WrongChecksum, RejectedMirror };

void resume_properties(Partial mode, bool overwrite) {
    namespace fs = std::filesystem;
    std::mt19937_64 rng(2291);
    auto http = std::make_shared<RangeOrigin>();
    EngineCtx ctx;
    ctx.http = http;
    ctx.retries = 0;
    ctx.auto_verify = false;
    const auto dir = fs::temp_directory_path() / ("dlcpp_ranges_" + generate_random_hex(8));
    check(fs::create_directory(dir), "cannot make fixture directory");
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } cleanup{dir};
    for (unsigned trial = 0; trial < 4; ++trial) {
        http->starts.clear();
        http->data.assign(40 + rng() % 128, 'a');
        for (auto& c : http->data) c = static_cast<char>('a' + rng() % 26);
        const std::size_t progress = 2 + rng() % (http->data.size() - 3);
        Task task;
        task.url = "https://example.com/ranges";
        task.dir = dir;
        task.file_name = std::to_string(trial) + ".bin";
        task.total = http->data.size();
        task.resumable = true;
        task.connections = 1;
        task.segments = {{0, progress, *task.total, false}};
        const bool valid = mode != Partial::Truncated && mode != Partial::Oversized;
        if (mode == Partial::Sparse) {
            // An unwritten second segment begins beyond physical EOF.
            task.segments = {{0, progress, progress + 1, false},
                             {progress + 1, progress + 1, *task.total, false}};
        }
        std::string partial = http->data.substr(0, progress);
        if (mode == Partial::Truncated) partial.pop_back();
        if (mode == Partial::Oversized) partial.resize(http->data.size() + 1, '!');
        if (overwrite) {
            task.conflict = ConflictPolicy::Overwrite;
            const std::string old = "previous contents";
            std::ofstream(task.final_path(), std::ios::binary) << old;
            const auto& expected = mode == Partial::WrongChecksum ? old : http->data;
            const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(expected.data()), expected.size());
            task.checksum = Checksum{HashAlgo::Sha256, hash_bytes(bytes, HashAlgo::Sha256), "fixture"};
        }
        std::ofstream(task.part_path(), std::ios::binary) << partial;
        if (mode == Partial::RejectedMirror) {
            task.url = "https://example.com/missing";
            task.mirrors = {"https://example.com/incompatible", "https://example.com/final-" + std::to_string(trial)};
            task.conflict = ConflictPolicy::Skip;
            task.file_name.clear();
            task.resumable = false;
            task.segments.clear();
            std::ofstream(dir / "skip.bin") << "existing";
        }
        std::mutex mu;
        const auto outcome = download_task(task, mu, ctx);
        if (mode == Partial::WrongChecksum) {
            std::ifstream in(task.final_path(), std::ios::binary);
            const std::string retained{std::istreambuf_iterator<char>(in), {}};
            check(outcome == Outcome::Failed && task.status == Status::Error && retained == "previous contents",
                  "checksum was applied to previous destination or replaced it on failure");
            continue;
        }
        check(outcome == Outcome::Completed, "failed to recover download");
        std::ifstream in(task.final_path(), std::ios::binary);
        const std::string result{std::istreambuf_iterator<char>(in), {}};
        check(result == http->data, "published bytes differ from the representation");
        if (mode == Partial::RejectedMirror) {
            check(task.file_name == "final-" + std::to_string(trial), "rejected mirror chose the filename");
            continue;
        }
        check(http->starts.size() == (mode == Partial::Sparse ? 3U : 2U) && http->starts[1] == (valid ? progress : 0),
              "incorrect resume offset after inspecting part length");
    }
}

}  // namespace

int main() {
    bool ok = true;
    for (auto property : {segment_planning, exact_coverage, queue_properties, filename_properties}) {
        try { property(); } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
            ok = false;
        }
    }
    for (auto mode : {Partial::Valid, Partial::Truncated, Partial::Oversized, Partial::Sparse,
                      Partial::WrongChecksum, Partial::RejectedMirror}) {
        for (bool overwrite : {false, true}) {
            if ((mode == Partial::WrongChecksum && !overwrite) || (mode == Partial::RejectedMirror && overwrite)) continue;
            try { resume_properties(mode, overwrite); } catch (const std::exception& e) {
                std::cerr << "resume mode=" << static_cast<int>(mode) << ", overwrite=" << overwrite << ": " << e.what() << '\n';
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
