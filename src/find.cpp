#include "find.h"

#include <glib.h>

#include <memory>
#include <string>

namespace carnet {

std::vector<Match> findMatches(std::string_view text, std::string_view phrase, bool matchCase) {
  std::vector<Match> matches;
  if (phrase.empty() || text.empty()) {
    return matches;
  }
  // Kept from call to call: a table or a reading view asks for each cell and paragraph, and compiling
  // the pattern costs far more than matching one of them.
  static std::unique_ptr<GRegex, decltype(&g_regex_unref)> pattern(nullptr, g_regex_unref);
  static std::string compiled;
  static bool compiledCase = false;
  if (!pattern || compiled != phrase || compiledCase != matchCase) {
    const std::unique_ptr<char, decltype(&g_free)> escaped(
        g_regex_escape_string(phrase.data(), static_cast<gint>(phrase.size())), g_free);
    // Optimized (JIT) patterns step from match to match quickly; a plain one slows down with thousands of matches.
    const auto flags = static_cast<GRegexCompileFlags>(G_REGEX_OPTIMIZE | (matchCase ? 0 : G_REGEX_CASELESS));
    pattern.reset(g_regex_new(escaped.get(), flags, GRegexMatchFlags{}, nullptr));
    compiled = phrase;
    compiledCase = matchCase;
  }
  GMatchInfo* match = nullptr;
  if (pattern && g_regex_match_full(pattern.get(), text.data(), static_cast<gssize>(text.size()), 0,
                                    GRegexMatchFlags{}, &match, nullptr)) {
    do {
      int start = 0;
      int end = 0;
      g_match_info_fetch_pos(match, 0, &start, &end);
      matches.emplace_back(start, end);
    } while (g_match_info_next(match, nullptr));
  }
  if (match) {
    g_match_info_free(match);
  }
  return matches;
}

} // namespace carnet
