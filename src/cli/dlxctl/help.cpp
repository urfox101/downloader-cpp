// dlxctl help text, usage errors and the `help` command.
#include "dlxctl.hpp"

#include "dlcore/ipc.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <utility>

namespace dlxctl {

namespace {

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

// Every option list ends with the global options and -h.
void append_global_rows(std::vector<std::pair<std::string, std::string>>& rows) {
    for (const auto& g : global_args()) rows.emplace_back(arg_label(g), arg_help_text(g));
    rows.emplace_back("-h, --help", "Print help");
}

}  // namespace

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
    append_global_rows(options);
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
    append_global_rows(options);
    options.emplace_back("-V, --version", "Print version");
    print_rows(os, options);
}

int usage_error(const std::string& message, const CommandSpec* c) {
    std::cerr << "error: " << message << "\n\nUsage: "
              << (c != nullptr ? usage_line(*c) : std::string("dlxctl [OPTIONS] <COMMAND>"))
              << "\n\nFor more information, try '--help'.\n";
    return kExitUsage;
}

int run_help(const Globals& g, const Parsed& p) {
    const auto& words = p.all("command");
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

}  // namespace dlxctl
