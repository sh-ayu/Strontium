// Strontium - config.json reading and writing.

#pragma once

#include "core/Config.hpp"

#include <string>
#include <string_view>

namespace sr {

// Parses config.json text. Missing keys take their defaults and unknown keys are ignored.
// Throws std::exception on malformed JSON or a value of the wrong type.
ConfigData parseConfig(std::string_view text);

// The full config with every key, for writing the first config.json or filling in new keys.
std::string dumpConfig(ConfigData const& config);

// Returns the text with any missing keys filled in from the defaults, or an empty string when
// nothing is missing. User values and unknown keys are kept.
std::string addMissingKeys(std::string_view text);

} // namespace sr
