#include "dlcore/engine.hpp"
#include "dlcore/protocols/mp4mux.hpp"
#include "dlcore/protocols/sites.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace dlcore {

namespace {

class PositionedFile {
public:
    PositionedFile() = default;
    ~PositionedFile() noexcept { close(); }
    PositionedFile(const PositionedFile&) = delete;
    PositionedFile& operator=(const PositionedFile&) = delete;

    // `sparse`: several connections will write at scattered offsets.
    Result<void> open(const std::filesystem::path& path, bool truncate, bool sparse) {
        close();
#ifdef _WIN32
        const DWORD disp = truncate ? CREATE_ALWAYS : OPEN_ALWAYS;
        handle_ = CreateFileW(
            path.wstring().c_str(),
            GENERIC_WRITE | GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            disp,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            return Result<void>::err("cannot open file for writing: " + path.string());
        }
        // On a normal NTFS file a write past the valid data length first zero-fills the
        // gap synchronously, so connections writing at scattered offsets ran 4-40x
        // slower than in-order writes; in a sparse file the gap stays a hole. The flag
        // is left on the finished file (it has no holes then): clearing it made NTFS
        // rewrite the file, about 3 s per GiB. Where unsupported (FAT, exFAT) the
        // writes just take the slow path, as before.
        if (sparse) {
            DWORD returned = 0;
            DeviceIoControl(handle_, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
        }
#else
        (void)sparse;
        const int flags = O_CREAT | O_RDWR | (truncate ? O_TRUNC : 0);
        fd_ = ::open(path.c_str(), flags, 0644);
        if (fd_ < 0) {
            return Result<void>::err("cannot open file for writing: " + path.string());
        }
#endif
        return Result<void>::ok();
    }

    Result<void> write_at(std::uint64_t offset, std::span<const std::uint8_t> data) {
        if (data.empty()) return Result<void>::ok();
#ifdef _WIN32
        // Positional write (the pwrite equivalent on a synchronous handle): no shared
        // file pointer, so the workers no longer serialise on a seek+write mutex.
        std::size_t done = 0;
        while (done < data.size()) {
            const std::uint64_t at = offset + done;
            OVERLAPPED ov{};
            ov.Offset = static_cast<DWORD>(at & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD written = 0;
            if (!WriteFile(
                    handle_, data.data() + done,
                    static_cast<DWORD>(data.size() - done), &written, &ov) ||
                written == 0) {
                return Result<void>::err("disk write error: WriteFile failed");
            }
            done += written;
        }
#else
        std::size_t done = 0;
        while (done < data.size()) {
            const ssize_t n = ::pwrite(
                fd_, data.data() + done, data.size() - done,
                static_cast<off_t>(offset + done));
            if (n <= 0) {
                return Result<void>::err("disk write error: pwrite failed");
            }
            done += static_cast<std::size_t>(n);
        }
#endif
        return Result<void>::ok();
    }

    void sync_and_close() noexcept {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) {
            FlushFileBuffers(handle_);
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#else
        if (fd_ >= 0) {
            ::fsync(fd_);
            ::close(fd_);
            fd_ = -1;
        }
#endif
    }

    void close() noexcept {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#else
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
#endif
    }

private:
#ifdef _WIN32
    HANDLE handle_{INVALID_HANDLE_VALUE};
#else
    int fd_{-1};
#endif
};

// googlevideo refuses large Range requests (403), so YouTube media is fetched in requests
// of at most this size; a segment then takes several requests.
inline constexpr std::uint64_t kYouTubeRequestBytes = 10ULL << 20;

// Segments for a YouTube split download: the video stream fills [0, split_at) of the part
// file and the audio stream [split_at, total). No segment crosses split_at, and work
// stealing only halves a segment, so none ever does.
std::vector<Seg> plan_split_segments(std::uint64_t split_at, std::uint64_t total, std::uint32_t conns) {
    std::vector<Seg> segs = plan_segments(split_at, conns);
    for (Seg seg : plan_segments(total - split_at, conns)) {
        seg.start += split_at;
        seg.pos += split_at;
        seg.end += split_at;
        segs.push_back(seg);
    }
    return segs;
}

bool is_permanent_http_error(std::uint16_t status) noexcept {
    return status >= 400 && status < 500 && status != 408 && status != 429;
}

// An error such as "http 404 Not Found" for a status that asking again will not change.
bool http_gone_or_forbidden(std::string_view err) noexcept {
    return err.starts_with("http 403 ") || err.starts_with("http 404 ") || err.starts_with("http 410 ") ||
           err == "http 403" || err == "http 404" || err == "http 410";
}

void sleep_backoff(std::uint32_t attempt, std::stop_token stop) {
    const std::uint32_t shift = std::min(attempt, 6U);
    const auto delay = std::chrono::milliseconds(500ULL << shift);
    const auto deadline = std::chrono::steady_clock::now() + delay;
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

}  // namespace

Result<ProbeResult> probe_url(
    IHttpClient& http, const Source& src, const std::string& proxy, std::stop_token stop) {
    HttpRequest req;
    req.method = "GET";
    req.url = src.url;
    req.headers = src.headers;
    req.user_agent = src.user_agent;
    req.referer = src.referer;
    req.cookie = src.cookie;
    req.authorization = src.authorization;
    req.range = "bytes=0-0";
    if (!proxy.empty()) req.proxy = proxy;

    auto resp = http.send(req, stop);
    if (!resp) return Result<ProbeResult>::err(resp.error());

    auto& r = resp.value();
    if (!r.is_success()) {
        return Result<ProbeResult>::err("http " + std::to_string(r.status_code) + " " + r.reason_phrase);
    }

    ProbeResult p;
    p.final_url = r.final_url;
    if (const auto cd = r.first_header("content-disposition")) {
        p.disposition_name = name_from_disposition(*cd);
    }
    if (const auto etag = r.first_header("etag")) {
        const std::string et = trim_ascii(*etag);
        if (!et.starts_with("W/") && !et.starts_with("w/")) {
            p.etag = et;
        }
    }
    if (const auto lm = r.first_header("last-modified")) {
        p.last_modified = trim_ascii(*lm);
    }

    if (r.status_code == 206) {
        const auto cr_headers = r.all_headers("content-range");
        if (cr_headers.size() != 1) {
            return Result<ProbeResult>::err("http error: invalid multiple Content-Range headers");
        }
        const auto cr = parse_content_range(cr_headers[0]);
        if (!cr || cr->start != 0 || cr->end != 0) {
            return Result<ProbeResult>::err("http error: unexpected Content-Range on probe");
        }
        if (cr->total) {
            p.total = *cr->total;
            p.range = true;
        }
        p.header_checksums = checksums_from_headers(r.headers, false);
    } else {
        p.total = r.content_length;
        p.range = false;
        p.header_checksums = checksums_from_headers(r.headers, true);
    }
    return Result<ProbeResult>::ok(std::move(p));
}

static Verification verify_file(
    const std::filesystem::path& file_path,
    Task& task,
    std::mutex& task_mu,
    IHttpClient& http,
    bool auto_verify,
    const std::string& proxy,
    std::stop_token stop) {
    Verification v;
    std::optional<Checksum> target;
    std::string final_url;
    std::string file_name;
    std::vector<Checksum> header_cs;
    std::optional<std::string> etag;
    std::shared_ptr<std::atomic<std::uint64_t>> progress;

    {
        std::lock_guard lock(task_mu);
        target = task.checksum;
        final_url = task.final_url.value_or(task.url);
        file_name = task.display_name();
        header_cs = task.header_checksums;
        etag = task.etag;
        progress = task.verify_done;
        if (progress) progress->store(0, std::memory_order_relaxed);
    }

    if (!target && !auto_verify) {
        v.state = VerifyState::Unverified;
        v.note = "auto-verify disabled";
        return v;
    }

    // Pick strongest header checksum if no user checksum
    if (!target && !header_cs.empty()) {
        for (const auto& cs : header_cs) {
            if (!target || algo_strength(cs.algo) > algo_strength(target->algo)) {
                target = cs;
            }
        }
    }

    // Probe sidecar checksums (.sha256, SHA256SUMS) when auto_verify is on
    if (!target && auto_verify) {
        if (const auto parsed = parse_url(final_url)) {
            static constexpr std::array<std::string_view, 2> kSidecars{".sha256", ".md5"};
            for (const auto ext : kSidecars) {
                if (stop.stop_requested()) break;
                HttpRequest req;
                req.url = final_url + std::string(ext);
                if (!proxy.empty()) req.proxy = proxy;
                if (auto r = http.send(req, stop); r && r.value().is_success() && r.value().body) {
                    if (auto body = read_body_limited(*r.value().body, 1024 * 1024, stop)) {
                        if (auto cs = find_in_checksum_list(
                                body.value(), file_name, algo_from_file_name(ext), true)) {
                            cs->source = req.url;
                            target = *cs;
                            break;
                        }
                    }
                }
            }
            if (!target) {
                const auto slash = parsed->path.rfind('/');
                const std::string dir_path =
                    (slash == std::string::npos) ? "/" : parsed->path.substr(0, slash + 1);
                ParsedUrl sum_url = *parsed;
                sum_url.query.reset();
                sum_url.fragment.reset();
                sum_url.path = dir_path + "SHA256SUMS";
                HttpRequest req;
                req.url = sum_url.to_string();
                if (!proxy.empty()) req.proxy = proxy;
                if (auto r = http.send(req, stop); r && r.value().is_success() && r.value().body) {
                    if (auto body = read_body_limited(*r.value().body, 2 * 1024 * 1024, stop)) {
                        if (auto cs = find_in_checksum_list(
                                body.value(), file_name, HashAlgo::Sha256, false)) {
                            cs->source = req.url;
                            target = *cs;
                        }
                    }
                }
            }
        }
    }

    // Fallback reference: ETag MD5
    if (!target && etag) {
        target = etag_md5(*etag);
    }

    if (!target) {
        v.state = VerifyState::NoChecksum;
        v.note = "size and segments verified; no checksum available";
        return v;
    }

    v.algo = target->algo;
    v.expected = target->expected;
    v.source = target->source;

    auto actual = hash_file(file_path, target->algo, progress.get());
    if (!actual) {
        v.state = VerifyState::Failed;
        v.note = actual.error();
        return v;
    }
    v.actual = actual.value();
    if (to_lower_ascii(v.actual) == to_lower_ascii(v.expected)) {
        v.state = VerifyState::Verified;
    } else {
        v.state = VerifyState::Failed;
        v.note = "verification failed: checksum mismatch";
    }
    return v;
}

Verification verify_downloaded_file(
    Task& task, std::mutex& task_mu, IHttpClient& http, bool auto_verify,
    const std::string& proxy, std::stop_token stop) {
    std::filesystem::path path;
    {
        std::lock_guard lock(task_mu);
        path = task.final_path();
    }
    return verify_file(path, task, task_mu, http, auto_verify, proxy, stop);
}

namespace {

// What resolution decided about a download (see download_task).
struct TransferPlan {
    std::string raw_url;
    bool github_archive = false;
    bool x_hls_playlist = false;
    // A YouTube split download: the audio stream's URL (the video stream is the primary
    // source). Both streams are fetched into one part file and muxed at the end.
    std::optional<std::string> split_audio_url;
    std::uint64_t max_request = 0;  // largest Range request in bytes; 0: no limit
    std::optional<std::uint32_t> retries;  // nullopt: ctx.retries
    // A probe answered 403, 404 or 410 is not asked again.
    bool no_retry_gone = false;
    // A failure is left to the caller to publish: the task keeps its status and error.
    bool defer_failure = false;
};

struct TransferFailure {
    std::string error;
    // A failure to fetch (a probe, a response, the bytes received), not one of the disk,
    // the file name or verification.
    bool fetch = false;
};

Outcome transfer(
    Task& task, std::mutex& task_mu, const EngineCtx& ctx, const TransferPlan& plan,
    TransferFailure& failure);
Outcome download_x_variants(
    Task& task, std::mutex& task_mu, const EngineCtx& ctx, TransferPlan plan,
    const protocols::sites::XResolved& video);

}  // namespace

Outcome download_task(Task& task, std::mutex& task_mu, const EngineCtx& ctx) {
    if (!ctx.http) {
        std::lock_guard lock(task_mu);
        task.status = Status::Error;
        task.error = "internal error: missing HTTP client";
        return Outcome::Failed;
    }

    std::string raw_url;
    std::optional<std::string> raw_cookie;
    DownloadKind raw_kind = DownloadKind::Auto;
    {
        std::lock_guard lock(task_mu);
        task.status = Status::Downloading;
        task.error.reset();
        // A resolution never outlives the run that made it: a module revoked, disabled or
        // answering "skip" since must not keep steering the download.
        task.resolved_url.reset();
        task.module_headers.clear();
        task.module_mirrors.clear();
        task.module.reset();
        raw_url = task.url;
        raw_cookie = task.cookie;
        raw_kind = task.kind;
    }

    // A request cut short by pause() fails with an error, which must not replace the
    // Paused status that pause() has set.
    auto fail_or_pause = [&](const std::string& error) {
        std::lock_guard lock(task_mu);
        if (ctx.stop.stop_requested()) {
            task.status = Status::Paused;
            return Outcome::Paused;
        }
        task.status = Status::Error;
        task.error = error;
        return Outcome::Failed;
    };

    bool github_archive = false;
    std::optional<protocols::sites::XResolved> x_video;
    // A YouTube split download: the audio stream's URL (the video stream is the primary
    // source). Both streams are fetched into one part file and muxed at the end.
    std::optional<std::string> split_audio_url;
    std::uint64_t max_request = 0;  // largest Range request in bytes; 0: no limit
    // Built-in site auto-resolution for GUI, Manager, and CLI tasks.
    if (protocols::sites::facebook_reel_id(raw_url)) {
        auto fb = protocols::sites::resolve_facebook_reel(
            *ctx.http, raw_url, raw_cookie, {}, ctx.stop, ctx.proxy);
        if (!fb) return fail_or_pause(fb.error());
        std::lock_guard lock(task_mu);
        task.resolved_url = fb.value().url;
        if (fb.value().sd_url) task.module_mirrors.push_back(*fb.value().sd_url);
        if (!task.suggested_name && fb.value().title) {
            task.suggested_name = *fb.value().title + ".mp4";
            task.category = category_from_name(*task.suggested_name);
        }
        if (!task.user_agent) task.user_agent = fb.value().user_agent;
    } else if (protocols::sites::youtube_video_id(raw_url)) {
        const bool audio = raw_kind == DownloadKind::Audio;
        auto yt = protocols::sites::resolve_youtube(
            *ctx.http, raw_url, audio, "https://www.youtube.com/", ctx.stop, ctx.proxy, true);
        if (!yt) return fail_or_pause(yt.error());
        const auto& resolved = yt.value();
        if (resolved.kind == protocols::sites::YouTubeChoiceKind::Hls) {
            return fail_or_pause("YouTube: only an HLS stream is offered, which is not supported");
        }
        std::lock_guard lock(task_mu);
        std::string what;
        switch (resolved.kind) {
            case protocols::sites::YouTubeChoiceKind::Split:
                task.resolved_url = resolved.video->url;
                split_audio_url = resolved.audio->url;
                what = "video itag " + std::to_string(resolved.video->itag) + " + audio itag " +
                       std::to_string(resolved.audio->itag);
                break;
            case protocols::sites::YouTubeChoiceKind::Audio:
                task.resolved_url = resolved.audio->url;
                what = "audio itag " + std::to_string(resolved.audio->itag);
                break;
            default:
                task.resolved_url = resolved.progressive->url;
                what = "muxed itag " + std::to_string(resolved.progressive->itag);
                break;
        }
        task.append_log("YouTube: " + resolved.client_name + " client, " + what);
        max_request = kYouTubeRequestBytes;
        if (!task.suggested_name && resolved.title) {
            task.suggested_name = *resolved.title + (audio ? ".m4a" : ".mp4");
            task.category = category_from_name(*task.suggested_name);
        }
        // googlevideo ties the stream URLs to the client that asked for them, so media
        // requests always use that client's user agent (a saved one may be stale).
        task.user_agent = resolved.user_agent;
    } else if (protocols::sites::x_status_id(raw_url)) {
        auto xv = protocols::sites::resolve_x(
            *ctx.http, raw_url, {}, ctx.stop, ctx.proxy);
        if (!xv) return fail_or_pause(xv.error());
        x_video = std::move(xv.value());
    } else if (protocols::sites::threads_link_code(raw_url)) {
        auto post = protocols::sites::resolve_threads(
            *ctx.http, raw_url, raw_cookie, ctx.stop, ctx.proxy);
        if (!post) return fail_or_pause(post.error());
        const auto& resolved = post.value();
        std::lock_guard lock(task_mu);
        task.resolved_url = resolved.url;
        std::string note = "Threads: ";
        note += resolved.height ? std::to_string(resolved.height) + "p MP4" : std::string("MP4");
        if (resolved.video_count > 1) {
            note += ", the first of " + std::to_string(resolved.video_count) + " videos in the post";
        }
        task.append_log(note);
        if (!task.suggested_name && resolved.title) {
            task.suggested_name = *resolved.title + ".mp4";
            task.category = category_from_name(*task.suggested_name);
        }
    } else if (protocols::sites::github_repo_ref(raw_url)) {
        auto archive = protocols::sites::resolve_github_repo(
            *ctx.http, raw_url, "https://api.github.com", ctx.stop, ctx.proxy);
        std::lock_guard lock(task_mu);
        if (!archive) {
            if (ctx.stop.stop_requested()) {
                task.status = Status::Paused;
                return Outcome::Paused;
            }
            task.status = Status::Error;
            task.error = archive.error();
            return Outcome::Failed;
        }
        github_archive = true;
        task.resolved_url = std::move(archive.value().url);
        if (!task.suggested_name || task.suggested_name->empty()) {
            task.suggested_name = std::move(archive.value().filename);
        }
        task.category = Category::Archive;
    } else if (ctx.modules) {
        // Built-in site resolvers above take precedence over resolver modules.
        if (auto prepared = ctx.modules->prepare(task, task_mu, ctx.stop); !prepared) {
            if (ctx.stop.stop_requested()) return fail_or_pause(prepared.error());
            std::lock_guard lock(task_mu);
            task.status = Status::Error;
            task.error = prepared.error();
            task.append_log(prepared.error());
            return Outcome::Failed;
        }
    }

    TransferPlan plan;
    plan.raw_url = raw_url;
    plan.github_archive = github_archive;
    plan.split_audio_url = std::move(split_audio_url);
    plan.max_request = max_request;
    if (x_video) return download_x_variants(task, task_mu, ctx, std::move(plan), *x_video);
    TransferFailure failure;
    return transfer(task, task_mu, ctx, plan, failure);
}

namespace {

// Fetches the task's source (resolved_url, else url) or one of its mirrors into the part
// file, then verifies and publishes it. On failure `failure` holds the error and whether
// fetching failed; the task shows it too unless plan.defer_failure.
Outcome transfer(
    Task& task, std::mutex& task_mu, const EngineCtx& ctx, const TransferPlan& plan,
    TransferFailure& failure) {
    const std::string& raw_url = plan.raw_url;
    const bool github_archive = plan.github_archive;
    const bool x_hls_playlist = plan.x_hls_playlist;
    const std::optional<std::string>& split_audio_url = plan.split_audio_url;
    const std::uint64_t max_request = plan.max_request;
    const std::uint32_t retries = plan.retries.value_or(ctx.retries);
    bool& fetch_failed = failure.fetch;
    fetch_failed = false;

    // Called with task_mu held.
    auto fail_locked = [&](std::string error) {
        failure.error = error;
        if (plan.defer_failure) return;
        task.status = Status::Error;
        task.error = std::move(error);
    };

    // A request cut short by pause() fails with an error, which must not replace the
    // Paused status that pause() has set.
    auto fail_or_pause = [&](const std::string& error) {
        std::lock_guard lock(task_mu);
        if (ctx.stop.stop_requested()) {
            task.status = Status::Paused;
            return Outcome::Paused;
        }
        fail_locked(error);
        return Outcome::Failed;
    };

    std::vector<Source> sources;
    {
        std::lock_guard lock(task_mu);
        sources = build_sources(task);
    }
    // Mirrors cannot stand in for the two streams of a split download.
    if (split_audio_url && sources.size() > 1) sources.resize(1);
    if (github_archive) {
        const auto origin = parse_url(raw_url);
        for (auto& source : sources) {
            const auto destination = parse_url(source.url);
            if (!origin || !destination || !same_origin(*origin, *destination)) {
                source.headers.clear();
                source.referer.reset();
            }
        }
    }

    std::string primary_error;

    for (std::size_t src_idx = 0; src_idx < sources.size(); ++src_idx) {
        fetch_failed = false;  // a mirror's local error is not the earlier source's fetch error
        if (ctx.stop.stop_requested()) {
            std::lock_guard lock(task_mu);
            task.status = Status::Paused;
            return Outcome::Paused;
        }
        const Source& src = sources[src_idx];
        const bool is_mirror = src.mirror.has_value();

        // Probe with retries
        Result<ProbeResult> probe_res = Result<ProbeResult>::err("not probed");
        for (std::uint32_t attempt = 0; attempt <= retries; ++attempt) {
            if (ctx.stop.stop_requested()) {
                std::lock_guard lock(task_mu);
                task.status = Status::Paused;
                return Outcome::Paused;
            }
            probe_res = probe_url(*ctx.http, src, ctx.proxy, ctx.stop);
            if (probe_res) break;
            if (!mirror_worthy(probe_res.error())) break;
            if (plan.no_retry_gone && http_gone_or_forbidden(probe_res.error())) break;
            if (attempt < retries) sleep_backoff(attempt, ctx.stop);
        }

        if (!probe_res) {
            if (!is_mirror) primary_error = probe_res.error();
            if (!mirror_worthy(probe_res.error())) {
                fetch_failed = true;
                return fail_or_pause(primary_error.empty() ? probe_res.error() : primary_error);
            }
            continue;
        }

        // A split download also probes the audio stream; the part file holds both.
        std::optional<std::uint64_t> split_at;
        if (split_audio_url) {
            Source audio_src = src;
            audio_src.url = *split_audio_url;
            Result<ProbeResult> audio_probe = Result<ProbeResult>::err("not probed");
            for (std::uint32_t attempt = 0; attempt <= retries; ++attempt) {
                if (ctx.stop.stop_requested()) break;
                audio_probe = probe_url(*ctx.http, audio_src, ctx.proxy, ctx.stop);
                if (audio_probe) break;
                if (!mirror_worthy(audio_probe.error())) break;
                if (attempt < retries) sleep_backoff(attempt, ctx.stop);
            }
            if (!audio_probe) {
                fetch_failed = true;
                return fail_or_pause(audio_probe.error());
            }
            ProbeResult& video_probe = probe_res.value();
            const ProbeResult& sound = audio_probe.value();
            if (!video_probe.total || !sound.total || *video_probe.total == 0 || *sound.total == 0 ||
                !video_probe.range || !sound.range) {
                return fail_or_pause(
                    "YouTube: the video and audio streams must have a known size and accept ranges");
            }
            split_at = *video_probe.total;
            video_probe.total = *video_probe.total + *sound.total;
            // Digests a server sent describe one stream, not the muxed output.
            video_probe.header_checksums.clear();
        }

        const ProbeResult& probe = probe_res.value();
        std::filesystem::path part_path;
        std::filesystem::path publish_path;
        std::uint32_t conns = 8;
        bool use_range = false;
        bool truncate_part = true;
        std::optional<std::uint64_t> total_size = probe.total;

        {
            std::lock_guard lock(task_mu);
            // Saved progress is only trusted when it tiles the file and no written cursor
            // lies beyond the bytes the part file actually holds.
            std::error_code part_ec;
            const std::uint64_t part_bytes =
                task.file_name.empty() ? 0 : std::filesystem::file_size(task.part_path(), part_ec);
            const bool has_partial =
                !task.file_name.empty() && !part_ec && task.resumable && task.total &&
                !task.segments.empty() && part_bytes <= *task.total &&
                verify_segment_layout(task.segments, *task.total) &&
                std::all_of(task.segments.begin(), task.segments.end(), [&](const Seg& seg) {
                    // An untouched later range has pos == start even beyond the current EOF.
                    return (seg.pos == seg.start || seg.pos <= part_bytes) &&
                           // In a split download no segment may span both streams.
                           (!split_at || seg.end <= *split_at || seg.start >= *split_at);
                });

            if (is_mirror) {
                if (!mirror_accepts(task.total, has_partial, probe)) {
                    task.append_log("mirror skipped due to size/range mismatch");
                    continue;
                }
            }

            // Determine filename if not set yet
            if (task.file_name.empty()) {
                std::string candidate;
                if (task.suggested_name && !task.suggested_name->empty()) {
                    candidate = sanitize_filename(*task.suggested_name);
                } else if (probe.disposition_name && !probe.disposition_name->empty()) {
                    candidate = sanitize_filename(*probe.disposition_name);
                } else {
                    candidate = name_from_url(probe.final_url);
                }
                auto resolved = resolve_conflict(task.dir, candidate, task.conflict);
                if (!resolved) {
                    fail_locked(resolved.error());
                    return Outcome::Failed;
                }
                task.file_name = resolved.value();
                if (!github_archive) {
                    // An X HLS playlist is the post's video, not an "other" file.
                    task.category =
                        x_hls_playlist && to_lower_ascii(task.file_name).ends_with(".m3u8")
                            ? Category::Video
                            : category_from_name(task.file_name);
                }
            }

            // Decide resume vs fresh start
            bool can_resume = has_partial && probe.range;
            if (can_resume && task.total != total_size) can_resume = false;
            if (can_resume && !is_mirror && task.etag && probe.etag && *task.etag != *probe.etag) {
                can_resume = false;
            }
            if (can_resume && !is_mirror && task.last_modified && probe.last_modified &&
                *task.last_modified != *probe.last_modified) {
                can_resume = false;
            }

            // Disk space precheck
            if (total_size) {
                if (const auto avail = free_space(task.dir)) {
                    // A fresh start rewrites everything; only a real resume needs less.
                    const std::uint64_t done = can_resume ? task.downloaded() : 0;
                    std::uint64_t needed = *total_size > done ? *total_size - done : 0;
                    // A split download writes the muxed copy beside the part file.
                    if (split_at) needed += *total_size;
                    if (needed > *avail) {
                        fail_locked("not enough disk space: need " + human_size(needed) +
                                     ", available " + human_size(*avail));
                        return Outcome::Failed;
                    }
                }
            }

            if (!can_resume) {
                task.total = total_size;
                task.resumable = probe.range;
                if (!is_mirror) {
                    task.etag = probe.etag;
                    task.last_modified = probe.last_modified;
                }
                task.final_url = probe.final_url;
                task.header_checksums = probe.header_checksums;
                if (total_size && probe.range && split_at) {
                    task.segments = plan_split_segments(*split_at, *total_size, task.connections);
                } else if (total_size && probe.range) {
                    task.segments = plan_segments(*total_size, task.connections);
                } else {
                    task.segments = {Seg::make(0, total_size.value_or(kUnknownEnd))};
                }
                truncate_part = true;
            } else {
                for (auto& s : task.segments) s.busy = false;
                truncate_part = false;
            }

            std::error_code ec;
            std::filesystem::create_directories(task.dir, ec);

            part_path = task.part_path();
            publish_path = task.final_path();
            conns = std::clamp(task.connections, 1U, kMaxConnections);
            use_range = task.resumable && total_size.has_value();
        }

        const std::uint32_t worker_count = use_range ? conns : 1U;
        PositionedFile file;
        if (auto open_res = file.open(part_path, truncate_part, worker_count > 1); !open_res) {
            std::lock_guard lock(task_mu);
            fail_locked(open_res.error());
            return Outcome::Failed;
        }

        // Launch worker threads
        std::atomic<bool> failed{false};
        std::atomic<bool> local_failed{false};  // the part file, not the server, failed
        std::mutex err_mu;
        std::string worker_err;
        std::stop_source worker_stop;

        std::stop_callback forward_stop(ctx.stop, [&] { worker_stop.request_stop(); });

        // Read size adapts per connection between 32 and 256 KiB. Each read costs a fixed
        // ~28 us in WinHTTP, so 32 KiB reads capped one connection near 750 MiB/s and cost
        // about a quarter of a core per 300 MiB/s. But a synchronous read returns only
        // once the buffer is full, so on a slow link a large buffer would delay progress
        // and pause: the size doubles while reads complete within 10 ms and halves when
        // one takes over 100 ms. Under a speed limit it stays at 32 KiB, as before, so the
        // limiter keeps pacing in small steps.
        constexpr std::size_t kReadMin = 32U * 1024U;
        constexpr std::size_t kReadMax = 256U * 1024U;
        auto limited = [&]() {
            return (ctx.task_limiter && ctx.task_limiter->rate() > 0) ||
                   (ctx.global_limiter && ctx.global_limiter->rate() > 0);
        };

        auto worker_fn = [&]() {
            std::vector<std::uint8_t> buf(kReadMax);
            std::size_t read_size = kReadMin;
            while (!worker_stop.stop_requested() && !failed.load(std::memory_order_acquire)) {
                std::optional<std::size_t> seg_idx;
                std::uint64_t cur_pos = 0;
                std::uint64_t cur_end = 0;
                {
                    std::lock_guard lock(task_mu);
                    seg_idx = claim_segment(task.segments, use_range);
                    if (seg_idx) {
                        cur_pos = task.segments[*seg_idx].pos;
                        cur_end = task.segments[*seg_idx].end;
                    }
                }
                if (!seg_idx) break;

                std::uint32_t attempt = 0;
                while (!worker_stop.stop_requested() && !failed.load(std::memory_order_acquire)) {
                    {
                        std::lock_guard lock(task_mu);
                        cur_pos = task.segments[*seg_idx].pos;
                        cur_end = task.segments[*seg_idx].end;
                    }
                    if (cur_pos >= cur_end) break;

                    // In a split download the audio stream starts at split_at of the
                    // part file; `base` maps part offsets to that stream's offsets.
                    const bool in_audio = split_at && cur_pos >= *split_at;
                    const std::uint64_t base = in_audio ? *split_at : 0;
                    HttpRequest req;
                    req.method = "GET";
                    req.url = in_audio ? *split_audio_url : src.url;
                    req.headers = src.headers;
                    req.user_agent = src.user_agent;
                    req.referer = src.referer;
                    req.cookie = src.cookie;
                    req.authorization = src.authorization;
                    if (!ctx.proxy.empty()) req.proxy = ctx.proxy;
                    if (use_range) {
                        // A capped request ends early; the segment's rest is asked for next.
                        std::uint64_t req_end = cur_end;
                        if (max_request != 0 && cur_end - cur_pos > max_request) {
                            req_end = cur_pos + max_request;
                        }
                        req.range = "bytes=" + std::to_string(cur_pos - base) + "-" +
                                    std::to_string(req_end - 1 - base);
                    }

                    auto resp = ctx.http->send(req, worker_stop.get_token());
                    if (!resp) {
                        if (worker_stop.stop_requested()) break;
                        if (++attempt > retries) {
                            std::lock_guard el(err_mu);
                            if (worker_err.empty()) worker_err = resp.error();
                            failed.store(true, std::memory_order_release);
                            worker_stop.request_stop();
                            break;
                        }
                        sleep_backoff(attempt, worker_stop.get_token());
                        continue;
                    }

                    auto& r = resp.value();
                    if (!r.is_success()) {
                        const std::string err =
                            "http " + std::to_string(r.status_code) + " " + r.reason_phrase;
                        if (is_permanent_http_error(r.status_code) || ++attempt > retries) {
                            std::lock_guard el(err_mu);
                            if (worker_err.empty()) worker_err = err;
                            failed.store(true, std::memory_order_release);
                            worker_stop.request_stop();
                            break;
                        }
                        sleep_backoff(attempt, worker_stop.get_token());
                        continue;
                    }

                    if (use_range && r.status_code != 206) {
                        std::lock_guard el(err_mu);
                        if (worker_err.empty()) worker_err = "the file changed on the server";
                        failed.store(true, std::memory_order_release);
                        worker_stop.request_stop();
                        break;
                    }
                    if (use_range) {
                        // The body is written at cur_pos, so the server must send the range
                        // that starts there (it may send less than asked; the rest is
                        // requested again) of a representation of the probed size.
                        const auto cr_headers = r.all_headers("content-range");
                        const auto cr = cr_headers.size() == 1 ? parse_content_range(cr_headers[0])
                                                               : std::optional<ContentRange>{};
                        std::optional<std::uint64_t> stream_total = total_size;
                        if (split_at && total_size) {
                            stream_total = in_audio ? *total_size - *split_at : *split_at;
                        }
                        std::string bad_range;
                        if (cr && cr->total && stream_total && *cr->total != *stream_total) {
                            bad_range = "the file changed on the server";
                        } else if (!cr || cr->start != cur_pos - base || cr->end + base >= cur_end) {
                            bad_range = "http error: unexpected Content-Range in a ranged response";
                        }
                        if (!bad_range.empty()) {
                            std::lock_guard el(err_mu);
                            if (worker_err.empty()) worker_err = bad_range;
                            failed.store(true, std::memory_order_release);
                            worker_stop.request_stop();
                            break;
                        }
                    }

                    bool progressed = false;
                    bool stream_error = false;
                    std::string stream_err_msg;

                    while (!worker_stop.stop_requested() && !failed.load(std::memory_order_acquire)) {
                        std::uint64_t live_end = 0;
                        {
                            std::lock_guard lock(task_mu);
                            live_end = task.segments[*seg_idx].end;
                        }
                        if (cur_pos >= live_end) break;

                        if (limited()) read_size = kReadMin;
                        std::size_t to_read = read_size;
                        if (live_end != kUnknownEnd) {
                            const std::uint64_t rem = live_end - cur_pos;
                            if (rem < to_read) to_read = static_cast<std::size_t>(rem);
                        }
                        const auto read_start = std::chrono::steady_clock::now();
                        auto rd = r.body->read(
                            std::span<std::uint8_t>(buf.data(), to_read), worker_stop.get_token());
                        const auto read_time = std::chrono::steady_clock::now() - read_start;
                        if (rd && rd.value() == to_read && to_read == read_size &&
                            read_time < std::chrono::milliseconds(10)) {
                            read_size = std::min(read_size * 2, kReadMax);
                        } else if (read_time > std::chrono::milliseconds(100)) {
                            read_size = std::max(read_size / 2, kReadMin);
                        }
                        if (!rd) {
                            stream_error = true;
                            stream_err_msg = rd.error();
                            break;
                        }
                        const std::size_t n = rd.value();
                        if (n == 0) {
                            if (live_end == kUnknownEnd) {
                                std::lock_guard lock(task_mu);
                                task.segments[*seg_idx].end = cur_pos;
                                task.total = cur_pos;
                                break;
                            }
                            // The body ended before the bytes this segment still needs.
                            // After some bytes of a ranged response that is a shorter range
                            // than requested (allowed): the rest is requested again at once.
                            // Otherwise it is a failed read, retried with backoff and counted
                            // against the retry limit: a server answering with an empty
                            // body used to be re-requested in a tight loop forever, and
                            // without Range the next response (which starts at byte 0) was
                            // written at cur_pos. The retry now restarts at byte 0.
                            if (use_range && progressed) break;
                            stream_error = true;
                            stream_err_msg = "network error: connection closed before the expected end of data";
                            break;
                        }

                        if (ctx.task_limiter && ctx.global_limiter) {
                            if (!RateLimiter::acquire_dual(
                                    *ctx.task_limiter, *ctx.global_limiter, n, worker_stop.get_token())) {
                                break;
                            }
                        } else if (ctx.task_limiter) {
                            if (!ctx.task_limiter->acquire(n, worker_stop.get_token())) break;
                        } else if (ctx.global_limiter) {
                            if (!ctx.global_limiter->acquire(n, worker_stop.get_token())) break;
                        }

                        auto wr = file.write_at(cur_pos, std::span<const std::uint8_t>(buf.data(), n));
                        if (!wr) {
                            local_failed.store(true, std::memory_order_release);
                            std::lock_guard el(err_mu);
                            if (worker_err.empty()) worker_err = wr.error();
                            failed.store(true, std::memory_order_release);
                            worker_stop.request_stop();
                            break;
                        }

                        cur_pos += n;
                        progressed = true;
                        {
                            std::lock_guard lock(task_mu);
                            task.segments[*seg_idx].pos = cur_pos;
                        }
                    }

                    if (worker_stop.stop_requested() || failed.load(std::memory_order_acquire)) {
                        break;
                    }

                    if (stream_error) {
                        if (use_range && progressed) attempt = 0;
                        if (!use_range) {
                            std::lock_guard lock(task_mu);
                            task.segments[*seg_idx].pos = task.segments[*seg_idx].start;
                        }
                        if (++attempt > retries) {
                            std::lock_guard el(err_mu);
                            if (worker_err.empty()) worker_err = stream_err_msg;
                            failed.store(true, std::memory_order_release);
                            worker_stop.request_stop();
                            break;
                        }
                        // The retry starts at byte zero when Range was ignored.
                        // Drop any bytes beyond the new response's eventual EOF.
                        if (!use_range) {
                            if (auto reset = file.open(part_path, true, false); !reset) {
                                local_failed.store(true, std::memory_order_release);
                                std::lock_guard el(err_mu);
                                if (worker_err.empty()) worker_err = reset.error();
                                failed.store(true, std::memory_order_release);
                                worker_stop.request_stop();
                                break;
                            }
                        }
                        sleep_backoff(attempt, worker_stop.get_token());
                        continue;
                    }
                    break;
                }

                std::lock_guard lock(task_mu);
                task.segments[*seg_idx].busy = false;
            }
        };

        {
            std::vector<std::jthread> workers;
            workers.reserve(worker_count);
            for (std::uint32_t i = 0; i < worker_count; ++i) {
                workers.emplace_back(worker_fn);
            }
        }

        file.sync_and_close();

        if (ctx.stop.stop_requested()) {
            std::lock_guard lock(task_mu);
            task.status = Status::Paused;
            return Outcome::Paused;
        }

        if (failed.load(std::memory_order_acquire)) {
            fetch_failed = !local_failed.load(std::memory_order_acquire);
            if (!is_mirror) primary_error = worker_err;
            if (mirror_worthy(worker_err) && src_idx + 1 < sources.size()) {
                continue;
            }
            std::lock_guard lock(task_mu);
            fail_locked(primary_error.empty() ? worker_err : primary_error);
            return Outcome::Failed;
        }

        // Verify segment coverage
        {
            std::lock_guard lock(task_mu);
            if (task.total) {
                if (auto cov = verify_segment_coverage(task.segments, *task.total); !cov) {
                    fetch_failed = true;  // the server sent less than it announced
                    fail_locked(cov.error());
                    return Outcome::Failed;
                }
            }
            task.status = Status::Verifying;
        }

        // A split download is muxed into a second file, which is then what gets verified
        // and published; the part file stays until then, so a pause during the mux keeps
        // the downloaded streams.
        std::filesystem::path output_path = part_path;
        if (split_at && total_size) {
            {
                std::lock_guard lock(task_mu);
                task.append_log("muxing the video and audio streams");
                output_path = task.dir / (task.display_name() + ".mux.part");
            }
            auto muxed = protocols::mp4mux::mux(
                {part_path, 0, *split_at}, {part_path, *split_at, *total_size - *split_at},
                output_path, ctx.stop);
            if (!muxed) return fail_or_pause(muxed.error());
        }

        // Verify the bytes just written while an existing destination is still intact,
        // then publish with one rename (which replaces the destination in Overwrite mode).
        std::error_code ec;
        Verification ver = verify_file(
            output_path, task, task_mu, *ctx.http, ctx.auto_verify, ctx.proxy, ctx.stop);
        if (ver.state == VerifyState::Failed) {
            std::filesystem::remove(output_path, ec);
            std::lock_guard lock(task_mu);
            task.verification = ver;
            fail_locked(ver.note.empty() ? "verification failed" : ver.note);
            return Outcome::Failed;
        }

        std::filesystem::rename(output_path, publish_path, ec);
        if (ec) {
            std::lock_guard lock(task_mu);
            fail_locked("failed to finalize file: " + ec.message());
            return Outcome::Failed;
        }
        if (output_path != part_path) std::filesystem::remove(part_path, ec);

        {
            std::lock_guard lock(task_mu);
            task.verification = ver;
            task.status = Status::Completed;
            task.error.reset();
        }
        return Outcome::Completed;
    }

    fetch_failed = true;
    return fail_or_pause(primary_error.empty() ? "all download sources failed" : primary_error);
}

// Tries an X video's variants, best first. A variant that cannot be fetched (an HTTP,
// network or media error) gives way to the next one; a pause, a local error (disk space,
// an existing file, the file system) or a failed verification ends the run, and so does
// the last variant's failure, whose error the task keeps. The task shows no error until
// then, so a pause between two variants still applies. The first variant gets ctx.retries;
// a later one at most one retry, and none for a 403, 404 or 410.
Outcome download_x_variants(
    Task& task, std::mutex& task_mu, const EngineCtx& ctx, TransferPlan plan,
    const protocols::sites::XResolved& video) {
    std::vector<protocols::sites::XVariant> variants = video.variants;
    if (variants.empty()) {
        variants.push_back({video.url, video.is_hls ? "HLS" : "MP4", video.bitrate, video.is_hls});
    }
    auto own_name = [&](bool hls) { return video.title.value_or("") + (hls ? ".m3u8" : ".mp4"); };
    auto names_playlist = [](const std::string& name) { return to_lower_ascii(name).ends_with(".m3u8"); };
    // A name this resolution chose (now or in an earlier run of the task) follows the
    // variant's type. A name the user chose stays, and only variants of its type are tried:
    // a playlist is not saved as "clip.mp4", nor a video as "clip.m3u8".
    bool renameable = false;
    {
        std::lock_guard lock(task_mu);
        if (!task.suggested_name && video.title) {
            task.suggested_name = own_name(variants.front().is_hls);
            task.category = Category::Video;  // an HLS playlist is still the post's video
        }
        renameable = !task.suggested_name ||
                     (video.title && (task.suggested_name == own_name(false) ||
                                      task.suggested_name == own_name(true)));
        if (!renameable) {
            const bool playlist_name = names_playlist(*task.suggested_name);
            std::vector<protocols::sites::XVariant> kept;
            for (auto& v : variants) {
                if (v.is_hls == playlist_name) {
                    kept.push_back(std::move(v));
                } else {
                    task.append_log("X: " + v.label + " skipped: the file name " + *task.suggested_name +
                                    (playlist_name ? " is for a playlist" : " is not for a playlist"));
                }
            }
            // With nothing of the name's type the old behaviour stands: the first variant.
            if (kept.empty()) kept.push_back(std::move(variants.front()));
            variants = std::move(kept);
        }
    }

    plan.defer_failure = true;
    for (std::size_t i = 0; i < variants.size(); ++i) {
        const auto& variant = variants[i];
        {
            std::lock_guard lock(task_mu);
            if (ctx.stop.stop_requested()) {
                task.status = Status::Paused;
                return Outcome::Paused;
            }
            task.resolved_url = variant.url;
            task.append_log("X: " + variant.label);
            // Nothing of another variant belongs to this one: with no saved progress the
            // transfer truncates the part file and starts at byte 0. (In a new run the
            // saved progress of the same variant is kept, and resumed when it still fits.)
            auto drop_progress = [&] {
                task.segments.clear();
                task.total.reset();
                task.resumable = false;
                task.etag.reset();
                task.last_modified.reset();
                task.final_url.reset();
                task.header_checksums.clear();
                task.verification.reset();
            };
            if (i > 0) {
                drop_progress();
                task.status = Status::Downloading;
            }
            // Also on a new run of the task: an earlier one may have fallen back to the
            // playlist and left its name.
            const bool wrong_type =
                (video.title && task.suggested_name && names_playlist(*task.suggested_name) != variant.is_hls) ||
                (!task.file_name.empty() && names_playlist(task.file_name) != variant.is_hls);
            if (renameable && wrong_type) {
                std::error_code ec;
                if (!task.file_name.empty()) std::filesystem::remove(task.part_path(), ec);
                task.file_name.clear();
                drop_progress();
                if (video.title) task.suggested_name = own_name(variant.is_hls);
            }
        }
        plan.x_hls_playlist = variant.is_hls;
        if (i > 0) {
            plan.retries = std::min<std::uint32_t>(ctx.retries, 1);
            plan.no_retry_gone = true;
        }
        TransferFailure failure;
        const Outcome outcome = transfer(task, task_mu, ctx, plan, failure);
        if (outcome != Outcome::Failed) return outcome;
        std::string note;
        {
            std::lock_guard lock(task_mu);
            if (ctx.stop.stop_requested()) {
                task.status = Status::Paused;
                return Outcome::Paused;
            }
            if (!failure.fetch || i + 1 == variants.size()) {
                task.status = Status::Error;
                task.error = failure.error.empty() ? "download failed" : failure.error;
                return Outcome::Failed;
            }
            note = "X: " + variant.label + " failed (" + failure.error + "); trying " + variants[i + 1].label;
            task.append_log(note);
        }
        if (ctx.on_notice) ctx.on_notice(note);
    }
    return Outcome::Failed;  // not reached: the last variant returns above
}

}  // namespace

}  // namespace dlcore
