#pragma once

#include <utility>
#include <vector>

namespace carnet {

// A folder's cloud in the graph: a free outline around its notes, the same as Carnet for Android's.
// It starts as the hull of a ring around each note, then each point of the hull sinks toward the
// group's middle until it is `pad` from its nearest note, at most a pad and a quarter deep and
// never nearer than half a pad to the lines joining the notes, and the outline is smoothed. So it
// hugs the notes, bends in where they leave a gap and has no set shape.
std::vector<std::pair<float, float>> cloudOutline(const std::vector<std::pair<float, float>>& points, float pad);

} // namespace carnet
