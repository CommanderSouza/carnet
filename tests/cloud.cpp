#include "check.h"
#include "cloud.h"

#include <algorithm>
#include <cstdlib>

int main() {
  check(carnet::cloudOutline({}, 10.0F).empty(), "no points, no outline");
  // Two pairs of notes far apart: the outline wraps them all, hugs them and is no box.
  const std::vector<std::pair<float, float>> notes = {{0, 0}, {200, 0}, {0, 30}, {200, 30}};
  const auto line = carnet::cloudOutline(notes, 20.0F);
  check(line.size() >= 24, "enough outline points");
  const auto [left, right] = std::ranges::minmax(line, {}, &std::pair<float, float>::first);
  const auto [high, low] = std::ranges::minmax(line, {}, &std::pair<float, float>::second);
  check(left.first < -10 && right.first > 210, "wraps the notes");
  check(left.first >= -21 && right.first <= 221 && high.second >= -21 && low.second <= 51, "within the pad");
  for (const auto& [x, y] : notes) {
    check(std::ranges::any_of(line, [&](const auto& p) { return p.second < y; })
              && std::ranges::any_of(line, [&](const auto& p) { return p.second > y; }),
          "note inside");
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
