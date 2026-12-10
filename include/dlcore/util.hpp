#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dlcore {

enum class ConflictPolicy : std::uint8_t {
    Rename = 0,
    Overwrite = 1,
    Skip = 2,
};

template <typename T, typename E = std::string>
class Result {
public:
    static Result ok(T value) { return Result(std::in_place_index<0>, std::move(value)); }
    static Result err(E error) { return Result(std::in_place_index<1>, std::move(error)); }

    [[nodiscard]] bool is_ok() const noexcept { return data_.index() == 0; }
    [[nodiscard]] bool is_err() const noexcept { return data_.index() == 1; }
    explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] const T& value() const& { return std::get<0>(data_); }
    [[nodiscard]] T& value() & { return std::get<0>(data_); }
    [[nodiscard]] T&& value() && { return std::get<0>(std::move(data_)); }

    [[nodiscard]] const E& error() const& { return std::get<1>(data_); }
    [[nodiscard]] E& error() & { return std::get<1>(data_); }
    [[nodiscard]] E&& error() && { return std::get<1>(std::move(data_)); }

private:
    template <std::size_t I, typename Arg>
    explicit Result(std::in_place_index_t<I> idx, Arg&& arg)
        : data_(idx, std::forward<Arg>(arg)) {}

    std::variant<T, E> data_;
};

template <typename E>
class Result<void, E> {
public:
    static Result ok() { return Result(std::nullopt); }
    static Result err(E error) { return Result(std::move(error)); }

    [[nodiscard]] bool is_ok() const noexcept { return !error_.has_value(); }
    [[nodiscard]] bool is_err() const noexcept { return error_.has_value(); }
    explicit operator bool() const noexcept { return is_ok(); }

    [[nodiscard]] const E& error() const& { return *error_; }
    [[nodiscard]] E& error() & { return *error_; }
    [[nodiscard]] E&& error() && { return std::move(*error_); }

private:
    explicit Result(std::optional<E> err) : error_(std::move(err)) {}
    std::optional<E> error_;
};

inline constexpr std::size_t kMaxFileNameBytes = 200;

[[nodiscard]] std::uint64_t fnv1a64(std::string_view data) noexcept;
[[nodiscard]] std::string to_lower_ascii(std::string_view input);
[[nodiscard]] std::string trim_ascii(std::string_view input);

[[nodiscard]] std::string human_size(std::uint64_t bytes);
[[nodiscard]] std::string human_eta(std::uint64_t secs);
[[nodiscard]] std::optional<std::uint64_t> parse_size(std::string_view input);

[[nodiscard]] std::string percent_decode(std::string_view input);
[[nodiscard]] std::string percent_encode_filename(std::string_view name);
[[nodiscard]] std::string sanitize_filename(std::string_view name);
[[nodiscard]] std::string name_from_url(std::string_view url);
[[nodiscard]] std::optional<std::string> name_from_disposition(std::string_view header_value);

[[nodiscard]] std::string unique_name(const std::filesystem::path& dir, std::string_view name);
[[nodiscard]] Result<std::string> resolve_conflict(
    const std::filesystem::path& dir, std::string_view name, ConflictPolicy policy);

[[nodiscard]] std::optional<std::uint64_t> free_space(const std::filesystem::path& dir);

#ifdef _WIN32
// UTF-8 <-> UTF-16 for the Win32 API; input that cannot be converted gives an empty string.
[[nodiscard]] std::wstring utf8_to_wide(std::string_view s);
[[nodiscard]] std::string wide_to_utf8(std::wstring_view ws);
#endif

[[nodiscard]] std::string_view error_code(std::string_view msg) noexcept;
[[nodiscard]] int exit_code_for_error(std::string_view code) noexcept;
[[nodiscard]] Result<void> validate_source(std::string_view source);
[[nodiscard]] bool looks_like_url(std::string_view source) noexcept;
[[nodiscard]] std::filesystem::path default_state_dir();
[[nodiscard]] std::filesystem::path default_download_dir();
[[nodiscard]] std::int64_t unix_timestamp_now() noexcept;
[[nodiscard]] std::string generate_random_hex(std::size_t num_bytes);
[[nodiscard]] bool constant_time_equal(std::string_view a, std::string_view b) noexcept;

}  // namespace dlcore
