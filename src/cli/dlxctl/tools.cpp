// dlxctl commands that need no running manager: token, crawl, FTP listing, browser host.
#include "dlxctl.hpp"

#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/protocols/protocols.hpp"

#include <utility>

namespace dlxctl {

namespace {

// One item per line for humans, a JSON array of strings for --json.
Output lines_output(std::vector<std::string> items) {
    std::string human;
    for (const auto& item : items) {
        if (!human.empty()) human += '\n';
        human += item;
    }
    json::Array arr;
    arr.reserve(items.size());
    for (auto& item : items) arr.emplace_back(std::move(item));
    return make_output(json::Value(std::move(arr)), std::move(human));
}

}  // namespace

CliResult<Output> run_tool(std::string_view cmd, const Globals& g, const Parsed& p) {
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
        return CliResult<Output>::ok(lines_output(std::move(res).value()));
    }
    if (cmd == "ftp") {
        auto res = dlcore::protocols::list_ftp(*p.get("url"));
        if (!res) return CliResult<Output>::err(error_from_message(res.error()));
        return CliResult<Output>::ok(lines_output(std::move(res).value()));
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
    return CliResult<Output>::err({"invalid", "unknown command: " + std::string(cmd)});
}

}  // namespace dlxctl
