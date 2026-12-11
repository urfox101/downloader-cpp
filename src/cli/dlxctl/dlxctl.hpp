// dlxctl internals shared by its translation units (see main.cpp for the output contract).
#pragma once

#include "dlcore/json.hpp"
#include "dlcore/remote.hpp"
#include "dlcore/util.hpp"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dlxctl {

namespace json = dlcore::json;

// ------------------------------------------------------------------ errors ---

struct CliError {
    std::string code;
    std::string message;

    [[nodiscard]] int exit_code() const noexcept { return dlcore::exit_code_for_error(code); }
};

// Class derived from the message text, like upstream's From<String> for CliError.
CliError error_from_message(std::string message);

template <typename T>
using CliResult = dlcore::Result<T, CliError>;

constexpr int kExitOk = 0;
constexpr int kExitFailed = 1;
constexpr int kExitUsage = 2;

// ------------------------------------------------------------------ output ---

void print_json(const json::Value& v);
json::Value envelope_ok(json::Value data);
json::Value envelope_err(const CliError& e);

// What a command produced. `printed` means the command wrote its own output.
struct Output {
    json::Value data;
    std::string human;
    bool printed{false};
    int exit_code{kExitOk};
};

Output make_output(json::Value data, std::string human);
Output printed_output(int exit_code);

// ------------------------------------------------------------- arg specs ---

struct ArgSpec {
    std::string_view id;
    std::string_view long_name;  // empty for positionals
    char short_name{0};
    std::string_view value_name;
    std::string_view help;
    bool takes_value{false};
    bool multiple{false};
    bool required{false};
    std::string_view default_value;
    std::vector<std::string_view> possible_values;

    [[nodiscard]] bool positional() const noexcept { return long_name.empty() && short_name == 0; }
};

struct Route {
    std::string_view method;
    std::string_view path;
};

struct CommandSpec {
    std::string_view name;
    std::string_view about;
    std::vector<ArgSpec> args;
    std::optional<Route> route;
};

const std::vector<ArgSpec>& global_args();
const std::vector<CommandSpec>& commands();
const CommandSpec* find_command(std::string_view name);

// --------------------------------------------------------- help and schema ---

void print_command_help(std::ostream& os, const CommandSpec& c);
void print_main_help(std::ostream& os);
// Parser error: stderr, exit 2 (like clap), regardless of --json.
int usage_error(const std::string& message, const CommandSpec* c);

json::Value command_schema(const CommandSpec& c);
json::Value full_schema();

// --------------------------------------------------------------- parsing ---

struct Globals {
    std::string endpoint{dlcore::kDefaultRemoteEndpoint};
    std::optional<std::string> token;
    std::optional<std::filesystem::path> data_dir;
    bool json{false};
    bool local{false};

    [[nodiscard]] std::filesystem::path state_dir() const {
        return data_dir ? *data_dir : dlcore::default_state_dir();
    }
};

struct Parsed {
    std::map<std::string, std::vector<std::string>, std::less<>> values;
    std::set<std::string, std::less<>> flags;

    [[nodiscard]] bool has(std::string_view id) const { return flags.contains(id); }
    [[nodiscard]] std::optional<std::string> get(std::string_view id) const {
        if (const auto it = values.find(id); it != values.end() && !it->second.empty()) {
            return it->second.back();
        }
        return std::nullopt;
    }
    // A reference: callers only read the values, so there is no need to copy them.
    [[nodiscard]] const std::vector<std::string>& all(std::string_view id) const {
        static const std::vector<std::string> none;
        if (const auto it = values.find(id); it != values.end()) return it->second;
        return none;
    }
};

enum class GlobalMatch : std::uint8_t { None, Consumed, Missing };

// Recognises a global option at args[i]; advances i past its value.
GlobalMatch take_global(const std::vector<std::string>& args, std::size_t& i, Globals& g);

struct ParseOutcome {
    Parsed parsed;
    bool help{false};
    std::optional<std::string> error;
};

ParseOutcome parse_command_args(const CommandSpec& spec, const std::vector<std::string>& args,
                                std::size_t start, Globals& g);

template <typename T>
std::optional<T> parse_number(std::string_view s) {
    T value{};
    const char* end = s.data() + s.size();
    const auto [p, ec] = std::from_chars(s.data(), end, value);
    if (s.empty() || ec != std::errc() || p != end) return std::nullopt;
    return value;
}

// ------------------------------------------------------------ remote API ---

struct Remote {
    std::string base;  // scheme://host[:port], no trailing slash
    std::string token;
};

CliResult<std::string> parse_endpoint(std::string_view text);
CliResult<Remote> remote_for(const Globals& g);

struct RawResponse {
    int status{0};
    std::string body;
};

// One HTTP exchange; transport failures are class "network".
CliResult<RawResponse> http_exchange(std::string_view method, const std::string& url,
                                     const std::optional<std::string>& bearer,
                                     std::optional<std::string> body,
                                     std::chrono::milliseconds timeout, bool follow_redirects);
CliResult<std::string> call(const Remote& r, std::string_view method, const std::string& path,
                            std::optional<std::string> body = std::nullopt);
// Response text as JSON when it parses; otherwise the raw text.
json::Value parse_body(const std::string& text);
// One remote call; the response is the command's output.
CliResult<Output> remote_simple(const Remote& r, std::string_view method, const std::string& path,
                                std::optional<std::string> body = std::nullopt);
// As above, resolving the endpoint and token from the global options first.
CliResult<Output> remote_simple(const Globals& g, std::string_view method, const std::string& path,
                                std::optional<std::string> body = std::nullopt);

// ----------------------------------------------------------------- queue ---

// --local: the pre-remote behaviour of list/add/export/import on the state folder.
CliResult<Output> run_local(std::string_view cmd, const Globals& g, const Parsed& p);
// Polls each download until it completes or fails. The error is the most severe failure.
CliResult<Output> run_wait(const Globals& g, const Parsed& p);
// The remote download commands (list, status, add, export, import, ...).
CliResult<Output> run_remote(std::string_view cmd, const Globals& g, const Parsed& p);

// -------------------------------------------------------- other commands ---

// generate-token, crawl, ftp and the browser native host (un)registration.
CliResult<Output> run_tool(std::string_view cmd, const Globals& g, const Parsed& p);
CliResult<Output> run_serve(const Globals& g, const Parsed& p);
CliResult<Output> run_doctor(const Globals& g, const Parsed& p);
CliResult<Output> run_modules(const Globals& g, const Parsed& p);
// `help [COMMAND...] [--json]`.
int run_help(const Globals& g, const Parsed& p);

// Prints a command's result (or error) per the output contract; returns the exit code.
int finish(const CliResult<Output>& result, const Globals& g);

}  // namespace dlxctl
