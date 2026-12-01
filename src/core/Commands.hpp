// Strontium - client command parsing (no LeviLamina dependency).

#pragma once

#include <string>
#include <string_view>

namespace sr {

enum class CommandKind { NotOurs, Status, On, Off, Toggle, Reload, Stats, UiProfile, Sample, Diagnose, Symbols, Bench, BenchStop, Help, Invalid };

struct ParsedCommand {
    CommandKind kind = CommandKind::NotOurs;
    std::string error;
    int seconds = 10; // Bench phase length, or sampling length for Sample / Diagnose.
};

// Accepts "/strontium ...", "/stro ...", and the same with a leading '.' (chat).
ParsedCommand parseCommand(std::string_view text);

} // namespace sr
