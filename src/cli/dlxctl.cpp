// dlxctl: remote control of a running manager, headless `serve`, diagnostics and
// local helpers. Parity with upstream Downloader core/src/bin/dlxctl.rs (see docs/cli.md).
//
// Output contract: human text by default; with --json exactly one line on stdout,
// {"ok":true,"data":...} or {"ok":false,"error":{"code","message"}}. Parser errors
// (unknown flag, missing value) go to stderr with exit 2, even with --json.

#include "dlcore/checksum.hpp"
#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/json.hpp"
#include "dlcore/manager.hpp"
#include "dlcore/protocols/protocols.hpp"
#include "dlcore/modules.hpp"
#include "dlcore/remote.hpp"
#include "dlcore/settings.hpp"
#include "dlcore/task.hpp"
#include "dlcore/util.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace json = dlcore::json;
using namespace std::chrono_literals;

// ------------------------------------------------------------------ errors ---

struct CliError {
    std::string code;
    std::string message;

    [[nodiscard]] int exit_code() const noexcept { return dlcore::exit_code_for_error(code); }
};

// Class derived from the message text, like upstream's From<String> for CliError.
CliError error_from_message(std::string message) {
    std::string code(dlcore::error_code(message));
    return CliError{std::move(code), std::move(message)};
}

template <typename T>
using CliResult = dlcore::Result<T, CliError>;

constexpr int kExitOk = 0;
constexpr int kExitFailed = 1;
constexpr int kExitUsage = 2;

// ------------------------------------------------------------------ output ---

void print_json(const json::Value& v) {
    std::cout << json::dump_compact(v) << '\n' << std::flush;
}

json::Value envelope_ok(json::Value data) {
    json::Object env;
    env["ok"] = true;
    env["data"] = std::move(data);
    return json::Value(std::move(env));
}

json::Value envelope_err(const CliError& e) {
    json::Object err;
    err["code"] = e.code;
    err["message"] = e.message;
    json::Object env;
    env["ok"] = false;
    env["error"] = std::move(err);
    return json::Value(std::move(env));
}

// What a command produced. `printed` means the command wrote its own output.
struct Output {
    json::Value data;
    std::string human;
    bool printed{false};
    int exit_code{kExitOk};
};

Output make_output(json::Value data, std::string human) {
    Output o;
    o.data = std::move(data);
    o.human = std::move(human);
    return o;
}

Output printed_output(int exit_code) {
    Output o;
    o.printed = true;
    o.exit_code = exit_code;
    return o;
}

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

ArgSpec flag(std::string_view long_name, std::string_view help) {
    ArgSpec a;
    a.id = long_name;
    a.long_name = long_name;
    a.help = help;
    return a;
}

ArgSpec option(std::string_view long_name, std::string_view value_name, std::string_view help,
               char short_name = 0) {
    ArgSpec a;
    a.id = long_name;
    a.long_name = long_name;
    a.short_name = short_name;
    a.value_name = value_name;
    a.help = help;
    a.takes_value = true;
    return a;
}

ArgSpec repeated(ArgSpec a) {
    a.multiple = true;
    return a;
}

ArgSpec with_default(ArgSpec a, std::string_view def) {
    a.default_value = def;
    return a;
}

ArgSpec with_values(ArgSpec a, std::vector<std::string_view> values) {
    a.possible_values = std::move(values);
    return a;
}

ArgSpec positional(std::string_view id, std::string_view value_name, std::string_view help,
                   bool required = true, bool multiple = false) {
    ArgSpec a;
    a.id = id;
    a.value_name = value_name;
    a.help = help;
    a.takes_value = true;
    a.required = required;
    a.multiple = multiple;
    return a;
}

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

const std::vector<ArgSpec>& global_args() {
    static const std::vector<ArgSpec> globals = {
        with_default(option("endpoint", "URL",
                            "Remote control endpoint (HTTP(S), no embedded credentials)"),
                     dlcore::kDefaultRemoteEndpoint),
        option("token", "TOKEN",
               "Bearer token. Prefer DOWNLOADER_REMOTE_TOKEN to avoid command-line history"),
        option("data-dir", "DIR",
               "State folder (default: the app's folder; DOWNLOADER_STATE_DIR overrides it)"),
        flag("json",
             "Machine output: {\"ok\":true,\"data\":..} or {\"ok\":false,\"error\":{\"code\",\"message\"}} "
             "on stdout. Exit codes: 0 ok, 1 failed, 2 usage, 3 network, 4 auth, 5 verification, "
             "6 conflict or duplicate, 7 module"),
        flag("local",
             "C++ port extension: run list, add, export and import directly on --data-dir "
             "instead of the remote endpoint (only while no manager uses that folder)"),
    };
    return globals;
}

const std::vector<CommandSpec>& commands() {
    static const std::vector<CommandSpec> specs = [] {
        std::vector<CommandSpec> v;
        v.push_back({"list", "List downloads (raw JSON)", {}, Route{"GET", "/downloads"}});
        v.push_back({"status", "One download as JSON",
                     {positional("id", "ID", "Download id")}, Route{"GET", "/downloads/{id}"}});
        v.push_back({"wait", "Wait until downloads complete. Exit status is the most severe failure",
                     {positional("ids", "ID", "Download ids", true, true),
                      option("timeout", "SECS", "Give up after this many seconds (exit 1)")},
                     Route{"GET", "/downloads/{id} (polled every second)"}});
        v.push_back({"add", "Add a download to the running manager's queue",
                     {positional("url", "URL", "Source URL"),
                      option("dir", "DIR", "Output folder", 'd'),
                      flag("paused", "Add paused instead of starting"),
                      flag("video", "Extract webpage media or HLS"),
                      flag("audio",
                           "Download the audio of a supported site (YouTube) as MP3. "
                           "Conflicts with --video"),
                      flag("unique", "Refuse (exit 6) when this URL is already queued or active"),
                      option("priority", "N", "Queue priority (may be negative)"),
                      option("checksum", "DIGEST",
                             "Expected digest: hex (MD5, SHA-1, SHA-256, SHA-512 by length), "
                             "ALGO:hex or b2:<hex>"),
                      repeated(option("header", "NAME: VALUE",
                                      "Extra request header (repeatable)")),
                      with_values(option("on-conflict", "MODE",
                                         "When the file exists: rename, overwrite or skip"),
                                  {"rename", "overwrite", "skip"}),
                      repeated(option("mirror", "URL",
                                      "Alternative http(s) source tried when the URL fails "
                                      "(repeatable, max 8)"))},
                     Route{"POST", "/downloads"}});
        v.push_back({"start", "Start or resume a download",
                     {positional("id", "ID", "Download id")}, Route{"POST", "/downloads/{id}/start"}});
        v.push_back({"pause", "Pause a download",
                     {positional("id", "ID", "Download id")}, Route{"POST", "/downloads/{id}/pause"}});
        v.push_back({"remove", "Remove a download from the queue",
                     {positional("id", "ID", "Download id")}, Route{"DELETE", "/downloads/{id}"}});
        v.push_back({"start-all", "Start every download", {}, Route{"POST", "/start-all"}});
        v.push_back({"pause-all", "Pause every download", {}, Route{"POST", "/pause-all"}});
        v.push_back({"export", "Queue as JSON (no cookies, credentials or logs)",
                     {positional("file", "FILE",
                                 "C++ port extension: write the export to FILE instead of stdout",
                                 false)},
                     Route{"GET", "/export"}});
        v.push_back({"import", "Add the downloads in an export file",
                     {positional("file", "FILE", "Export file"),
                      flag("start", "Start the imported downloads (default: add them paused)")},
                     Route{"POST", "/import?start=0|1"}});
        v.push_back({"serve",
                     "Run a headless queue manager with authenticated HTTP control until Ctrl+C",
                     {option("bind", "ADDR", "Listen address, e.g. 127.0.0.1:8765 (port 0 picks one)")},
                     std::nullopt});
        v.push_back({"crawl", "List the links of a webpage (same-origin BFS)",
                     {positional("url", "URL", "Start page"),
                      with_default(option("depth", "N", "Link depth"), "1"),
                      with_default(option("pages", "N", "Maximum pages fetched"), "16")},
                     std::nullopt});
        v.push_back({"ftp", "List an FTP directory",
                     {positional("url", "URL", "ftp:// URL")}, std::nullopt});
        v.push_back({"modules",
                     "List, approve, revoke, enable or disable modules in <data-dir>/modules "
                     "(edits settings.json; stop the app or serve first)",
                     {with_values(positional("action", "ACTION", "list, approve, revoke, enable or disable"),
                                  {"list", "approve", "revoke", "enable", "disable"}),
                      positional("id", "ID", "Module id (approve and revoke)", false),
                      option("sha256", "HEX",
                             "approve only: refuse unless module.json has this SHA-256 "
                             "(as `modules list` shows it)")},
                     std::nullopt});
        v.push_back({"generate-token", "Print a new 256-bit remote control token", {}, std::nullopt});
        v.push_back({"doctor",
                     "Check the state directory, settings, token, remote endpoint, modules and binaries",
                     {flag("online", "Also test reachability of the supported download sites")},
                     std::nullopt});
        v.push_back({"register-browser",
                     "Register the Chrome/Brave/Edge native messaging host (C++ port)",
                     {positional("host", "HOST_EXE", "Path to downloader-host")}, std::nullopt});
        v.push_back({"unregister-browser",
                     "Unregister the browser native messaging host (C++ port)", {}, std::nullopt});
        v.push_back({"schema",
                     "Print the machine-readable description of every command (same as \"help --json\")",
                     {}, std::nullopt});
        v.push_back({"help", "Print help for dlxctl or the given command",
                     {positional("command", "COMMAND", "Command to describe", false, true)},
                     std::nullopt});
        return v;
    }();
    return specs;
}

const CommandSpec* find_command(std::string_view name) {
    for (const auto& c : commands()) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

// ------------------------------------------------------------ help text ---

std::string arg_label(const ArgSpec& a) {
    std::string out;
    if (a.positional()) {
        out = (a.required ? "<" : "[") + std::string(a.value_name) + (a.required ? ">" : "]");
        if (a.multiple) out += "...";
        return out;
    }
    out = a.short_name != 0 ? std::string("-") + a.short_name + ", " : std::string("    ");
    out += "--" + std::string(a.long_name);
    if (a.takes_value) out += " <" + std::string(a.value_name) + ">";
    return out;
}

std::string usage_line(const CommandSpec& c) {
    std::string out = "dlxctl " + std::string(c.name);
    bool has_options = false;
    for (const auto& a : c.args) has_options = has_options || !a.positional();
    if (has_options) out += " [OPTIONS]";
    for (const auto& a : c.args) {
        if (a.positional()) out += " " + arg_label(a);
    }
    return out;
}

void print_rows(std::ostream& os, const std::vector<std::pair<std::string, std::string>>& rows) {
    std::size_t width = 0;
    for (const auto& [label, _] : rows) width = std::max(width, label.size());
    for (const auto& [label, text] : rows) {
        os << "  " << std::left << std::setw(static_cast<int>(width)) << label << "  " << text << '\n';
    }
}

std::string arg_help_text(const ArgSpec& a) {
    std::string text(a.help);
    if (!a.possible_values.empty()) {
        text += " [possible values: ";
        for (std::size_t i = 0; i < a.possible_values.size(); ++i) {
            if (i > 0) text += ", ";
            text += a.possible_values[i];
        }
        text += "]";
    }
    if (!a.default_value.empty()) text += " [default: " + std::string(a.default_value) + "]";
    return text;
}

void print_command_help(std::ostream& os, const CommandSpec& c) {
    os << c.about << "\n\nUsage: " << usage_line(c) << "\n";
    std::vector<std::pair<std::string, std::string>> positionals;
    std::vector<std::pair<std::string, std::string>> options;
    for (const auto& a : c.args) {
        (a.positional() ? positionals : options).emplace_back(arg_label(a), arg_help_text(a));
    }
    if (c.route) {
        os << "\nRemote route: " << c.route->method << ' ' << c.route->path << '\n';
    }
    if (!positionals.empty()) {
        os << "\nArguments:\n";
        print_rows(os, positionals);
    }
    for (const auto& g : global_args()) options.emplace_back(arg_label(g), arg_help_text(g));
    options.emplace_back("-h, --help", "Print help");
    os << "\nOptions:\n";
    print_rows(os, options);
}

void print_main_help(std::ostream& os) {
    // First line is "dlxctl <version> - ..." (installer smoke test and earlier releases).
    os << "dlxctl " << dlcore::kAppVersion
       << " - Downloader remote control, crawl and local settings tools\n\n"
       << "Usage: dlxctl [OPTIONS] <COMMAND>\n\nCommands:\n";
    std::vector<std::pair<std::string, std::string>> rows;
    for (const auto& c : commands()) rows.emplace_back(std::string(c.name), std::string(c.about));
    print_rows(os, rows);
    os << "\nOptions:\n";
    std::vector<std::pair<std::string, std::string>> options;
    for (const auto& g : global_args()) options.emplace_back(arg_label(g), arg_help_text(g));
    options.emplace_back("-h, --help", "Print help");
    options.emplace_back("-V, --version", "Print version");
    print_rows(os, options);
}

// Parser error: stderr, exit 2 (like clap), regardless of --json.
int usage_error(const std::string& message, const CommandSpec* c) {
    std::cerr << "error: " << message << "\n\nUsage: "
              << (c != nullptr ? usage_line(*c) : std::string("dlxctl [OPTIONS] <COMMAND>"))
              << "\n\nFor more information, try '--help'.\n";
    return kExitUsage;
}

// --------------------------------------------------------------- schema ---

json::Value arg_schema(const ArgSpec& a) {
    json::Object o;
    o["name"] = std::string(a.id);
    o["long"] = a.long_name.empty() ? json::Value(nullptr) : json::Value(a.long_name);
    o["short"] = a.short_name != 0 ? json::Value(std::string(1, a.short_name)) : json::Value(nullptr);
    o["positional"] = a.positional();
    o["value_name"] = a.takes_value ? json::Value(a.value_name) : json::Value(nullptr);
    o["takes_value"] = a.takes_value;
    o["multiple"] = a.multiple;
    o["default"] = a.default_value.empty() ? json::Value(nullptr) : json::Value(a.default_value);
    json::Array possible;
    for (const auto pv : a.possible_values) possible.emplace_back(pv);
    o["possible_values"] = std::move(possible);
    o["help"] = std::string(a.help);
    o["required"] = a.required;
    return json::Value(std::move(o));
}

json::Value command_schema(const CommandSpec& c) {
    json::Object o;
    o["name"] = std::string(c.name);
    o["path"] = "dlxctl " + std::string(c.name);
    o["about"] = std::string(c.about);
    json::Array args;
    for (const auto& a : c.args) args.push_back(arg_schema(a));
    o["args"] = std::move(args);
    o["subcommands"] = json::Array{};
    if (c.route) {
        json::Object r;
        r["method"] = std::string(c.route->method);
        r["path"] = std::string(c.route->path);
        o["remote"] = std::move(r);
    }
    return json::Value(std::move(o));
}

json::Value exit_codes_schema() {
    struct Row {
        int code;
        std::string_view cls;
        std::string_view meaning;
    };
    static constexpr Row rows[] = {
        {0, "ok", "success"},
        {1, "error", "failed (HTTP status, disk, other)"},
        {2, "invalid", "usage or invalid input"},
        {3, "network", "network failure, timeout or server unreachable"},
        {4, "auth", "missing or wrong token"},
        {5, "verify", "integrity verification failed"},
        {6, "conflict", "file exists (skip) or duplicate download"},
        {7, "module", "module error"},
        {130, "interrupted", "interrupted (Ctrl+C); run again to resume"},
    };
    json::Array arr;
    for (const auto& r : rows) {
        json::Object o;
        o["code"] = r.code;
        o["class"] = std::string(r.cls);
        o["meaning"] = std::string(r.meaning);
        arr.emplace_back(std::move(o));
    }
    return json::Value(std::move(arr));
}

json::Value error_classes_schema() {
    static constexpr std::string_view classes[] = {
        "invalid", "network", "auth", "verify", "conflict", "duplicate", "module",
        "interrupted", "http", "disk", "timeout", "doctor", "error"};
    json::Array arr;
    for (const auto cls : classes) {
        json::Object o;
        o["class"] = std::string(cls);
        o["exit_code"] = dlcore::exit_code_for_error(cls);
        arr.emplace_back(std::move(o));
    }
    return json::Value(std::move(arr));
}

json::Value remote_routes_schema() {
    static constexpr Route routes[] = {
        {"GET", "/downloads"},        {"POST", "/downloads"},
        {"GET", "/downloads/{id}"},   {"DELETE", "/downloads/{id}"},
        {"POST", "/downloads/{id}/start"}, {"POST", "/downloads/{id}/pause"},
        {"POST", "/start-all"},       {"POST", "/pause-all"},
        {"GET", "/export"},           {"POST", "/import"},
        {"GET", "/modules"},          {"GET", "/version"},
    };
    json::Array arr;
    for (const auto& r : routes) {
        json::Object o;
        o["method"] = std::string(r.method);
        o["path"] = std::string(r.path);
        arr.emplace_back(std::move(o));
    }
    return json::Value(std::move(arr));
}

json::Value env_schema() {
    json::Object state;
    state["name"] = "DOWNLOADER_STATE_DIR";
    state["meaning"] = "state directory (settings.json, queue)";
    json::Object token;
    token["name"] = "DOWNLOADER_REMOTE_TOKEN";
    token["meaning"] = "bearer token for the remote control API; never printed";
    return json::Value(json::Array{json::Value(std::move(state)), json::Value(std::move(token))});
}

json::Value envelope_schema() {
    json::Object success;
    success["ok"] = true;
    success["data"] = "<command specific>";
    json::Object err;
    err["code"] = "<error class>";
    err["message"] = "<text>";
    json::Object failure;
    failure["ok"] = false;
    failure["error"] = std::move(err);
    json::Object o;
    o["success"] = std::move(success);
    o["failure"] = std::move(failure);
    o["note"] =
        "dlxctl --json prints one such line on stdout; the process exit code follows exit_codes";
    return json::Value(std::move(o));
}

json::Value capabilities_schema() {
    json::Array arr;
    for (const auto& c : dlcore::protocols::capabilities()) {
        json::Object o;
        o["name"] = c.name;
        o["available"] = c.available;
        arr.emplace_back(std::move(o));
    }
    return json::Value(std::move(arr));
}

json::Value full_schema() {
    json::Object o;
    o["name"] = "dlxctl";
    o["version"] = std::string(dlcore::kAppVersion);
    o["about"] = "Downloader remote control, crawl and local settings tools";
    json::Array globals;
    for (const auto& g : global_args()) globals.push_back(arg_schema(g));
    o["global_options"] = std::move(globals);
    json::Array cmds;
    for (const auto& c : commands()) {
        if (c.name != "help") cmds.push_back(command_schema(c));
    }
    o["commands"] = std::move(cmds);
    o["envelope"] = envelope_schema();
    o["exit_codes"] = exit_codes_schema();
    o["error_classes"] = error_classes_schema();
    o["remote_routes"] = remote_routes_schema();
    o["env"] = env_schema();
    o["capabilities"] = capabilities_schema();
    return json::Value(std::move(o));
}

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
    [[nodiscard]] std::vector<std::string> all(std::string_view id) const {
        if (const auto it = values.find(id); it != values.end()) return it->second;
        return {};
    }
};

enum class GlobalMatch : std::uint8_t { None, Consumed, Missing };

// Recognises a global option at args[i]; advances i past its value.
GlobalMatch take_global(const std::vector<std::string>& args, std::size_t& i, Globals& g) {
    const std::string_view a = args[i];
    if (a == "--json") {
        g.json = true;
        return GlobalMatch::Consumed;
    }
    if (a == "--local") {
        g.local = true;
        return GlobalMatch::Consumed;
    }
    for (const std::string_view name : {"--endpoint", "--token", "--data-dir"}) {
        std::optional<std::string> value;
        if (a == name) {
            if (i + 1 >= args.size()) return GlobalMatch::Missing;
            value = args[++i];
        } else if (a.size() > name.size() && a.starts_with(name) && a[name.size()] == '=') {
            value = std::string(a.substr(name.size() + 1));
        } else {
            continue;
        }
        if (name == "--endpoint") g.endpoint = *value;
        else if (name == "--token") g.token = *value;
        else g.data_dir = std::filesystem::path(*value);
        return GlobalMatch::Consumed;
    }
    return GlobalMatch::None;
}

struct ParseOutcome {
    Parsed parsed;
    bool help{false};
    std::optional<std::string> error;
};

ParseOutcome parse_command_args(const CommandSpec& spec, const std::vector<std::string>& args,
                                std::size_t start, Globals& g) {
    ParseOutcome out;
    std::vector<const ArgSpec*> positionals;
    for (const auto& a : spec.args) {
        if (a.positional()) positionals.push_back(&a);
    }
    std::size_t pos_index = 0;
    bool only_positionals = false;
    const auto add_positional = [&](const std::string& value) -> bool {
        if (pos_index >= positionals.size()) {
            out.error = "unexpected argument '" + value + "' found";
            return false;
        }
        const ArgSpec* p = positionals[pos_index];
        out.parsed.values[std::string(p->id)].push_back(value);
        if (!p->multiple) ++pos_index;
        return true;
    };

    for (std::size_t i = start; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (only_positionals || a == "-" || !a.starts_with("-")) {
            if (!add_positional(a)) return out;
            continue;
        }
        if (a == "--") {
            only_positionals = true;
            continue;
        }
        if (a == "-h" || a == "--help") {
            out.help = true;
            return out;
        }
        if (const auto gm = take_global(args, i, g); gm == GlobalMatch::Consumed) {
            continue;
        } else if (gm == GlobalMatch::Missing) {
            out.error = "a value is required for '" + a + "' but none was supplied";
            return out;
        }
        const ArgSpec* match = nullptr;
        std::optional<std::string> inline_value;
        if (a.starts_with("--")) {
            std::string_view name = std::string_view(a).substr(2);
            if (const auto eq = name.find('='); eq != std::string_view::npos) {
                inline_value = std::string(name.substr(eq + 1));
                name = name.substr(0, eq);
            }
            for (const auto& s : spec.args) {
                if (!s.positional() && s.long_name == name) match = &s;
            }
        } else if (a.size() == 2) {
            for (const auto& s : spec.args) {
                if (s.short_name != 0 && s.short_name == a[1]) match = &s;
            }
        }
        if (match == nullptr) {
            out.error = "unexpected argument '" + a + "' found";
            return out;
        }
        const std::string id(match->id);
        if (!match->takes_value) {
            if (inline_value) {
                out.error = "unexpected value '" + *inline_value + "' for '--" + id + "' found";
                return out;
            }
            out.parsed.flags.insert(id);
            continue;
        }
        std::string value;
        if (inline_value) {
            value = *inline_value;
        } else if (i + 1 < args.size()) {
            value = args[++i];
        } else {
            out.error = "a value is required for '--" + id + "' but none was supplied";
            return out;
        }
        if (!match->possible_values.empty() &&
            std::find(match->possible_values.begin(), match->possible_values.end(), value) ==
                match->possible_values.end()) {
            out.error = "invalid value '" + value + "' for '--" + id + "'";
            return out;
        }
        if (!match->multiple && out.parsed.values.contains(id)) {
            out.error = "the argument '--" + id + "' cannot be used multiple times";
            return out;
        }
        out.parsed.values[id].push_back(std::move(value));
    }
    for (const ArgSpec* p : positionals) {
        if (p->required && !out.parsed.values.contains(p->id)) {
            out.error = "the following required arguments were not provided: <" +
                        std::string(p->value_name) + ">";
            return out;
        }
    }
    for (const auto& s : spec.args) {
        if (!s.default_value.empty() && !out.parsed.values.contains(s.id)) {
            out.parsed.values[std::string(s.id)].emplace_back(s.default_value);
        }
    }
    return out;
}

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

CliResult<std::string> parse_endpoint(std::string_view text) {
    const auto url = dlcore::parse_url(dlcore::trim_ascii(text));
    const auto bad = [] {
        return CliResult<std::string>::err(
            {"invalid", "endpoint must be HTTP(S) without embedded credentials"});
    };
    if (!url || url->host.empty()) return bad();
    const std::string scheme = dlcore::to_lower_ascii(url->scheme);
    if ((scheme != "http" && scheme != "https") || !url->userinfo.empty()) return bad();
    const auto port = url->effective_port();
    if (!port) return bad();
    std::string base = scheme + "://";
    if (url->host.find(':') != std::string::npos && url->host.front() != '[') {
        base += "[" + url->host + "]";
    } else {
        base += url->host;
    }
    base += ":" + std::to_string(*port);
    return CliResult<std::string>::ok(std::move(base));
}

CliResult<Remote> remote_for(const Globals& g) {
    if (!g.token || g.token->empty()) {
        return CliResult<Remote>::err({"auth", "provide --token or DOWNLOADER_REMOTE_TOKEN"});
    }
    auto base = parse_endpoint(g.endpoint);
    if (!base) return CliResult<Remote>::err(base.error());
    return CliResult<Remote>::ok(Remote{std::move(base).value(), *g.token});
}

std::string_view reason_phrase(int status) noexcept {
    switch (status) {
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "";
    }
}

// Server errors keep their text ("HTTP <status>: <body>"). The class comes from the
// body's "code" when the server sends one, otherwise from the status.
CliError http_error(int status, const std::string& body) {
    std::string code;
    if (const auto parsed = json::parse(body); parsed && parsed.value->is_object()) {
        if (const auto* c = parsed.value->get("code"); c != nullptr && c->as_string()) {
            code = std::string(*c->as_string());
        }
    }
    if (code.empty()) {
        switch (status) {
            case 401: case 403: code = "auth"; break;
            case 400: case 422: code = "invalid"; break;
            case 408: code = "network"; break;
            case 409: code = "conflict"; break;
            default: code = "error"; break;
        }
    }
    std::string message = "HTTP " + std::to_string(status);
    if (const auto phrase = reason_phrase(status); !phrase.empty()) {
        message += " " + std::string(phrase);
    }
    message += ": " + body;
    return CliError{std::move(code), std::move(message)};
}

struct RawResponse {
    int status{0};
    std::string body;
};

constexpr std::size_t kMaxResponseBytes = 64U * 1024U * 1024U;

// One HTTP exchange; transport failures are class "network".
CliResult<RawResponse> http_exchange(std::string_view method, const std::string& url,
                                     const std::optional<std::string>& bearer,
                                     std::optional<std::string> body,
                                     std::chrono::milliseconds timeout, bool follow_redirects) {
    dlcore::HttpRequest req;
    req.method = std::string(method);
    req.url = url;
    if (bearer) req.authorization = "Bearer " + *bearer;
    if (body) {
        req.content_type = "application/json";
        req.body = std::move(body);
    } else if (method == "POST" || method == "DELETE") {
        req.body = std::string();  // explicit Content-Length: 0
    }
    req.follow_redirects = follow_redirects;
    req.connect_timeout = timeout;
    req.read_timeout = timeout;
    const auto client = dlcore::make_native_http_client();
    auto resp = client->send(req, {});
    if (!resp) return CliResult<RawResponse>::err({"network", resp.error()});
    RawResponse out;
    out.status = resp.value().status_code;
    if (resp.value().body) {
        auto text = dlcore::read_body_limited(*resp.value().body, kMaxResponseBytes, {});
        if (!text) return CliResult<RawResponse>::err({"network", text.error()});
        out.body = std::move(text).value();
    }
    return CliResult<RawResponse>::ok(std::move(out));
}

CliResult<std::string> call(const Remote& r, std::string_view method, const std::string& path,
                            std::optional<std::string> body = std::nullopt) {
    auto resp = http_exchange(method, r.base + path, r.token, std::move(body), 10s, false);
    if (!resp) return CliResult<std::string>::err(resp.error());
    if (resp.value().status < 200 || resp.value().status >= 300) {
        return CliResult<std::string>::err(http_error(resp.value().status, resp.value().body));
    }
    return CliResult<std::string>::ok(std::move(resp.value().body));
}

// Response text as JSON when it parses; otherwise the raw text.
json::Value parse_body(const std::string& text) {
    if (auto parsed = json::parse(text)) return std::move(*parsed.value);
    return json::Value(text);
}

// --------------------------------------------------------------- signals ---

std::atomic<bool> g_interrupted{false};
static_assert(std::atomic<bool>::is_always_lock_free);

extern "C" void on_interrupt(int /*sig*/) {
    g_interrupted.store(true);
}

void install_interrupt_handlers() {
    std::signal(SIGINT, on_interrupt);
    std::signal(SIGTERM, on_interrupt);
#ifdef SIGBREAK
    std::signal(SIGBREAK, on_interrupt);
#endif
}

// -------------------------------------------------------------- commands ---

std::optional<std::uint64_t> id_arg(const Parsed& p, std::string_view id) {
    const auto v = p.get(id);
    return v ? parse_number<std::uint64_t>(*v) : std::nullopt;
}

CliResult<Output> remote_simple(const Globals& g, std::string_view method, const std::string& path,
                                std::optional<std::string> body = std::nullopt) {
    auto r = remote_for(g);
    if (!r) return CliResult<Output>::err(r.error());
    auto text = call(r.value(), method, path, std::move(body));
    if (!text) return CliResult<Output>::err(text.error());
    return CliResult<Output>::ok(make_output(parse_body(text.value()), text.value()));
}

struct AddRequest {
    json::Object body;
    dlcore::NewDownload local;
};

// Validates `add` flags (shared by the remote and --local paths).
CliResult<AddRequest> build_add(const Parsed& p, bool local_start) {
    const auto fail = [](std::string msg) {
        return CliResult<AddRequest>::err({"invalid", std::move(msg)});
    };
    AddRequest out;
    const std::string url = *p.get("url");
    const bool video = p.has("video");
    const bool audio = p.has("audio");
    const char* kind = audio ? "Audio" : (video ? "Video" : "Auto");
    out.body["url"] = url;
    out.local.url = url;
    out.local.kind = audio ? dlcore::DownloadKind::Audio
                           : (video ? dlcore::DownloadKind::Video : dlcore::DownloadKind::Auto);
    if (const auto dir = p.get("dir")) {
        out.body["dir"] = *dir;
        out.local.dir = std::filesystem::path(*dir);
    } else {
        out.body["dir"] = nullptr;
    }
    out.body["start"] = !p.has("paused");
    out.local.start = local_start;
    out.body["kind"] = kind;
    if (p.has("unique")) {
        out.body["unique"] = true;
        out.local.unique = true;
    }
    if (const auto pr = p.get("priority")) {
        const auto n = parse_number<std::int32_t>(*pr);
        if (!n) return fail("invalid --priority value: " + *pr);
        out.body["priority"] = static_cast<std::int64_t>(*n);
        out.local.priority = *n;
    }
    if (const auto cs = p.get("checksum")) {
        auto guessed = dlcore::Checksum::guess(*cs);
        if (!guessed) {
            return fail(
                "--checksum must be a 32/40/64/128-character hex digest, optionally prefixed "
                "ALGO: or b2:");
        }
        out.body["checksum"] = *cs;
        out.local.checksum = std::move(*guessed);
    }
    if (const auto raw_headers = p.all("header"); !raw_headers.empty()) {
        dlcore::HeaderList pairs;
        for (const auto& raw : raw_headers) {
            const auto colon = raw.find(':');
            if (colon == std::string::npos) {
                return fail("invalid header \"" + raw + "\": use NAME: VALUE");
            }
            std::string name = dlcore::trim_ascii(std::string_view(raw).substr(0, colon));
            if (name.empty()) return fail("invalid header \"" + raw + "\": the name is empty");
            pairs.emplace_back(std::move(name),
                               dlcore::trim_ascii(std::string_view(raw).substr(colon + 1)));
        }
        if (auto v = dlcore::validate_headers(pairs); !v) return fail(v.error());
        json::Array arr;
        for (const auto& [k, val] : pairs) arr.emplace_back(json::Array{k, val});
        out.body["headers"] = std::move(arr);
        out.local.headers = std::move(pairs);
    }
    if (const auto mirrors = p.all("mirror"); !mirrors.empty()) {
        if (mirrors.size() > dlcore::kMaxMirrors) return fail("at most 8 --mirror URLs are allowed");
        json::Array arr;
        for (std::size_t i = 0; i < mirrors.size(); ++i) {
            const std::string m = dlcore::trim_ascii(mirrors[i]);
            const auto u = dlcore::parse_url(m);
            const std::string scheme = u ? dlcore::to_lower_ascii(u->scheme) : std::string();
            if (!u || (scheme != "http" && scheme != "https")) {
                return fail("mirror " + std::to_string(i + 1) + ": only http(s) URLs are allowed");
            }
            if (auto v = dlcore::validate_source(m); !v) {
                return fail("mirror " + std::to_string(i + 1) + ": " + v.error());
            }
            arr.emplace_back(m);
            out.local.mirrors.push_back(m);
        }
        out.body["mirrors"] = std::move(arr);
    }
    if (const auto oc = p.get("on-conflict")) {
        out.body["conflict"] = *oc;
        out.local.conflict = *oc == "skip"        ? dlcore::ConflictPolicy::Skip
                             : *oc == "overwrite" ? dlcore::ConflictPolicy::Overwrite
                                                  : dlcore::ConflictPolicy::Rename;
    }
    return CliResult<AddRequest>::ok(std::move(out));
}

CliResult<std::string> read_text_file(const std::string& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in) return CliResult<std::string>::err({"invalid", path + ": cannot open file"});
    std::ostringstream oss;
    oss << in.rdbuf();
    return CliResult<std::string>::ok(oss.str());
}

CliResult<void> write_text_file(const std::string& path, const std::string& text) {
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    out << text << '\n';
    out.flush();
    if (!out) return CliResult<void>::err({"error", path + ": cannot write file"});
    return CliResult<void>::ok();
}

// --local: the pre-remote behaviour of list/add/export/import on the state folder.
CliResult<Output> run_local(std::string_view cmd, const Globals& g, const Parsed& p) {
    dlcore::Manager mgr(g.state_dir());
    struct ShutdownGuard {
        dlcore::Manager& m;
        ~ShutdownGuard() { m.shutdown(); }
    } guard{mgr};

    if (cmd == "list") {
        json::Array arr;
        std::ostringstream human;
        const auto snaps = mgr.snapshots();
        for (const auto& s : snaps) {
            arr.push_back(dlcore::snapshot_to_json(s));
            human << "#" << s.id << " [" << dlcore::status_name(s.status) << "] " << s.name << " ("
                  << dlcore::human_size(s.downloaded);
            if (s.total) human << " / " << dlcore::human_size(*s.total);
            human << ")\n";
        }
        std::string text = snaps.empty() ? std::string("No downloads.") : human.str();
        if (!text.empty() && text.back() == '\n') text.pop_back();
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(text)));
    }
    if (cmd == "add") {
        auto req = build_add(p, false);  // nothing runs locally: always queued paused
        if (!req) return CliResult<Output>::err(req.error());
        auto id = mgr.try_add(std::move(req.value().local));
        if (!id) return CliResult<Output>::err(error_from_message(id.error()));
        json::Object d;
        d["id"] = id.value();
        return CliResult<Output>::ok(
            make_output(json::Value(std::move(d)), "Added download #" + std::to_string(id.value())));
    }
    if (cmd == "export") {
        const std::string exported = mgr.export_queue();
        if (const auto file = p.get("file")) {
            if (auto w = write_text_file(*file, exported); !w) return CliResult<Output>::err(w.error());
            return CliResult<Output>::ok(make_output(json::Value(*file), "Exported queue to " + *file));
        }
        return CliResult<Output>::ok(make_output(parse_body(exported), exported));
    }
    // import
    auto text = read_text_file(*p.get("file"));
    if (!text) return CliResult<Output>::err(text.error());
    auto rep = mgr.import_queue(text.value(), p.has("start"));
    if (!rep) return CliResult<Output>::err({"invalid", rep.error()});
    json::Array added;
    for (const auto id : rep.value().added) added.emplace_back(id);
    json::Array skipped;
    for (const auto& [url, reason] : rep.value().skipped) {
        json::Object o;
        o["url"] = url;
        o["reason"] = reason;
        skipped.emplace_back(std::move(o));
    }
    json::Object d;
    d["added"] = std::move(added);
    d["skipped"] = std::move(skipped);
    return CliResult<Output>::ok(make_output(
        json::Value(std::move(d)),
        "Imported " + std::to_string(rep.value().added.size()) + " downloads (" +
            std::to_string(rep.value().skipped.size()) + " skipped)"));
}

// Polls each download until it completes or fails. The error is the most severe failure.
CliResult<Output> run_wait(const Globals& g, const Parsed& p) {
    auto remote = remote_for(g);
    if (!remote) return CliResult<Output>::err(remote.error());
    std::vector<std::uint64_t> pending;
    for (const auto& s : p.all("ids")) {
        const auto id = parse_number<std::uint64_t>(s);
        if (!id) return CliResult<Output>::err({"invalid", "invalid download id: " + s});
        pending.push_back(*id);
    }
    std::optional<std::uint64_t> timeout_secs;
    if (const auto t = p.get("timeout")) {
        timeout_secs = parse_number<std::uint64_t>(*t);
        if (!timeout_secs) return CliResult<Output>::err({"invalid", "invalid --timeout value: " + *t});
    }
    const auto started = std::chrono::steady_clock::now();
    std::map<std::uint64_t, CliResult<std::string>> done;
    while (!pending.empty()) {
        std::vector<std::uint64_t> still;
        for (const auto id : pending) {
            auto text = call(remote.value(), "GET", "/downloads/" + std::to_string(id));
            if (!text) {
                done.insert_or_assign(id, CliResult<std::string>::err(text.error()));
                continue;
            }
            const json::Value snap = parse_body(text.value());
            std::string status;
            if (const auto* s = snap.get("status"); s != nullptr && s->as_string()) {
                status = std::string(*s->as_string());
            }
            const std::string lower = dlcore::to_lower_ascii(status);
            if (lower == "completed") {
                done.insert_or_assign(id, CliResult<std::string>::ok(status));
            } else if (lower == "error") {
                std::string message = "download failed";
                if (const auto* e = snap.get("error"); e != nullptr && e->as_string()) {
                    message = std::string(*e->as_string());
                }
                done.insert_or_assign(
                    id, CliResult<std::string>::err(error_from_message(std::move(message))));
            } else {
                still.push_back(id);
            }
        }
        if (still.empty()) break;
        if (timeout_secs &&
            std::chrono::steady_clock::now() - started >= std::chrono::seconds(*timeout_secs)) {
            for (const auto id : still) {
                done.insert_or_assign(
                    id, CliResult<std::string>::err(
                            {"timeout", "timed out waiting for download " + std::to_string(id)}));
            }
            break;
        }
        pending = std::move(still);
        std::this_thread::sleep_for(1s);
    }

    json::Array rows;
    std::string human;
    std::optional<CliError> worst;
    std::string failures;
    for (const auto& [id, res] : done) {
        if (res) {
            json::Object row;
            row["id"] = id;
            row["status"] = res.value();
            rows.emplace_back(std::move(row));
            human += std::to_string(id) + " " + res.value() + "\n";
            continue;
        }
        if (!worst || res.error().exit_code() > worst->exit_code()) worst = res.error();
        if (!failures.empty()) failures += "; ";
        failures += "#" + std::to_string(id) + ": " + res.error().message;
    }
    if (worst) return CliResult<Output>::err({worst->code, failures});
    if (!human.empty()) human.pop_back();
    return CliResult<Output>::ok(make_output(json::Value(std::move(rows)), std::move(human)));
}

CliResult<Output> run_serve(const Globals& g, const Parsed& p) {
    dlcore::Manager mgr(g.state_dir());
    dlcore::RemoteSettings rs = mgr.settings().remote;
    rs.enabled = true;
    if (const auto bind = p.get("bind")) rs.bind = *bind;
    if (g.token) rs.token = *g.token;
    // The token is passed to the server only; it is never written to settings.json.
    auto server = dlcore::RemoteServer::start(mgr, rs);
    if (!server) {
        mgr.shutdown();
        return CliResult<Output>::err(error_from_message(server.error()));
    }
    install_interrupt_handlers();
    const std::string address = server.value()->address();
    std::cerr << "Remote control listening on " << address << '\n';
    if (g.json) {
        json::Object d;
        d["listening"] = address;
        print_json(envelope_ok(json::Value(std::move(d))));
    }
    while (!g_interrupted.load()) {
        std::this_thread::sleep_for(100ms);
    }
    server.value()->stop();
    server.value().reset();
    mgr.shutdown();
    return CliResult<Output>::ok(printed_output(kExitOk));
}

// ---------------------------------------------------------------- doctor ---

struct Check {
    std::string id;
    std::string status;
    std::string message;
    std::optional<std::string> hint;

    Check&& with_hint(std::string h) && {
        hint = std::move(h);
        return std::move(*this);
    }
};

Check check(std::string id, std::string status, std::string message) {
    return Check{std::move(id), std::move(status), std::move(message), std::nullopt};
}

unsigned long current_pid() noexcept {
#ifdef _WIN32
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

std::optional<std::filesystem::path> current_exe_dir() {
    std::error_code ec;
#ifdef _WIN32
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size()) return std::nullopt;
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
#else
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return std::nullopt;
    return exe.parent_path();
#endif
}

// Creates and removes a probe file; the error carries the reason.
std::optional<std::string> not_writable(const std::filesystem::path& dir) {
    const auto probe = dir / (".dlx-doctor-" + std::to_string(current_pid()));
    {
        std::ofstream out(probe, std::ios::binary | std::ios::trunc);
        if (!out) return std::string("cannot create a file");
    }
    std::error_code ec;
    std::filesystem::remove(probe, ec);
    return std::nullopt;
}

Check state_dir_check(const std::filesystem::path& dir) {
    std::error_code ec;
    const std::string shown = dir.string();
    if (!std::filesystem::exists(dir, ec)) {
        return check("state-dir", "warn", shown + " does not exist yet")
            .with_hint("It is created on first use; set --data-dir or DOWNLOADER_STATE_DIR to "
                       "choose another.");
    }
    if (const auto e = not_writable(dir)) {
        return check("state-dir", "fail", shown + " is not writable: " + *e)
            .with_hint("Fix the permissions or point --data-dir / DOWNLOADER_STATE_DIR elsewhere.");
    }
    return check("state-dir", "ok", shown);
}

std::pair<Check, dlcore::Settings> settings_check(const std::filesystem::path& dir) {
    const auto path = dir / "settings.json";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return {check("settings", "ok", "settings.json readable (defaults when missing)"),
                dlcore::Settings::defaults()};
    }
    std::ifstream in(path, std::ios::binary);
    std::ostringstream oss;
    if (in) oss << in.rdbuf();
    const auto parsed = in ? json::parse(oss.str()) : json::ParseResult{};
    if (!parsed) {
        const std::string why = in ? parsed.error : std::string("cannot read the file");
        return {check("settings", "fail", "settings.json: " + why)
                    .with_hint("Repair or delete settings.json in the state directory."),
                dlcore::Settings::defaults()};
    }
    return {check("settings", "ok", "settings.json readable (defaults when missing)"),
            dlcore::Settings::from_json(*parsed.value)};
}

std::vector<Check> download_checks(std::filesystem::path folder) {
    if (folder.empty()) folder = dlcore::default_download_dir();
    std::vector<Check> out;
    std::error_code ec;
    const std::string shown = folder.string();
    if (!std::filesystem::exists(folder, ec)) {
        out.push_back(check("download-dir", "warn", shown + " does not exist yet")
                          .with_hint("It is created when the first download starts."));
    } else if (const auto e = not_writable(folder)) {
        out.push_back(check("download-dir", "fail", shown + " is not writable: " + *e)
                          .with_hint("Choose another folder with `dlxctl add --dir` or in the "
                                     "app settings."));
    } else {
        out.push_back(check("download-dir", "ok", shown));
    }
    constexpr std::uint64_t kLowSpace = 1ULL << 30U;
    if (const auto free_b = dlcore::free_space(folder)) {
        const std::string msg = dlcore::human_size(*free_b) + " free";
        if (*free_b < kLowSpace) {
            out.push_back(check("disk-space", "warn", msg)
                              .with_hint("Large downloads may be refused with `not enough disk "
                                         "space:`."));
        } else {
            out.push_back(check("disk-space", "ok", msg));
        }
    } else {
        out.push_back(check("disk-space", "ok", "free space unknown on this platform"));
    }
    return out;
}

Check remote_check(const std::string& endpoint, const std::optional<std::string>& token) {
    const auto base = parse_endpoint(endpoint);
    if (!base) return check("remote", "fail", base.error().message).with_hint("Fix --endpoint.");
    const auto resp = http_exchange("GET", base.value() + "/version", token, std::nullopt, 2s, false);
    if (!resp) {
        return check("remote", "warn", "no manager listening at " + endpoint)
            .with_hint("Start one with `dlxctl serve` (or enable remote control in the app).");
    }
    const int code = resp.value().status;
    if (code >= 200 && code < 300) {
        return check("remote", "ok",
                     endpoint + (token ? " reachable, token accepted" : " reachable"));
    }
    if (code == 401 || code == 403) {
        if (!token) {
            return check("remote", "warn", endpoint + " reachable; no token to test")
                .with_hint("Set DOWNLOADER_REMOTE_TOKEN.");
        }
        return check("remote", "fail", endpoint + " rejected the token")
            .with_hint("Use the token the manager was started with (DOWNLOADER_REMOTE_TOKEN).");
    }
    return check("remote", "warn", endpoint + " answered HTTP " + std::to_string(code));
}

Check native_host_check(const std::filesystem::path& state_dir) {
    using dlcore::browser::BrowserKind;
    struct Named {
        BrowserKind kind;
        std::string_view name;
    };
    static constexpr Named browsers[] = {
        {BrowserKind::Chrome, "Chrome"}, {BrowserKind::Brave, "Brave"}, {BrowserKind::Edge, "Edge"}};
    std::vector<std::string> registered;
    std::vector<std::string> issues;
    for (const auto& b : browsers) {
        const auto st = dlcore::browser::check_registration(state_dir, b.kind);
        std::error_code ec;
        if (st.registered) {
            registered.emplace_back(b.name);
        } else if (!st.manifest_path.empty() && std::filesystem::exists(st.manifest_path, ec)) {
            issues.push_back(std::string(b.name) + ": " +
                             (st.detail.empty() ? std::string("host path missing") : st.detail));
        }
    }
    const auto join = [](const std::vector<std::string>& parts, std::string_view sep) {
        std::string out;
        for (const auto& s : parts) {
            if (!out.empty()) out += sep;
            out += s;
        }
        return out;
    };
    if (!issues.empty()) {
        return check("native-host", "warn", join(issues, "; "))
            .with_hint("Register the connector again from the app's browser settings.");
    }
    if (registered.empty()) {
        return check("native-host", "warn", "no browser connector registered")
            .with_hint("Optional: register it from the app's browser settings.");
    }
    return check("native-host", "ok", "registered for " + join(registered, ", "));
}

Check binaries_check() {
    const auto dir = current_exe_dir();
    if (!dir) return check("binaries", "warn", "cannot locate this executable");
#ifdef _WIN32
    constexpr std::string_view kExeSuffix = ".exe";
#else
    constexpr std::string_view kExeSuffix;
#endif
    const auto found = [&](std::string_view base) {
        std::error_code ec;
        return std::filesystem::is_regular_file(*dir / (std::string(base) + std::string(kExeSuffix)),
                                                ec);
    };
    std::string message = "dlxctl " + std::string(dlcore::kAppVersion);
    std::string missing;
    for (const std::string_view base : {"dlx", "downloader-host"}) {
        if (found(base)) {
            message += ", " + std::string(base);
        } else {
            if (!missing.empty()) missing += ", ";
            missing += base;
        }
    }
    message += found("downloader-gui") ? ", downloader-gui (GUI)"
                                       : ", downloader-gui (GUI, not installed)";
    message += " in " + dir->string();
    if (missing.empty()) return check("binaries", "ok", message);
    return check("binaries", "warn", message + "; missing " + missing)
        .with_hint("Keep dlx, dlxctl and downloader-host in the same folder.");
}

Check site_check(std::string id, const std::string& url) {
    const auto resp = http_exchange("GET", url, std::nullopt, std::nullopt, 5s, true);
    if (!resp) {
        return check(std::move(id), "warn", url + " unreachable: " + resp.error().message)
            .with_hint("Check connectivity, DNS or the proxy settings.");
    }
    return check(std::move(id), "ok",
                 url + " reachable (HTTP " + std::to_string(resp.value().status) + ")");
}

Check modules_check(const std::filesystem::path& state_dir, const dlcore::Settings& settings) {
    std::uint64_t approved = 0;
    std::uint64_t unapproved = 0;
    std::uint64_t broken = 0;
    for (const auto& m : dlcore::modules::list_modules(settings.modules,
                                                       dlcore::modules::modules_dir_for(state_dir))) {
        if (m.builtin) continue;
        if (m.problem) ++broken;
        else if (m.approved) ++approved;
        else ++unapproved;
    }
    const std::string msg = std::string(settings.modules.enabled ? "enabled" : "disabled") + ", " +
                            std::to_string(approved) + " approved, " + std::to_string(unapproved) +
                            " unapproved, " + std::to_string(broken) + " broken";
    if (broken > 0) {
        return check("modules", "warn", msg).with_hint("Run `dlxctl modules list` to see the problems.");
    }
    if (settings.modules.enabled && unapproved > 0) {
        return check("modules", "warn", msg)
            .with_hint("Unapproved modules do not run; `dlxctl modules approve ID` after reviewing them.");
    }
    return check("modules", "ok", msg);
}

CliResult<Output> run_modules(const Globals& g, const Parsed& p) {
    namespace mods = dlcore::modules;
    const auto dir = g.state_dir();
    const auto settings_json = dir / "settings.json";
    const auto mdir = mods::modules_dir_for(dir);
    const std::string action(*p.get("action"));
    const auto id = p.get("id");
    if (action != "list" && action != "approve" && action != "revoke" && action != "enable" &&
        action != "disable") {
        return CliResult<Output>::err(
            {"invalid", "unknown modules action: " + action + " (list, approve, revoke, enable, disable)"});
    }
    if (p.get("sha256") && action != "approve") {
        return CliResult<Output>::err({"invalid", "--sha256 is only valid with approve"});
    }
    if ((action == "approve" || action == "revoke") && !id) {
        return CliResult<Output>::err({"invalid", "modules " + action + " needs a module id"});
    }
    if ((action == "list" || action == "enable" || action == "disable") && id) {
        return CliResult<Output>::err({"invalid", "modules " + action + " takes no module id"});
    }

    if (action == "list") {
        const auto settings = dlcore::Settings::load(settings_json);
        const auto list = mods::list_modules(settings.modules, mdir);
        std::string human = std::string("modules ") + (settings.modules.enabled ? "enabled" : "disabled") +
                            " (" + mdir.string() + ")";
        for (const auto& m : list) {
            human += "\n" + m.id + "  " + m.version + "  " +
                     (m.builtin ? "built-in" : m.problem ? "error: " + *m.problem
                                              : m.approved ? "approved" : "not approved");
            if (!m.builtin && !m.sha256.empty()) human += "  sha256:" + m.sha256;
        }
        return CliResult<Output>::ok(make_output(mods::module_list_to_json(list), std::move(human)));
    }
    if (action == "approve") {
        const auto sha = p.get("sha256");
        std::optional<std::string_view> expected;
        if (sha) expected = *sha;
        auto res = mods::approve_in_file(settings_json, mdir, *id, expected);
        if (!res) return CliResult<Output>::err({"module", res.error()});
        const auto& sum = res.value();
        return CliResult<Output>::ok(make_output(
            mods::summary_to_json(sum),
            "approved " + sum.id + " " + sum.version + " (sha256:" + sum.sha256 + ", runs " +
                sum.program.string() + ")"));
    }
    if (action == "revoke") {
        auto res = mods::revoke_in_file(settings_json, *id);
        if (!res) return CliResult<Output>::err({"module", res.error()});
        json::Object d;
        d["id"] = std::string(*id);
        d["revoked"] = res.value();
        return CliResult<Output>::ok(make_output(
            json::Value(std::move(d)),
            res.value() ? "revoked " + std::string(*id) : std::string(*id) + " was not approved"));
    }
    const bool enable = action == "enable";
    if (auto res = mods::set_enabled_in_file(settings_json, enable); !res) {
        return CliResult<Output>::err(error_from_message(res.error()));
    }
    json::Object d;
    d["enabled"] = enable;
    return CliResult<Output>::ok(
        make_output(json::Value(std::move(d)), enable ? "modules enabled" : "modules disabled"));
}

CliResult<Output> run_doctor(const Globals& g, const Parsed& p) {
    const auto dir = g.state_dir();
    std::vector<Check> checks;
    checks.push_back(state_dir_check(dir));
    auto [settings_result, settings] = settings_check(dir);
    checks.push_back(std::move(settings_result));
    for (auto& c : download_checks(settings.download_dir)) checks.push_back(std::move(c));
    checks.push_back(g.token ? check("token", "ok", "DOWNLOADER_REMOTE_TOKEN or --token present")
                             : check("token", "warn", "no token set")
                                   .with_hint("Set DOWNLOADER_REMOTE_TOKEN (`dlxctl generate-token` "
                                              "makes one)."));
    checks.push_back(remote_check(g.endpoint, g.token));
    checks.push_back(modules_check(dir, settings));
    checks.push_back(native_host_check(dir));
    checks.push_back(binaries_check());
    if (p.has("online")) {
        checks.push_back(site_check("net-youtube", "https://www.youtube.com"));
        checks.push_back(site_check("net-twitter-syndication", "https://cdn.syndication.twimg.com"));
    }

    std::uint64_t ok = 0;
    std::uint64_t warn = 0;
    std::uint64_t fail = 0;
    for (const auto& c : checks) {
        if (c.status == "ok") ++ok;
        else if (c.status == "warn") ++warn;
        else ++fail;
    }
    if (g.json) {
        json::Array arr;
        for (const auto& c : checks) {
            json::Object o;
            o["id"] = c.id;
            o["status"] = c.status;
            o["message"] = c.message;
            if (c.hint) o["hint"] = *c.hint;
            arr.emplace_back(std::move(o));
        }
        json::Object summary;
        summary["ok"] = ok;
        summary["warn"] = warn;
        summary["fail"] = fail;
        json::Object data;
        data["version"] = std::string(dlcore::kAppVersion);
        data["checks"] = std::move(arr);
        data["summary"] = std::move(summary);
        if (fail == 0) {
            print_json(envelope_ok(json::Value(std::move(data))));
        } else {
            json::Value env =
                envelope_err({"doctor", std::to_string(fail) + " check(s) failed"});
            std::get<json::Object>(env.data)["data"] = json::Value(std::move(data));
            print_json(env);
        }
    } else {
        for (const auto& c : checks) {
            std::cout << std::left << std::setw(7) << ("[" + c.status + "]") << std::setw(17) << c.id
                      << ' ' << c.message << '\n';
            if (c.hint) std::cout << std::string(25, ' ') << "hint: " << *c.hint << '\n';
        }
        std::cout << ok << " ok, " << warn << " warn, " << fail << " fail\n" << std::flush;
    }
    return CliResult<Output>::ok(printed_output(fail > 0 ? kExitFailed : kExitOk));
}

// -------------------------------------------------------------- dispatch ---

CliResult<Output> run_command(const CommandSpec& spec, const Globals& g, const Parsed& p) {
    const std::string_view cmd = spec.name;

    if (g.local && (cmd == "list" || cmd == "add" || cmd == "export" || cmd == "import")) {
        return run_local(cmd, g, p);
    }
    if (g.local && spec.route) {
        return CliResult<Output>::err(
            {"invalid", "--local supports list, add, export and import only"});
    }

    if (cmd == "doctor") return run_doctor(g, p);
    if (cmd == "modules") return run_modules(g, p);
    if (cmd == "schema") {
        // Always the envelope, with or without --json (like `help --json`).
        print_json(envelope_ok(full_schema()));
        return CliResult<Output>::ok(printed_output(kExitOk));
    }
    if (cmd == "serve") return run_serve(g, p);
    if (cmd == "wait") return run_wait(g, p);

    if (cmd == "generate-token") {
        auto tok = dlcore::generate_remote_token();
        if (!tok) return CliResult<Output>::err(error_from_message(tok.error()));
        json::Object d;
        d["token"] = tok.value();
        return CliResult<Output>::ok(make_output(json::Value(std::move(d)), tok.value()));
    }
    if (cmd == "crawl") {
        const auto depth = parse_number<std::uint32_t>(*p.get("depth"));
        const auto pages = parse_number<std::uint32_t>(*p.get("pages"));
        if (!depth || !pages) return CliResult<Output>::err({"invalid", "invalid --depth or --pages"});
        auto http = dlcore::make_native_http_client();
        auto res = dlcore::protocols::crawl_links(*http, *p.get("url"), *depth, *pages);
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        std::string human;
        for (const auto& u : res.value()) {
            arr.emplace_back(u);
            human += (human.empty() ? "" : "\n") + u;
        }
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(human)));
    }
    if (cmd == "ftp") {
        auto res = dlcore::protocols::list_ftp(*p.get("url"));
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        std::string human;
        for (const auto& e : res.value()) {
            arr.emplace_back(e);
            human += (human.empty() ? "" : "\n") + e;
        }
        return CliResult<Output>::ok(make_output(json::Value(std::move(arr)), std::move(human)));
    }
    if (cmd == "register-browser") {
        auto res = dlcore::browser::register_native_host(g.state_dir(), *p.get("host"));
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        json::Array arr;
        for (const auto& path : res.value()) arr.emplace_back(path.string());
        return CliResult<Output>::ok(
            make_output(json::Value(std::move(arr)), "Registered browser native messaging host."));
    }
    if (cmd == "unregister-browser") {
        if (auto res = dlcore::browser::unregister_native_host(g.state_dir()); !res) {
            return CliResult<Output>::err(error_from_message(res.error()));
        }
        return CliResult<Output>::ok(
            make_output(json::Value(true), "Unregistered browser native messaging host."));
    }

    // Remote commands with a single call.
    if (cmd == "list") return remote_simple(g, "GET", "/downloads");
    if (cmd == "start-all") return remote_simple(g, "POST", "/start-all");
    if (cmd == "pause-all") return remote_simple(g, "POST", "/pause-all");
    if (cmd == "status" || cmd == "start" || cmd == "pause" || cmd == "remove") {
        const auto id = id_arg(p, "id");
        if (!id) return CliResult<Output>::err({"invalid", "invalid download id: " + *p.get("id")});
        const std::string path = "/downloads/" + std::to_string(*id);
        if (cmd == "status") return remote_simple(g, "GET", path);
        if (cmd == "remove") return remote_simple(g, "DELETE", path);
        return remote_simple(g, "POST", path + "/" + std::string(cmd));
    }
    if (cmd == "add") {
        auto token_check = remote_for(g);
        if (!token_check) return CliResult<Output>::err(token_check.error());
        auto req = build_add(p, true);
        if (!req) return CliResult<Output>::err(req.error());
        return remote_simple(g, "POST", "/downloads",
                             json::dump_compact(json::Value(std::move(req.value().body))));
    }
    if (cmd == "export") {
        auto out = remote_simple(g, "GET", "/export");
        if (!out) return out;
        if (const auto file = p.get("file")) {
            if (auto w = write_text_file(*file, out.value().human); !w) {
                return CliResult<Output>::err(w.error());
            }
            return CliResult<Output>::ok(make_output(json::Value(*file), "Exported queue to " + *file));
        }
        return out;
    }
    if (cmd == "import") {
        auto token_check = remote_for(g);
        if (!token_check) return CliResult<Output>::err(token_check.error());
        const std::string file = *p.get("file");
        auto text = read_text_file(file);
        if (!text) return CliResult<Output>::err(text.error());
        if (const auto parsed = json::parse(text.value()); !parsed) {
            return CliResult<Output>::err({"invalid", file + ": " + parsed.error});
        }
        return remote_simple(g, "POST",
                             std::string("/import?start=") + (p.has("start") ? "1" : "0"),
                             std::move(text).value());
    }
    return CliResult<Output>::err({"invalid", "unknown command: " + std::string(cmd)});
}

// `help [COMMAND...] [--json]`.
int run_help(const Globals& g, const Parsed& p) {
    const auto words = p.all("command");
    const CommandSpec* target = nullptr;
    if (!words.empty()) {
        target = find_command(words.front());
        if (target == nullptr || words.size() > 1) {
            const std::string bad = target == nullptr ? words.front() : words[1];
            const CliError e{"invalid", "unknown command \"" + bad + "\"; run \"dlxctl help\""};
            if (g.json) {
                print_json(envelope_err(e));
            } else {
                std::cerr << "error: " << e.message << '\n';
            }
            return e.exit_code();
        }
    }
    if (g.json) {
        print_json(envelope_ok(target != nullptr ? command_schema(*target) : full_schema()));
    } else if (target != nullptr) {
        print_command_help(std::cout, *target);
    } else {
        print_main_help(std::cout);
    }
    return kExitOk;
}

int finish(const CliResult<Output>& result, const Globals& g) {
    if (!result) {
        if (g.json) {
            print_json(envelope_err(result.error()));
        } else {
            std::cerr << result.error().message << '\n';
        }
        return result.error().exit_code();
    }
    const Output& out = result.value();
    if (out.printed) return out.exit_code;
    if (g.json) {
        print_json(envelope_ok(out.data));
    } else if (out.human.empty() && !out.data.is_null()) {
        std::cout << json::dump_pretty(out.data) << '\n';
    } else {
        std::cout << out.human << '\n';
    }
    return kExitOk;
}

}  // namespace

int main(int argc, char* argv[]) {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // UTF-8 arguments: on Windows argv is in the ANSI code page, and these become paths.
    std::vector<std::string> args = dlcore::utf8_args(argc, argv);
    if (!args.empty()) args.erase(args.begin());
    Globals g;
    if (const char* env = std::getenv("DOWNLOADER_REMOTE_TOKEN"); env != nullptr && *env != '\0') {
        g.token = env;
    }

    std::size_t i = 0;
    const CommandSpec* spec = nullptr;
    for (; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-h" || a == "--help") {
            print_main_help(std::cout);
            return kExitOk;
        }
        if (a == "-V" || a == "--version") {
            std::cout << "dlxctl " << dlcore::kAppVersion << '\n';
            return kExitOk;
        }
        if (const auto gm = take_global(args, i, g); gm == GlobalMatch::Consumed) {
            continue;
        } else if (gm == GlobalMatch::Missing) {
            return usage_error("a value is required for '" + a + "' but none was supplied", nullptr);
        }
        if (a.starts_with("-")) return usage_error("unexpected argument '" + a + "' found", nullptr);
        spec = find_command(a);
        if (spec == nullptr) return usage_error("unrecognized subcommand '" + a + "'", nullptr);
        ++i;
        break;
    }
    if (spec == nullptr) {
        print_main_help(std::cerr);
        return kExitUsage;
    }

    auto parsed = parse_command_args(*spec, args, i, g);
    if (parsed.help) {
        print_command_help(std::cout, *spec);
        return kExitOk;
    }
    if (parsed.error) return usage_error(*parsed.error, spec);
    if (spec->name == "add" && parsed.parsed.has("video") && parsed.parsed.has("audio")) {
        return usage_error("the argument '--audio' cannot be used with '--video'", spec);
    }
    if (spec->name == "help") return run_help(g, parsed.parsed);
    return finish(run_command(*spec, g, parsed.parsed), g);
}
