// dlxctl commands that need no running manager: token, crawl, FTP listing, browser host.
#include "dlxctl.hpp"

#include "dlcore/http_client.hpp"
#include "dlcore/ipc.hpp"
#include "dlcore/protocols/protocols.hpp"

#include <utility>

namespace dlxctl {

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
    return CliResult<Output>::err({"invalid", "unknown command: " + std::string(cmd)});
}

}  // namespace dlxctl
