#pragma once

#include "dlcore/util.hpp"

#include <cstdint>
#include <filesystem>
#include <stop_token>

namespace dlcore::protocols::mp4mux {

// One fragmented MP4 stream stored at [offset, offset + length) of a file. A YouTube
// split download keeps its video and audio streams side by side in one part file.
struct Input {
    std::filesystem::path path;
    std::uint64_t offset{0};
    std::uint64_t length{0};
};

// Mux a fragmented video-only and a fragmented audio-only MP4 (YouTube DASH style) into
// one fragmented MP4 at `out`: the video ftyp, a rebuilt moov holding both tracks (ids
// 1 and 2), then every moof+mdat pair copied intact and interleaved by decode time.
// sidx, mfra and other top-level boxes are dropped; media data is streamed, never held
// in memory. A partial output is removed on failure or cancellation. Errors start with
// "mp4 mux: "; inputs without an mvex box fail with "mp4 mux: input is not fragmented".
[[nodiscard]] Result<void> mux(
    const Input& video, const Input& audio, const std::filesystem::path& out,
    std::stop_token stop = {});

}  // namespace dlcore::protocols::mp4mux
