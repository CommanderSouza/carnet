#include "check.h"
#include "find.h"

#include <cstdlib>

using namespace carnet;

int main() {
  using Matches = std::vector<Match>;
  check(findMatches("Water the ferns, then water the roses", "water", false) == Matches{{0, 5}, {22, 27}}, "any case");
  check(findMatches("Water the ferns, then water the roses", "water", true) == Matches{{22, 27}}, "matching case");
  check(findMatches("maçã, MAÇÃ", "maçã", false) == Matches{{0, 6}, {8, 14}}, "accented letters in any case, in bytes");
  check(findMatches("a.b axb", "a.b", false) == Matches{{0, 3}}, "marks are only themselves");
  check(findMatches("- [ ] one (two)", "[ ] one (", false) == Matches{{2, 11}}, "brackets are only themselves");
  check(findMatches("aaaa", "aa", false) == Matches{{0, 2}, {2, 4}}, "no overlaps");
  check(findMatches("one\ntwo", "one\ntwo", false).size() == 1, "across a line break");
  check(findMatches("text", "", false).empty() && findMatches("", "text", false).empty(), "nothing to find");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
