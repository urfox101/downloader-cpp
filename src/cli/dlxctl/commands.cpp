// dlxctl command table: every command's arguments, help text and remote route.
#include "dlxctl.hpp"

#include <utility>

namespace dlxctl {

namespace {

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

}  // namespace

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

}  // namespace dlxctl
