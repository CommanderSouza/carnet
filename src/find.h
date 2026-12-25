#pragma once

#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

// Find in a note: the text a reader sees or types, matched letter by letter. Toolkit-free so it
// can be tested; the same function is in Lucarne's text_tools.
namespace carnet {

using Match = std::pair<std::size_t, std::size_t>; // bytes [first, second)

// Every place `phrase` stands in `text`, in order and without overlaps.
std::vector<Match> findMatches(std::string_view text, std::string_view phrase, bool matchCase);

} // namespace carnet
