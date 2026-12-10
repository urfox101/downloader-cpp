#include "dlcore/engine.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>

using namespace dlcore;
namespace fs = std::filesystem;

namespace {

class Body final : public IHttpStream {
public:
    explicit Body(std::string bytes, bool interrupted = false)
        : bytes_(std::move(bytes)), interrupted_(interrupted) {}

    Result<std::size_t> read(std::span<std::uint8_t> out, std::stop_token) override {
        if (offset_ == bytes_.size() && interrupted_) {
            return Result<std::size_t>::err("fixture interruption");
        }
        const auto n = std::min(out.size(), bytes_.size() - offset_);
        std::copy_n(bytes_.begin() + offset_, n, out.begin());
        offset_ += n;
        return Result<std::size_t>::ok(n);
    }

private:
    std::string bytes_;
    std::size_t offset_ = 0;
    bool interrupted_;
};

class Fixture final : public IHttpClient {
public:
    std::function<HttpResponse(const HttpRequest&)> respond;
    Result<HttpResponse> send(const HttpRequest& req, std::stop_token) override {
        auto r = respond(req);
        r.final_url = req.url;
        return Result<HttpResponse>::ok(std::move(r));
    }
};

HttpResponse response(int code, std::string bytes = {}, bool interrupted = false) {
    HttpResponse r;
    r.status_code = static_cast<std::uint16_t>(code);
    r.body = std::make_unique<Body>(std::move(bytes), interrupted);
    return r;
}

void check(bool condition, std::string message) {
    if (!condition) throw std::runtime_error(std::move(message));
}

// The probe deliberately returns 404 after resolution so filename selection
// cannot mask a missed category assignment in a resolver.
void resolution(std::mt19937& rng) {
    for (unsigned i = 0; i < 40; ++i) {
        const auto title = "Clip " + std::to_string(rng());
        Task task;
        std::string page, ext;
        Category category = Category::Video;
        switch (i % 5) {
            case 0:
                task.url = "https://facebook.com/reel/123456789";
                page = R"({"hd_src":"https://media.invalid/item"})"
                    "<meta property=\"og:title\" content=\"" + title + "\">";
                ext = ".mp4";
                break;
            case 1:
            case 2:
                task.url = "https://www.youtube.com/watch?v=abcdefghijk";
                page = R"({"streamingData":{"formats":[{"url":"https://media.invalid/item","mimeType":"video/mp4"}]},"videoDetails":{"title":")" + title + "\"}}";
                task.kind = i % 5 == 1 ? DownloadKind::Audio : DownloadKind::Video;
                category = task.kind == DownloadKind::Audio ? Category::Audio : Category::Video;
                ext = task.kind == DownloadKind::Audio ? ".m4a" : ".mp4";
                break;
            default: {
                task.url = "https://x.com/test/status/12345";
                const bool hls = i % 5 == 3;
                auto type = hls ? "application/x-mpegURL" : "video/mp4";
                page = "{\"text\":\"" + title + "\",\"video\":{\"variants\":[{\"src\":\"https://media.invalid/item\",\"type\":\"" + type + "\"}]}}";
                ext = hls ? ".m3u8" : ".mp4";
                break;
            }
        }
        auto http = std::make_shared<Fixture>();
        http->respond = [&](const HttpRequest& req) {
            return req.range ? response(404) : response(200, page);
        };
        EngineCtx ctx;
        ctx.http = http;
        ctx.retries = 0;
        std::mutex mutex;
        check(download_task(task, mutex, ctx) == Outcome::Failed, "fixture probe unexpectedly succeeded");
        check(task.suggested_name == title + ext && task.category == category,
              "resolved title/category at sample " + std::to_string(i));
    }
}

// A fresh run must ask the original origin even when the previous run resolved a different URL.
void fresh_run(std::mt19937& rng) {
    for (int i = 0; i < 32; ++i) {
        Task task;
        task.url = "https://input.invalid/" + std::to_string(rng());
        task.resolved_url = "https://previous.invalid/" + std::to_string(rng());
        task.module_headers.emplace_back("X-Previous", std::to_string(rng()));
        task.module_mirrors = {*task.resolved_url + "/mirror"};
        task.module = "previous";
        auto http = std::make_shared<Fixture>();
        std::vector<std::string> requested;
        http->respond = [&](const HttpRequest& req) {
            requested.push_back(req.url);
            return response(403);
        };
        std::mutex mutex;
        EngineCtx ctx;
        ctx.http = http;
        ctx.retries = 0;
        check(download_task(task, mutex, ctx) == Outcome::Failed &&
              requested == std::vector<std::string>{task.url} && !task.resolved_url &&
              !task.module && task.module_headers.empty() && task.module_mirrors.empty(),
              "stale resolution at sample " + std::to_string(i));
    }
}

// A successful probe and conflict resolution must preserve the video category
// for an X HLS playlist. An explicitly named audio export still follows its extension.
void published_x_playlist(std::mt19937& rng, const fs::path& dir) {
    for (unsigned i = 0; i < 8; ++i) {
        const auto title = "Movie " + std::to_string(rng());
        const auto api = R"({"video":{"variants":[{"src":"https://media.invalid/list","type":"application/x-mpegURL"}]},"text":")" +
            title + R"("})";
        auto http = std::make_shared<Fixture>();
        http->respond = [&](const HttpRequest& req) {
            if (req.url.starts_with("https://cdn.syndication.twimg.com/")) return response(200, api);
            return response(200, "#EXTM3U");
        };
        Task task;
        task.url = "https://x.com/test/status/12345";
        task.dir = dir;
        const bool explicit_name = i % 2 == 1;
        if (explicit_name) task.suggested_name = title + ".mp3";
        EngineCtx ctx;
        ctx.http = http;
        ctx.auto_verify = false;
        std::mutex mutex;
        const auto result = download_task(task, mutex, ctx);
        check(result == Outcome::Completed, task.error.value_or("playlist download failed"));
        check(task.category == (explicit_name ? Category::Audio : Category::Video),
              "published X playlist category at sample " + std::to_string(i));
    }
}

void shorter_retry(std::mt19937& rng, const fs::path& dir) {
    for (unsigned i = 0; i < 4; ++i) {
        const std::string result(1 + rng() % 5000, static_cast<char>(rng() & 255));
        const std::string prefix(result.size() + 1 + rng() % 90000, 'x');
        unsigned attempts = 0;
        bool clean_archive_request = true;
        Task task;
        const bool archive = i % 2 != 0;
        task.url = archive ? "https://github.com/owner/repo/tree/refs/heads/branch-" + std::to_string(rng())
                           : "https://fixture.invalid/plain.bin";
        task.dir = dir;
        task.file_name = "explicit-" + std::to_string(i) + ".bin";
        task.referer = task.url;
        task.headers.emplace_back("X-Private", std::to_string(rng()));
        task.cookie = "test=1";
        task.authorization = "fixture";
        auto http = std::make_shared<Fixture>();
        http->respond = [&](const HttpRequest& req) {
            if (archive) clean_archive_request &= req.url.starts_with("https://codeload.github.com/") &&
                !req.referer && !req.cookie && !req.authorization && req.headers.empty();
            if (req.range) return response(200);
            return ++attempts == 1 ? response(200, prefix, true) : response(200, result);
        };
        std::mutex mutex;
        EngineCtx ctx;
        ctx.http = http;
        ctx.retries = 1;
        ctx.auto_verify = false;
        check(download_task(task, mutex, ctx) == Outcome::Completed, task.error.value_or("retry failed"));
        std::ifstream f(task.final_path(), std::ios::binary);
        std::string actual{std::istreambuf_iterator<char>(f), {}};
        check(attempts == 2 && actual == result && task.total == result.size(),
              "incorrect retry tail at sample " + std::to_string(i));
        check(!archive || (clean_archive_request && task.category == Category::Archive), "archive origin/category");
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string_view group = argc == 2 ? argv[1] : "all";
    if (argc > 2 || (group != "all" && group != "titles" && group != "fresh" &&
                    group != "retry" && group != "playlist")) return 2;
    constexpr unsigned seed = 0x6fadd8b;
    std::mt19937 rng(seed);
    auto dir = fs::temp_directory_path() / ("dlcpp-history-" + generate_random_hex(12));
    try {
        check(fs::create_directory(dir), "could not create fixture directory");
        struct Cleanup {
            fs::path path;
            ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
        } cleanup{dir};
        if (group == "all" || group == "titles") resolution(rng);
        if (group == "all" || group == "fresh") fresh_run(rng);
        if (group == "all" || group == "retry") shorter_retry(rng, dir);
        if (group == "all" || group == "playlist") published_x_playlist(rng, dir);
    } catch (const std::exception& e) {
        std::cerr << "seed " << seed << ": " << e.what() << '\n';
        return 1;
    }
}
