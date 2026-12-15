#include "cloud.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace carnet {

namespace {

using Point = std::pair<float, float>;

constexpr int kRing = 16;
constexpr float kMaxPoints = 240.0F;
constexpr int kSinkSteps = 8;
constexpr int kSmoothSteps = 5;

// The convex hull, counter-clockwise (Andrew's monotone chain).
std::vector<Point> hull(std::vector<Point> points) {
  std::ranges::sort(points);
  const auto cross = [](const Point& o, const Point& a, const Point& b) {
    return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
  };
  std::vector<Point> out;
  for (int pass = 0; pass < 2; ++pass) {
    const std::size_t start = out.size();
    const auto add = [&](const Point& q) {
      while (out.size() >= start + 2 && cross(out[out.size() - 2], out.back(), q) <= 0) {
        out.pop_back();
      }
      out.push_back(q);
    };
    if (pass == 0) {
      std::ranges::for_each(points, add);
    } else {
      std::for_each(points.rbegin(), points.rend(), add);
    }
    out.pop_back();
  }
  return out;
}

// Distance from p to the segment a-b.
float segmentDistance(const Point& p, const Point& a, const Point& b) {
  const float dx = b.first - a.first;
  const float dy = b.second - a.second;
  const float length = dx * dx + dy * dy;
  const float t = length > 0 ? std::clamp(((p.first - a.first) * dx + (p.second - a.second) * dy) / length, 0.0F, 1.0F)
                             : 0.0F;
  return std::hypot(p.first - a.first - t * dx, p.second - a.second - t * dy);
}

// The shortest lines joining all the notes (Prim's minimum spanning tree), as index pairs.
std::vector<std::pair<std::size_t, std::size_t>> spine(const std::vector<Point>& points) {
  const std::size_t n = points.size();
  std::vector<std::pair<std::size_t, std::size_t>> out;
  std::vector<bool> joined(n, false);
  std::vector<float> best(n, std::numeric_limits<float>::max());
  std::vector<std::size_t> from(n, 0);
  std::size_t next = 0;
  for (std::size_t round = 0; round < n; ++round) {
    joined[next] = true;
    if (round > 0) {
      out.emplace_back(from[next], next);
    }
    const std::size_t at = next;
    float nearest = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < n; ++i) {
      if (joined[i]) {
        continue;
      }
      const float d = std::hypot(points[i].first - points[at].first, points[i].second - points[at].second);
      if (d < best[i]) {
        best[i] = d;
        from[i] = at;
      }
      if (best[i] < nearest) {
        nearest = best[i];
        next = i;
      }
    }
  }
  return out;
}

} // namespace

std::vector<Point> cloudOutline(const std::vector<Point>& points, float pad) {
  if (points.empty() || pad <= 0.0F) {
    return {};
  }
  // The hull of a ring of points around each note.
  std::vector<Point> ring;
  ring.reserve(points.size() * kRing);
  for (const auto& [x, y] : points) {
    for (int k = 0; k < kRing; ++k) {
      const float a = 6.2831853F * static_cast<float>(k) / kRing;
      ring.emplace_back(x + std::cos(a) * pad, y + std::sin(a) * pad);
    }
  }
  const auto edge = hull(std::move(ring));
  // Even steps along the hull.
  float perimeter = 0.0F;
  for (std::size_t i = 0; i < edge.size(); ++i) {
    const auto& [ax, ay] = edge[i];
    const auto& [bx, by] = edge[(i + 1) % edge.size()];
    perimeter += std::hypot(bx - ax, by - ay);
  }
  const float step = std::max(pad / 3, perimeter / kMaxPoints);
  std::vector<Point> line;
  float carry = 0.0F;
  for (std::size_t i = 0; i < edge.size(); ++i) {
    const auto& [ax, ay] = edge[i];
    const auto& [bx, by] = edge[(i + 1) % edge.size()];
    const float length = std::hypot(bx - ax, by - ay);
    float t = carry;
    for (; t < length; t += step) {
      line.emplace_back(ax + (bx - ax) * t / length, ay + (by - ay) * t / length);
    }
    carry = t - length;
  }
  // Sink each point toward the middle until it is a pad from its nearest note.
  float cx = 0.0F;
  float cy = 0.0F;
  for (const auto& [x, y] : points) {
    cx += x;
    cy += y;
  }
  cx /= static_cast<float>(points.size());
  cy /= static_cast<float>(points.size());
  // Points never come nearer than half a pad to the lines joining the notes, so the outline
  // cannot pinch shut between two notes far apart.
  const auto joins = spine(points);
  const auto spineDistance = [&](const Point& p) {
    float d = std::numeric_limits<float>::max();
    for (const auto& [a, b] : joins) {
      d = std::min(d, segmentDistance(p, points[a], points[b]));
    }
    return d;
  };
  std::vector<float> sunk(line.size(), 0.0F);
  for (int s = 0; s < kSinkSteps; ++s) {
    for (std::size_t j = 0; j < line.size(); ++j) {
      auto& [x, y] = line[j];
      float near = std::numeric_limits<float>::max();
      for (const auto& [nx, ny] : points) {
        near = std::min(near, std::hypot(x - nx, y - ny));
      }
      const float toMiddle = std::hypot(cx - x, cy - y);
      const float move = std::min(
          {(near - pad) * 0.5F, 1.25F * pad - sunk[j], toMiddle * 0.5F, spineDistance(line[j]) - pad * 0.5F});
      if (move <= 0.25F || toMiddle == 0.0F) {
        continue;
      }
      x += (cx - x) / toMiddle * move;
      y += (cy - y) / toMiddle * move;
      sunk[j] += move;
    }
  }
  // Smooth the outline.
  const std::size_t m = line.size();
  for (int s = 0; s < kSmoothSteps; ++s) {
    const auto old = line;
    for (std::size_t j = 0; j < m; ++j) {
      const auto& a = old[(j + m - 1) % m];
      const auto& b = old[(j + 1) % m];
      line[j] = {(a.first + 2 * old[j].first + b.first) / 4, (a.second + 2 * old[j].second + b.second) / 4};
    }
  }
  return line;
}

} // namespace carnet
