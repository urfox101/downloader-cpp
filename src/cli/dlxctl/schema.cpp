// dlxctl machine-readable schema (`schema`, `help --json`).
#include "dlxctl.hpp"

#include "dlcore/ipc.hpp"
#include "dlcore/protocols/protocols.hpp"

#include <utility>

namespace dlxctl {

namespace {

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

}  // namespace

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

namespace {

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

}  // namespace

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

}  // namespace dlxctl
