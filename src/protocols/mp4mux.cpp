#include "dlcore/protocols/mp4mux.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A port of the upstream Downloader's in-process ISO-BMFF muxer (mp4mux.rs).

namespace dlcore::protocols::mp4mux {

namespace {

constexpr std::uint64_t kFtypLimit = 1ULL << 20;
constexpr std::uint64_t kMoovLimit = 64ULL << 20;
constexpr std::uint64_t kMoofLimit = 16ULL << 20;
constexpr std::size_t kCopyChunk = 256U << 10;

struct MuxError {
    std::string message;
};

[[noreturn]] void fail(std::string message) {
    throw MuxError{"mp4 mux: " + std::move(message)};
}

// 128-bit intermediates for timescale arithmetic (GCC and Clang).
__extension__ typedef unsigned __int128 u128;
__extension__ typedef __int128 i128;

using Bytes = std::vector<std::uint8_t>;
using Kind = std::array<char, 4>;

// A box inside an in-memory buffer: [start, end) is the whole box, body its payload.
struct Bx {
    Kind kind{};
    std::size_t start{0};
    std::size_t body{0};
    std::size_t end{0};
};

bool is(const Kind& kind, const char (&tag)[5]) noexcept {
    return std::memcmp(kind.data(), tag, 4) == 0;
}

std::string name(const Kind& kind) { return std::string(kind.data(), kind.size()); }

void need_bytes(const Bytes& buf, std::size_t at, std::size_t n) {
    if (at > buf.size() || n > buf.size() - at) fail("truncated box");
}

std::uint32_t u32_at(const Bytes& buf, std::size_t at) {
    need_bytes(buf, at, 4);
    return (static_cast<std::uint32_t>(buf[at]) << 24) |
           (static_cast<std::uint32_t>(buf[at + 1]) << 16) |
           (static_cast<std::uint32_t>(buf[at + 2]) << 8) | static_cast<std::uint32_t>(buf[at + 3]);
}

std::uint64_t u64_at(const Bytes& buf, std::size_t at) {
    need_bytes(buf, at, 8);
    return (static_cast<std::uint64_t>(u32_at(buf, at)) << 32) | u32_at(buf, at + 4);
}

Kind kind_at(const Bytes& buf, std::size_t at) {
    need_bytes(buf, at, 4);
    Kind kind{};
    std::memcpy(kind.data(), buf.data() + at, 4);
    return kind;
}

// Version byte of a full box whose payload starts at `at`.
bool version1(const Bytes& buf, std::size_t at) noexcept { return at < buf.size() && buf[at] == 1; }

void put_u32(Bytes& buf, std::size_t at, std::uint32_t v) {
    need_bytes(buf, at, 4);
    for (int i = 0; i < 4; ++i) buf[at + i] = static_cast<std::uint8_t>(v >> (24 - 8 * i));
}

void put_u64(Bytes& buf, std::size_t at, std::uint64_t v) {
    need_bytes(buf, at, 8);
    for (int i = 0; i < 8; ++i) buf[at + i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
}

void append_u32(Bytes& out, std::uint32_t v) {
    std::array<std::uint8_t, 4> b{};
    for (std::size_t i = 0; i < b.size(); ++i) b[i] = static_cast<std::uint8_t>(v >> (24 - 8 * i));
    out.insert(out.end(), b.begin(), b.end());
}

void append_u64(Bytes& out, std::uint64_t v) {
    append_u32(out, static_cast<std::uint32_t>(v >> 32));
    append_u32(out, static_cast<std::uint32_t>(v));
}

// The boxes in buf[from, to). Size 0 extends to `to`; size 1 uses a 64-bit size.
std::vector<Bx> boxes(const Bytes& buf, std::size_t from, std::size_t to) {
    std::vector<Bx> out;
    std::size_t pos = from;
    while (pos < to) {
        const std::uint64_t small = u32_at(buf, pos);
        const Kind kind = kind_at(buf, pos + 4);
        std::uint64_t size = small;
        std::size_t header = 8;
        if (small == 0) {
            size = to - pos;
        } else if (small == 1) {
            size = u64_at(buf, pos + 8);
            header = 16;
        }
        if (size < header || size > to - pos) fail("invalid " + name(kind) + " box size");
        out.push_back(Bx{kind, pos, pos + header, pos + static_cast<std::size_t>(size)});
        pos += static_cast<std::size_t>(size);
    }
    return out;
}

std::vector<Bx> children(const Bytes& buf, const Bx& parent) {
    return boxes(buf, parent.body, parent.end);
}

std::optional<Bx> child(const Bytes& buf, const Bx& parent, const char (&tag)[5]) {
    for (const auto& b : children(buf, parent)) {
        if (is(b.kind, tag)) return b;
    }
    return std::nullopt;
}

Bx need(const Bytes& buf, const Bx& parent, const char (&tag)[5], const std::string& label) {
    if (auto b = child(buf, parent, tag)) return *b;
    fail(label + " input has no " + std::string(tag, 4) + " box");
}

std::uint64_t rescale(std::uint64_t value, std::uint32_t from, std::uint32_t to) {
    if (from == 0 || to == 0) fail("zero timescale");
    const u128 scaled = (static_cast<u128>(value) * to + from / 2) / from;
    if (scaled > std::numeric_limits<std::uint64_t>::max()) fail("duration overflow");
    return static_cast<std::uint64_t>(scaled);
}

// Write `value` into a version-dependent 32/64-bit field.
void put_duration(Bytes& buf, std::size_t at, bool wide, std::uint64_t value) {
    if (wide) {
        put_u64(buf, at, value);
        return;
    }
    if (value > std::numeric_limits<std::uint32_t>::max()) fail("duration overflow");
    put_u32(buf, at, static_cast<std::uint32_t>(value));
}

// One moof and its directly following mdat, at offsets inside the input region.
struct Frag {
    std::uint64_t moof{0};
    std::uint64_t moof_size{0};
    std::uint64_t mdat_size{0};
    std::uint64_t mdat_header{0};
    // The mdat had size 0 (to the end of the stream) and needs an explicit size.
    bool open_ended{false};
    std::uint64_t time{0};
};

// Per-fragment timing read during the scan, resolved once trex is known.
struct Timing {
    std::optional<std::uint64_t> tfdt;
    std::uint64_t explicit_sum{0};
    std::uint64_t defaulted{0};
    std::optional<std::uint32_t> tfhd_default;
};

// Reads one stream: a byte region of a file.
class Reader {
public:
    Reader(const Input& in, const std::string& label) : base_(in.offset), length_(in.length) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(in.path, ec);
        if (ec) fail("cannot open " + label + " input: " + ec.message());
        if (in.offset > size || in.length > size - in.offset) {
            fail(label + " input is shorter than expected");
        }
        file_.open(in.path, std::ios::binary);
        if (!file_) fail("cannot open " + label + " input");
    }

    [[nodiscard]] std::uint64_t length() const noexcept { return length_; }

    void seek(std::uint64_t at) {
        if (at > length_) fail("read past the end of the input");
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(base_ + at));
        if (!file_) fail("read error");
    }

    void read(std::uint8_t* dst, std::size_t n) {
        file_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(n));
        if (file_.gcount() != static_cast<std::streamsize>(n)) fail("read error");
    }

    Bytes read_at(std::uint64_t at, std::uint64_t n) {
        if (at > length_ || n > length_ - at) fail("read past the end of the input");
        seek(at);
        Bytes buf(static_cast<std::size_t>(n));
        if (n != 0) read(buf.data(), buf.size());
        return buf;
    }

private:
    std::ifstream file_;
    std::uint64_t base_;
    std::uint64_t length_;
};

struct TopBox {
    Kind kind{};
    std::uint64_t size{0};
    std::uint64_t header{0};
    bool open{false};
};

TopBox file_header(Reader& file, std::uint64_t at) {
    const std::uint64_t len = file.length();
    if (len - at < 8) fail("truncated top-level box");
    const Bytes head = file.read_at(at, 8);
    TopBox box;
    box.kind = kind_at(head, 4);
    const std::uint32_t small = u32_at(head, 0);
    box.header = 8;
    if (small == 0) {
        box.size = len - at;
        box.open = true;
    } else if (small == 1) {
        if (len - at < 16) fail("truncated top-level box");
        box.size = u64_at(file.read_at(at + 8, 8), 0);
        box.header = 16;
    } else {
        box.size = small;
    }
    if (box.size < box.header || box.size > len - at) {
        fail("invalid " + name(box.kind) + " box size");
    }
    return box;
}

Bytes read_box(Reader& file, std::uint64_t at, std::uint64_t size, std::uint64_t limit) {
    if (size > limit) fail("metadata box is too large");
    return file.read_at(at, size);
}

// The single track fragment of a moof and its timing.
Timing timing(const Bytes& moof) {
    const auto all = boxes(moof, 0, moof.size());
    if (all.empty()) fail("empty moof");
    const auto kids = children(moof, all.front());
    if (std::none_of(kids.begin(), kids.end(), [](const Bx& b) { return is(b.kind, "mfhd"); })) {
        fail("moof has no mfhd box");
    }
    std::vector<Bx> trafs;
    for (const auto& b : kids) {
        if (is(b.kind, "traf")) trafs.push_back(b);
    }
    if (trafs.size() != 1) fail("fragments with multiple or no track fragments are not supported");
    const Bx traf = trafs.front();

    Timing t;
    const Bx tfhd = need(moof, traf, "tfhd", "fragment");
    const std::uint32_t tfhd_flags = u32_at(moof, tfhd.body) & 0xFFFFFFU;
    std::size_t at = tfhd.body + 8;
    if (tfhd_flags & 0x1U) at += 8;
    if (tfhd_flags & 0x2U) at += 4;
    if (tfhd_flags & 0x8U) t.tfhd_default = u32_at(moof, at);

    for (const auto& b : children(moof, traf)) {
        if (is(b.kind, "tfdt")) {
            t.tfdt = version1(moof, b.body) ? u64_at(moof, b.body + 4)
                                            : static_cast<std::uint64_t>(u32_at(moof, b.body + 4));
        } else if (is(b.kind, "trun")) {
            const std::uint32_t flags = u32_at(moof, b.body) & 0xFFFFFFU;
            const std::uint32_t count = u32_at(moof, b.body + 4);
            if ((flags & 0x100U) == 0) {
                t.defaulted += count;
                continue;
            }
            std::size_t pos = b.body + 8;
            if (flags & 0x1U) pos += 4;
            if (flags & 0x4U) pos += 4;
            std::size_t stride = 0;
            for (const std::uint32_t bit : {0x100U, 0x200U, 0x400U, 0x800U}) {
                if (flags & bit) stride += 4;
            }
            for (std::size_t i = 0; i < count; ++i) {
                t.explicit_sum += u32_at(moof, pos + i * stride);
            }
        }
    }
    return t;
}

void check_stop(const std::stop_token& stop) {
    if (stop.stop_requested()) fail("cancelled");
}

class Stream {
public:
    Stream(const Input& in, std::string label, const std::stop_token& stop)
        : label_(std::move(label)), file_(in, label_) {
        std::optional<Bytes> ftyp;
        std::optional<Bytes> moov;
        std::vector<Frag> frags;
        std::vector<Timing> timings;
        std::optional<std::pair<Frag, Timing>> pending;
        bool stray = false;
        const std::uint64_t len = file_.length();
        std::uint64_t pos = 0;
        while (pos < len) {
            check_stop(stop);
            const TopBox box = file_header(file_, pos);
            if (pending && !is(box.kind, "mdat")) fail(label_ + " input has a moof without mdat");
            if (is(box.kind, "ftyp") && !ftyp) {
                ftyp = read_box(file_, pos, box.size, kFtypLimit);
            } else if (is(box.kind, "moov") && !moov) {
                moov = read_box(file_, pos, box.size, kMoovLimit);
            } else if (is(box.kind, "moof")) {
                const Bytes bytes = read_box(file_, pos, box.size, kMoofLimit);
                Frag frag;
                frag.moof = pos;
                frag.moof_size = box.size;
                pending.emplace(frag, timing(bytes));
            } else if (is(box.kind, "mdat")) {
                if (pending) {
                    Frag frag = pending->first;
                    frag.mdat_size = box.size;
                    frag.mdat_header = box.header;
                    frag.open_ended = box.open;
                    frags.push_back(frag);
                    timings.push_back(pending->second);
                    pending.reset();
                } else {
                    stray = true;
                }
            }
            // sidx, mfra, styp, free, emsg and anything else are dropped.
            pos += box.size;
        }
        if (pending) fail(label_ + " input has a moof without mdat");
        if (!moov) fail(label_ + " input has no moov box");
        ftyp_ = std::move(ftyp);
        moov_ = std::move(*moov);
        parse();
        if (stray) fail(label_ + " input has media data outside fragments");
        resolve_times(std::move(frags), timings);
    }

    [[nodiscard]] const std::string& label() const noexcept { return label_; }
    [[nodiscard]] std::uint32_t movie_scale() const noexcept { return movie_scale_; }
    [[nodiscard]] std::uint32_t media_scale() const noexcept { return media_scale_; }
    [[nodiscard]] std::uint64_t duration() const noexcept { return duration_; }
    [[nodiscard]] const std::vector<Frag>& frags() const noexcept { return frags_; }
    [[nodiscard]] const Bytes& moov() const noexcept { return moov_; }
    [[nodiscard]] const Bx& mvhd() const noexcept { return mvhd_; }
    [[nodiscard]] const std::vector<Bx>& others() const noexcept { return others_; }
    std::optional<Bytes>& ftyp() noexcept { return ftyp_; }
    Reader& file() noexcept { return file_; }

    // A copy of this stream's trak with a new track id and, when `scale` is given,
    // durations rescaled from this stream's movie timescale to `scale`.
    [[nodiscard]] Bytes trak(std::uint32_t id, std::optional<std::uint32_t> scale) const {
        Bytes out(moov_.begin() + static_cast<std::ptrdiff_t>(trak_.start),
                  moov_.begin() + static_cast<std::ptrdiff_t>(trak_.end));
        const std::size_t shift = trak_.start;
        const Bx trak{trak_.kind, 0, trak_.body - shift, trak_.end - shift};
        const Bx tkhd = need(out, trak, "tkhd", label_);
        const bool wide = version1(out, tkhd.body);
        const std::size_t id_at = tkhd.body + (wide ? 20 : 12);
        const std::size_t duration_at = tkhd.body + (wide ? 28 : 20);
        put_u32(out, id_at, id);
        if (!scale) return out;
        const std::uint32_t from = movie_scale_;
        const std::uint64_t duration =
            wide ? u64_at(out, duration_at) : static_cast<std::uint64_t>(u32_at(out, duration_at));
        put_duration(out, duration_at, wide, rescale(duration, from, *scale));
        if (const auto edts = child(out, trak, "edts")) {
            if (const auto elst = child(out, *edts, "elst")) {
                const bool elst_wide = version1(out, elst->body);
                const std::size_t count = u32_at(out, elst->body + 4);
                const std::size_t entry = elst_wide ? 20 : 12;
                for (std::size_t i = 0; i < count; ++i) {
                    const std::size_t at = elst->body + 8 + i * entry;
                    const std::uint64_t segment =
                        elst_wide ? u64_at(out, at) : static_cast<std::uint64_t>(u32_at(out, at));
                    put_duration(out, at, elst_wide, rescale(segment, from, *scale));
                }
            }
        }
        return out;
    }

    [[nodiscard]] Bytes trex(std::uint32_t id) const {
        Bytes out(moov_.begin() + static_cast<std::ptrdiff_t>(trex_.start),
                  moov_.begin() + static_cast<std::ptrdiff_t>(trex_.end));
        put_u32(out, trex_.body - trex_.start + 4, id);
        return out;
    }

private:
    void parse() {
        const auto top = boxes(moov_, 0, moov_.size());
        if (top.empty()) fail("empty moov");
        const Bx root = top.front();
        const auto kids = children(moov_, root);
        const auto mvex = std::find_if(kids.begin(), kids.end(), [](const Bx& b) { return is(b.kind, "mvex"); });
        if (mvex == kids.end()) fail("input is not fragmented");
        mvhd_ = need(moov_, root, "mvhd", label_);
        std::vector<Bx> traks;
        for (const auto& b : kids) {
            if (is(b.kind, "trak")) traks.push_back(b);
        }
        if (traks.size() != 1) fail(label_ + " input must have exactly one track");
        trak_ = traks.front();
        trex_ = need(moov_, *mvex, "trex", label_);
        const bool wide = version1(moov_, mvhd_.body);
        movie_scale_ = u32_at(moov_, mvhd_.body + (wide ? 20 : 12));
        duration_ = wide ? u64_at(moov_, mvhd_.body + 24)
                         : static_cast<std::uint64_t>(u32_at(moov_, mvhd_.body + 16));
        if (const auto mehd = child(moov_, *mvex, "mehd")) {
            const std::uint64_t fragment = version1(moov_, mehd->body)
                                               ? u64_at(moov_, mehd->body + 4)
                                               : static_cast<std::uint64_t>(u32_at(moov_, mehd->body + 4));
            duration_ = std::max(duration_, fragment);
        }
        const Bx mdia = need(moov_, trak_, "mdia", label_);
        const Bx mdhd = need(moov_, mdia, "mdhd", label_);
        media_scale_ = u32_at(moov_, mdhd.body + (version1(moov_, mdhd.body) ? 20 : 12));
        const Bx hdlr = need(moov_, mdia, "hdlr", label_);
        const Kind handler = kind_at(moov_, hdlr.body + 8);
        if (!is(handler, label_ == "video" ? "vide" : "soun")) {
            fail(label_ + " input has no " + label_ + " track");
        }
        for (const auto& b : kids) {
            if (!is(b.kind, "mvhd") && !is(b.kind, "trak") && !is(b.kind, "mvex")) others_.push_back(b);
        }
    }

    // Resolve fragment decode times and extend the duration to the last sample.
    void resolve_times(std::vector<Frag> frags, const std::vector<Timing>& timings) {
        const std::uint64_t trex_default = u32_at(moov_, trex_.body + 12);
        std::uint64_t next = 0;
        std::uint64_t end = 0;
        constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
        for (std::size_t i = 0; i < frags.size(); ++i) {
            const Timing& t = timings[i];
            const std::uint64_t def = t.tfhd_default ? *t.tfhd_default : trex_default;
            if (def != 0 && t.defaulted > kMax / def) fail("duration overflow");
            const std::uint64_t defaulted = t.defaulted * def;
            if (defaulted > kMax - t.explicit_sum) fail("duration overflow");
            const std::uint64_t length = defaulted + t.explicit_sum;
            frags[i].time = t.tfdt.value_or(next);
            if (frags[i].time > kMax - length) fail("duration overflow");
            next = frags[i].time + length;
            end = std::max(end, next);
        }
        duration_ = std::max(duration_, rescale(end, media_scale_, movie_scale_));
        frags_ = std::move(frags);
    }

    std::string label_;
    Reader file_;
    std::optional<Bytes> ftyp_;
    Bytes moov_;
    Bx mvhd_{};
    Bx trak_{};
    Bx trex_{};
    std::vector<Bx> others_;
    std::uint32_t movie_scale_{0};
    std::uint32_t media_scale_{0};
    std::uint64_t duration_{0};
    std::vector<Frag> frags_;
};

Bytes make_box(const char (&tag)[5], std::initializer_list<const Bytes*> parts) {
    std::size_t size = 8;
    for (const Bytes* p : parts) size += p->size();
    if (size > std::numeric_limits<std::uint32_t>::max()) fail("moov is too large");
    Bytes out;
    out.reserve(size);
    append_u32(out, static_cast<std::uint32_t>(size));
    out.insert(out.end(), tag, tag + 4);
    for (const Bytes* p : parts) out.insert(out.end(), p->begin(), p->end());
    return out;
}

Bytes build_moov(const Stream& video, const Stream& audio) {
    const std::uint32_t scale = video.movie_scale();
    const std::uint64_t duration =
        std::max(video.duration(), rescale(audio.duration(), audio.movie_scale(), scale));
    const Bx& vm = video.mvhd();
    Bytes mvhd(video.moov().begin() + static_cast<std::ptrdiff_t>(vm.start),
               video.moov().begin() + static_cast<std::ptrdiff_t>(vm.end));
    const std::size_t body = vm.body - vm.start;
    const bool wide = version1(mvhd, body);
    put_duration(mvhd, body + (wide ? 24 : 16), wide, duration);
    if (mvhd.size() < 4) fail("short mvhd");
    put_u32(mvhd, mvhd.size() - 4, 3);  // next_track_ID

    Bytes mehd_body;
    if (duration <= std::numeric_limits<std::uint32_t>::max()) {
        append_u32(mehd_body, 0);
        append_u32(mehd_body, static_cast<std::uint32_t>(duration));
    } else {
        append_u32(mehd_body, 0x01000000U);
        append_u64(mehd_body, duration);
    }
    const Bytes mehd = make_box("mehd", {&mehd_body});
    const Bytes video_trex = video.trex(1);
    const Bytes audio_trex = audio.trex(2);
    const Bytes mvex = make_box("mvex", {&mehd, &video_trex, &audio_trex});
    const Bytes video_trak = video.trak(1, std::nullopt);
    const Bytes audio_trak = audio.trak(2, scale);

    std::vector<Bytes> others;
    for (const auto& b : video.others()) {
        others.emplace_back(video.moov().begin() + static_cast<std::ptrdiff_t>(b.start),
                            video.moov().begin() + static_cast<std::ptrdiff_t>(b.end));
    }
    Bytes payload;
    for (const Bytes* p : std::initializer_list<const Bytes*>{&mvhd, &video_trak, &audio_trak, &mvex}) {
        payload.insert(payload.end(), p->begin(), p->end());
    }
    for (const auto& o : others) payload.insert(payload.end(), o.begin(), o.end());
    return make_box("moov", {&payload});
}

void write(std::ofstream& out, const std::uint8_t* data, std::size_t n) {
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
    if (!out) fail("write error");
}

// Copy one fragment to `out` at output offset `pos`; returns the bytes written.
std::uint64_t copy_fragment(
    Stream& input, const Frag& frag, std::uint32_t id, std::uint32_t sequence, std::uint64_t pos,
    std::ofstream& out, std::vector<std::uint8_t>& buf, const std::stop_token& stop) {
    Bytes moof = input.file().read_at(frag.moof, frag.moof_size);
    const auto top = boxes(moof, 0, moof.size());
    if (top.empty()) fail("empty moof");
    for (const auto& b : children(moof, top.front())) {
        if (is(b.kind, "mfhd")) {
            put_u32(moof, b.body + 4, sequence);
        } else if (is(b.kind, "traf")) {
            const Bx tfhd = need(moof, b, "tfhd", input.label());
            put_u32(moof, tfhd.body + 4, id);
            if (u32_at(moof, tfhd.body) & 0x1U) {
                const std::uint64_t base = u64_at(moof, tfhd.body + 8);
                const i128 moved = static_cast<i128>(base) + static_cast<i128>(pos) -
                                   static_cast<i128>(frag.moof);
                if (moved < 0 || moved > static_cast<i128>(std::numeric_limits<std::uint64_t>::max())) {
                    fail("invalid base data offset");
                }
                put_u64(moof, tfhd.body + 8, static_cast<std::uint64_t>(moved));
            }
        }
    }
    write(out, moof.data(), moof.size());

    const std::uint64_t mdat = frag.moof + frag.moof_size;
    const Bytes head = input.file().read_at(mdat, frag.mdat_header);
    if (frag.open_ended) {
        // The same 8-byte header with an explicit size keeps relative data offsets valid.
        if (frag.mdat_size > std::numeric_limits<std::uint32_t>::max()) {
            fail("open-ended mdat over 4 GiB is not supported");
        }
        Bytes sized;
        append_u32(sized, static_cast<std::uint32_t>(frag.mdat_size));
        sized.insert(sized.end(), {'m', 'd', 'a', 't'});
        write(out, sized.data(), sized.size());
    } else {
        write(out, head.data(), head.size());
    }
    std::uint64_t left = frag.mdat_size - frag.mdat_header;
    while (left > 0) {
        check_stop(stop);
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(left, buf.size()));
        input.file().read(buf.data(), n);
        write(out, buf.data(), n);
        left -= n;
    }
    return frag.moof_size + frag.mdat_size;
}

void run(const Input& video_in, const Input& audio_in, const std::filesystem::path& out_path,
         const std::stop_token& stop) {
    Stream video(video_in, "video", stop);
    Stream audio(audio_in, "audio", stop);
    if (!video.ftyp()) fail("video input has no ftyp box");
    const Bytes ftyp = std::move(*video.ftyp());
    const Bytes moov = build_moov(video, audio);

    std::vector<std::uint8_t> buf(kCopyChunk);
    std::vector<char> out_buf(kCopyChunk);
    std::ofstream out;
    out.rdbuf()->pubsetbuf(out_buf.data(), static_cast<std::streamsize>(out_buf.size()));
    out.open(out_path, std::ios::binary | std::ios::trunc);
    if (!out) fail("cannot create output");
    write(out, ftyp.data(), ftyp.size());
    write(out, moov.data(), moov.size());
    std::uint64_t pos = ftyp.size() + moov.size();

    const u128 vs = video.media_scale();
    const u128 as = audio.media_scale();
    const auto& vf = video.frags();
    const auto& af = audio.frags();
    std::size_t i = 0;
    std::size_t j = 0;
    std::uint32_t sequence = 0;
    while (i < vf.size() || j < af.size()) {
        if (sequence == std::numeric_limits<std::uint32_t>::max()) fail("too many fragments");
        ++sequence;
        // Ties go to video; compare t_v / s_v <= t_a / s_a without division.
        const bool take_video =
            j >= af.size() || (i < vf.size() && static_cast<u128>(vf[i].time) * as <=
                                                    static_cast<u128>(af[j].time) * vs);
        if (take_video) {
            pos += copy_fragment(video, vf[i++], 1, sequence, pos, out, buf, stop);
        } else {
            pos += copy_fragment(audio, af[j++], 2, sequence, pos, out, buf, stop);
        }
    }
    out.flush();
    if (!out) fail("write error");
    out.close();
    if (out.fail()) fail("write error");
}

}  // namespace

Result<void> mux(const Input& video, const Input& audio, const std::filesystem::path& out,
                 std::stop_token stop) {
    std::string error;
    try {
        run(video, audio, out, stop);
        return Result<void>::ok();
    } catch (const MuxError& e) {
        error = e.message;
    } catch (const std::exception& e) {
        error = std::string("mp4 mux: ") + e.what();
    }
    std::error_code ec;
    std::filesystem::remove(out, ec);
    return Result<void>::err(std::move(error));
}

}  // namespace dlcore::protocols::mp4mux
