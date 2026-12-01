#include "core/Commands.hpp"

#include <cctype>
#include <charconv>
#include <vector>

namespace sr {
namespace {

std::vector<std::string> splitLowerWords(std::string_view s) {
    std::vector<std::string> out;
    std::string current;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) out.push_back(std::move(current)), current.clear();
        } else {
            current.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (!current.empty()) out.push_back(std::move(current));
    return out;
}

} // namespace

ParsedCommand parseCommand(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    if (text.empty() || (text.front() != '/' && text.front() != '.')) return {};
    text.remove_prefix(1);

    auto const words = splitLowerWords(text);
    if (words.empty() || (words[0] != "strontium" && words[0] != "stro")) return {};
    if (words.size() == 1) return {CommandKind::Status};

    std::string const& arg = words[1];
    if (arg == "sample" || arg == "diagnose") {
        CommandKind const kind = arg == "sample" ? CommandKind::Sample : CommandKind::Diagnose;
        std::string const usage = "Usage: /stro " + arg + " [3-30]";
        if (words.size() == 2) return {kind};
        if (words.size() > 3) return {CommandKind::Invalid, usage};
        int seconds = 0;
        auto const& value = words[2];
        auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), seconds);
        if (ec != std::errc{} || ptr != value.data() + value.size() || seconds < 3 || seconds > 30) {
            return {CommandKind::Invalid, usage};
        }
        ParsedCommand command{kind};
        command.seconds = seconds;
        return command;
    }
    if (arg == "bench") {
        if (words.size() == 2) return {CommandKind::Bench};
        if (words.size() > 3) return {CommandKind::Invalid, "Usage: /stro bench [5-60 | stop]"};
        if (words[2] == "stop" || words[2] == "cancel") return {CommandKind::BenchStop};
        int seconds = 0;
        auto const& value = words[2];
        auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), seconds);
        if (ec != std::errc{} || ptr != value.data() + value.size() || seconds < 5 || seconds > 60) {
            return {CommandKind::Invalid, "Usage: /stro bench [5-60 | stop]"};
        }
        ParsedCommand command{CommandKind::Bench};
        command.seconds = seconds;
        return command;
    }
    if (words.size() > 2) return {CommandKind::Invalid, "Too many arguments. Try /stro help"};
    if (arg == "status") return {CommandKind::Status};
    if (arg == "on" || arg == "enable") return {CommandKind::On};
    if (arg == "off" || arg == "disable") return {CommandKind::Off};
    if (arg == "toggle") return {CommandKind::Toggle};
    if (arg == "reload") return {CommandKind::Reload};
    if (arg == "stats") return {CommandKind::Stats};
    if (arg == "uiprofile") return {CommandKind::UiProfile};
    if (arg == "symbols") return {CommandKind::Symbols};
    if (arg == "help" || arg == "?") return {CommandKind::Help};
    return {CommandKind::Invalid, "Unknown subcommand '" + arg + "'. Try /stro help"};
}

} // namespace sr
