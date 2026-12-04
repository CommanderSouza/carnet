#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <random>
#include <set>

namespace carnet {
namespace {

constexpr int simulationSteps = 300;

float dotRadius(int degree) {
  return 4.0F + std::sqrt(static_cast<float>(degree)) * 2.2F;
}

// How strong a note's colour is: faint with few links, full for the most linked note in view.
float dotStrength(int degree, int maxDegree) {
  if (maxDegree <= 0) {
    return 0.4F;
  }
  return 0.4F + 0.6F * std::sqrt(static_cast<float>(degree) / static_cast<float>(maxDegree));
}

} // namespace

void Window::buildGraph() {
  auto layer = std::make_unique<ManualBox>();
  m_graphLayer = layer.get();
  layer->setFill(clearColorSpec());
  layer->setClipChildren(true);
  layer->setVisible(false);
  // Under the dots: drag to pan, wheel to zoom, click a dot to open its note.
  layer->addChild(ui::inputArea({
      .out = &m_graphInput, .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
      .onMotion = [this](const InputArea::PointerData& event) {
        if (m_graphDragging) {
          const float dx = event.localX - m_graphDragX;
          const float dy = event.localY - m_graphDragY;
          if (std::abs(dx) + std::abs(dy) > 3.0F) {
            m_graphMoved = true;
          }
          m_graphPanX += dx / m_graphZoom;
          m_graphPanY += dy / m_graphZoom;
          m_graphDragX = event.localX;
          m_graphDragY = event.localY;
          m_surface.requestLayout();
          return;
        }
        const int hover = graphNodeAt(event.localX, event.localY);
        if (hover != m_graphHover) {
          m_graphHover = hover;
          m_surface.requestLayout();
        }
      },
      .onPress = [this](const InputArea::PointerData& event) {
        if (event.pressed) {
          m_graphDragging = true;
          m_graphMoved = false;
          m_graphDragX = event.localX;
          m_graphDragY = event.localY;
          return;
        }
        const bool click = m_graphDragging && !m_graphMoved;
        m_graphDragging = false;
        if (click) {
          const int index = graphNodeAt(event.localX, event.localY);
          if (index >= 0) {
            const auto path = m_graphNodes[static_cast<std::size_t>(index)].path;
            DeferredCall::callLater([this, path] { open(path); });
          }
        }
      },
      .onAxis = [this](const InputArea::PointerData& event) {
        if (event.axis != 0) {
          return;
        }
        // Zoom around the pointer.
        const float before = m_graphZoom;
        m_graphZoom = std::clamp(m_graphZoom * (event.axisValue > 0 ? 0.9F : 1.1F), 0.2F, 4.0F);
        const float wx = (event.localX - m_graphW / 2) / before - m_graphPanX;
        const float wy = (event.localY - m_graphH / 2) / before - m_graphPanY;
        m_graphPanX = (event.localX - m_graphW / 2) / m_graphZoom - wx;
        m_graphPanY = (event.localY - m_graphH / 2) / m_graphZoom - wy;
        m_surface.requestLayout();
      },
  }));
  // Above the dots, top left: which folder the graph shows.
  layer->addChild(ui::button({.out = &m_graphFolderButton, .text = "All folders", .glyph = "folder",
                              .fontSize = Style::fontSizeBody, .glyphSize = Style::baseGlyphSize - 2.0F,
                              .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                              .tooltip = "Show the notes of one folder", .onClick = [this] {
                                float x = 0.0F;
                                float y = 0.0F;
                                Node::absolutePosition(m_graphFolderButton, x, y);
                                openMenu(Menu::Folders, "graph", x, y + m_graphFolderButton->height());
                              }}));
  m_graphFolderButton->setZIndex(3);
  m_root->addChild(std::move(layer));
}

void Window::openGraph() {
  // One graph tab is enough: switch to it if it is open.
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    if (m_tabs[i].path == graphTab) {
      selectTab(i);
      return;
    }
  }
  if (tab().path.empty()) {
    open(graphTab);
  } else {
    newTab(graphTab);
  }
}

void Window::rebuildGraph() {
  auto& layer = *m_graphLayer;
  // Remove only what the last build added; the layer also holds the input area.
  for (Box* line : m_graphEdgeBoxes) {
    layer.removeChild(line);
  }
  for (const auto& node : m_graphNodes) {
    layer.removeChild(node.dot);
    layer.removeChild(node.label);
  }
  m_graphNodes.clear();
  m_graphEdges.clear();
  m_graphEdgeBoxes.clear();
  m_graphHover = -1;
  std::mt19937 random(42); // the same start every time, so the graph keeps its shape
  std::uniform_real_distribution<float> spread(-200.0F, 200.0F);
  std::map<std::string, int> index;
  checkViewFolders();
  const auto inside = m_graphFolder.empty() ? std::string{} : m_graphFolder + "/";
  for (const auto& entry : m_vault->entries()) {
    if (!entry.folder && entry.kind.empty() && entry.path.starts_with(inside)) {
      index[entry.path] = static_cast<int>(m_graphNodes.size());
      m_graphNodes.push_back({.path = entry.path, .x = spread(random), .y = spread(random)});
    }
  }
  std::set<std::pair<int, int>> edges;
  for (const auto& node : m_graphNodes) {
    std::string text;
    try {
      text = m_notes.contains(node.path) ? m_notes[node.path].text : m_vault->read(node.path);
    } catch (const std::exception&) {
      continue;
    }
    for (std::size_t at = 0; (at = text.find("[[", at)) != std::string::npos;) {
      const auto end = text.find("]]", at + 2);
      if (end == std::string::npos) {
        break;
      }
      auto inside = text.substr(at + 2, end - at - 2);
      inside = inside.substr(0, std::min(inside.find('|'), inside.find('#')));
      if (const auto target = m_vault->resolve(inside); target && index.contains(*target)) {
        const int a = index[node.path];
        const int b = index[*target];
        if (a != b) {
          edges.insert({std::min(a, b), std::max(a, b)});
        }
      }
      at = end + 2;
    }
  }
  m_graphEdges.assign(edges.begin(), edges.end());
  m_graphMaxDegree = 0;
  for (const auto& [a, b] : m_graphEdges) {
    ++m_graphNodes[static_cast<std::size_t>(a)].degree;
    ++m_graphNodes[static_cast<std::size_t>(b)].degree;
    m_graphMaxDegree = std::max({m_graphMaxDegree, m_graphNodes[static_cast<std::size_t>(a)].degree,
                                 m_graphNodes[static_cast<std::size_t>(b)].degree});
    auto line = ui::box({.fill = colorSpecFromRole(ColorRole::OnSurface, 0.18F)});
    m_graphEdgeBoxes.push_back(line.get());
    layer.addChild(std::move(line));
  }
  for (auto& node : m_graphNodes) {
    auto dot = ui::box({.out = &node.dot, .fill = colorSpecFromRole(ColorRole::Tertiary)});
    dot->setHitTestVisible(false);
    layer.addChild(std::move(dot));
    auto label = ui::label({.out = &node.label, .text = noteName(node.path), .fontSize = Style::fontSizeCaption,
                            .color = colorSpecFromRole(ColorRole::OnSurface), .maxLines = 1});
    label->setHitTestVisible(false);
    layer.addChild(std::move(label));
  }
  // Let the forces settle over a few seconds, drawing as they go.
  m_graphSteps = 0;
  m_graphTimer.startRepeating(std::chrono::milliseconds(16), [this] { stepGraph(); });
  m_surface.requestLayout();
}

void Window::stepGraph() {
  if (m_graphSteps++ > simulationSteps || m_graphNodes.empty() || tab().path != graphTab) {
    m_graphTimer.stop();
    return;
  }
  const float cooling = 1.0F - static_cast<float>(m_graphSteps) / simulationSteps;
  const std::size_t count = m_graphNodes.size();
  std::vector<float> fx(count, 0.0F);
  std::vector<float> fy(count, 0.0F);
  // Every pair pushes apart; links pull together; everything drifts to the middle.
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t j = i + 1; j < count; ++j) {
      float dx = m_graphNodes[i].x - m_graphNodes[j].x;
      float dy = m_graphNodes[i].y - m_graphNodes[j].y;
      const float distance2 = std::max(dx * dx + dy * dy, 25.0F);
      const float force = 9000.0F / distance2;
      const float distance = std::sqrt(distance2);
      dx /= distance;
      dy /= distance;
      fx[i] += dx * force;
      fy[i] += dy * force;
      fx[j] -= dx * force;
      fy[j] -= dy * force;
    }
  }
  for (const auto& [a, b] : m_graphEdges) {
    auto& p = m_graphNodes[static_cast<std::size_t>(a)];
    auto& q = m_graphNodes[static_cast<std::size_t>(b)];
    const float dx = q.x - p.x;
    const float dy = q.y - p.y;
    const float distance = std::max(std::sqrt(dx * dx + dy * dy), 1.0F);
    const float force = (distance - 90.0F) * 0.05F;
    fx[static_cast<std::size_t>(a)] += dx / distance * force;
    fy[static_cast<std::size_t>(a)] += dy / distance * force;
    fx[static_cast<std::size_t>(b)] -= dx / distance * force;
    fy[static_cast<std::size_t>(b)] -= dy / distance * force;
  }
  for (std::size_t i = 0; i < count; ++i) {
    auto& node = m_graphNodes[i];
    fx[i] -= node.x * 0.012F;
    fy[i] -= node.y * 0.012F;
    node.vx = (node.vx + fx[i]) * 0.6F;
    node.vy = (node.vy + fy[i]) * 0.6F;
    const float speed = std::sqrt(node.vx * node.vx + node.vy * node.vy);
    const float limit = 30.0F * cooling + 0.5F;
    if (speed > limit) {
      node.vx *= limit / speed;
      node.vy *= limit / speed;
    }
    node.x += node.vx;
    node.y += node.vy;
  }
  m_surface.requestLayout();
}

int Window::graphNodeAt(float localX, float localY) const {
  int best = -1;
  float bestDistance = 1e9F;
  for (std::size_t i = 0; i < m_graphNodes.size(); ++i) {
    const auto& node = m_graphNodes[i];
    const float sx = m_graphW / 2 + (node.x + m_graphPanX) * m_graphZoom;
    const float sy = m_graphH / 2 + (node.y + m_graphPanY) * m_graphZoom;
    const float reach = std::max(dotRadius(node.degree) * m_graphZoom, 6.0F) + 4.0F;
    const float distance = std::hypot(localX - sx, localY - sy);
    if (distance < reach && distance < bestDistance) {
      best = static_cast<int>(i);
      bestDistance = distance;
    }
  }
  return best;
}

void Window::layoutGraph(Renderer& renderer, float x, float y, float width, float height) {
  m_graphW = width;
  m_graphH = height;
  m_graphLayer->arrange(renderer, {x, y, width, height});
  m_graphInput->arrange(renderer, {0, 0, width, height});
  const auto folderSize = m_graphFolderButton->measure(renderer, {});
  m_graphFolderButton->arrange(renderer, {Style::spaceMd, Style::spaceMd,
                                          std::min(folderSize.width, std::max(80.0F, width * 0.4F)),
                                          Style::controlHeightSm});
  const auto screen = [&](const GraphNode& node) {
    return std::pair{width / 2 + (node.x + m_graphPanX) * m_graphZoom, height / 2 + (node.y + m_graphPanY) * m_graphZoom};
  };
  // Hovering a note lights it, its links and its neighbours; the rest fades.
  std::set<int> neighbours;
  if (m_graphHover >= 0) {
    neighbours.insert(m_graphHover);
    for (const auto& [a, b] : m_graphEdges) {
      if (a == m_graphHover) {
        neighbours.insert(b);
      } else if (b == m_graphHover) {
        neighbours.insert(a);
      }
    }
  }
  const auto& current = tab().path;
  for (std::size_t e = 0; e < m_graphEdges.size(); ++e) {
    const auto [a, b] = m_graphEdges[e];
    const auto [x0, y0] = screen(m_graphNodes[static_cast<std::size_t>(a)]);
    const auto [x1, y1] = screen(m_graphNodes[static_cast<std::size_t>(b)]);
    const float length = std::hypot(x1 - x0, y1 - y0);
    const bool lit = m_graphHover >= 0 && (a == m_graphHover || b == m_graphHover);
    auto* line = m_graphEdgeBoxes[e];
    line->setFill(lit ? colorSpecFromRole(ColorRole::Primary, 0.8F)
                      : colorSpecFromRole(ColorRole::OnSurface, m_graphHover >= 0 ? 0.06F : 0.18F));
    const float thickness = lit ? 1.6F : 1.0F;
    line->arrange(renderer, {(x0 + x1 - length) / 2, (y0 + y1 - thickness) / 2, length, thickness});
    line->setRotation(std::atan2(y1 - y0, x1 - x0));
  }
  for (std::size_t i = 0; i < m_graphNodes.size(); ++i) {
    auto& node = m_graphNodes[i];
    const auto [sx, sy] = screen(node);
    const float r = std::max(dotRadius(node.degree) * m_graphZoom, 2.5F);
    const bool hovered = static_cast<int>(i) == m_graphHover;
    const bool faded = m_graphHover >= 0 && !neighbours.contains(static_cast<int>(i));
    // Notes are tertiary, stronger the more links they have; the hovered and open notes are primary.
    const float strength = dotStrength(node.degree, m_graphMaxDegree);
    node.dot->setFill(hovered || node.path == current
                          ? colorSpecFromRole(ColorRole::Primary)
                          : colorSpecFromRole(ColorRole::Tertiary, faded ? strength * 0.3F : strength));
    node.dot->setRadius(r);
    node.dot->arrange(renderer, {sx - r, sy - r, 2 * r, 2 * r});
    // Names show once zoomed in enough, and always for the hovered note and its neighbours.
    const bool named = hovered || (m_graphHover >= 0 ? neighbours.contains(static_cast<int>(i)) : m_graphZoom > 0.55F);
    node.label->setVisible(named);
    if (named) {
      node.label->setOpacity(faded ? 0.3F : 1.0F);
      node.label->measure(renderer);
      node.label->arrange(renderer, {sx - node.label->width() / 2, sy + r + 3.0F, node.label->width(),
                                     node.label->height()});
    }
  }
}

} // namespace carnet
