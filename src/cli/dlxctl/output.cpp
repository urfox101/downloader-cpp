// dlxctl output: error classes, the --json envelope and printing a command's result.
#include "dlxctl.hpp"

#include <iostream>
#include <utility>

namespace dlxctl {

CliError error_from_message(std::string message) {
    std::string code(dlcore::error_code(message));
    return CliError{std::move(code), std::move(message)};
}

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

}  // namespace dlxctl
