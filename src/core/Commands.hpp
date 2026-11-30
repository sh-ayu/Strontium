// Strontium - client command parsing (no LeviLamina dependency).

#pragma once

#include <string>
#include <string_view>

namespace sr {

enum class CommandKind { NotOurs, Status, On, Off, Toggle, Reload, Stats, UiProfile, Bench, BenchStop, Help, Invalid };

struct ParsedCommand {
    CommandKind kind = CommandKind::NotOurs;
    std::string error;
    int seconds = 10; // Bench measurement length per phase.
};

// Accepts "/strontium ...", "/stro ...", and the same with a leading '.' (chat).
ParsedCommand parseCommand(std::string_view text);

} // namespace sr
