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
          if (hover >= 0) {
            // Show the hovered note in the right sidebar, once the pointer rests on it.
            m_graphPeek = m_graphNodes[static_cast<std::size_t>(hover)].path;
            if (m_rightOpen) {
              m_peekTimer.start(std::chrono::milliseconds(150), [this] { refreshRight(); });
            }
          }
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
  layer->addChild(ui::button({.out = &m_graphDisplayButton, .text = "Display", .glyph = "adjustments",
                              .fontSize = Style::fontSizeBody, .glyphSize = Style::baseGlyphSize - 2.0F,
                              .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                              .tooltip = "Folder groups, clouds and shading", .onClick = [this] {
                                float x = 0.0F;
                                float y = 0.0F;
                                Node::absolutePosition(m_graphDisplayButton, x, y);
                                openMenu(Menu::GraphDisplay, {}, x, y + m_graphDisplayButton->height());
                              }}));
  m_graphDisplayButton->setZIndex(3);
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
  for (Box* cloud : m_graphClouds) {
    layer.removeChild(cloud);
  }
  for (const auto& [dot, label] : m_graphLegend) {
    layer.removeChild(dot);
    layer.removeChild(label);
  }
  m_graphClouds.clear();
  m_graphLegend.clear();
  m_graphGroups.clear();
  m_graphNodes.clear();
  m_graphEdges.clear();
  m_graphEdgeBoxes.clear();
  m_graphHover = -1;
  std::mt19937 random(42); // the same start every time, so the graph keeps its shape
  std::uniform_real_distribution<float> spread(-200.0F, 200.0F);
  std::map<std::string, int> index;
  checkViewFolders();
  const auto inside = m_graphFolder.empty() ? std::string{} : m_graphFolder + "/";
  // Each note's group is its first folder below the shown one.
  std::vector<std::pair<std::string, std::string>> found;
  std::set<std::string> groups;
  for (const auto& entry : m_vault->entries()) {
    if (!entry.folder && entry.kind.empty() && entry.path.starts_with(inside)) {
      const auto rest = entry.path.substr(inside.size());
      const auto slash = rest.find('/');
      auto group = slash == std::string::npos ? std::string{} : rest.substr(0, slash);
      groups.insert(group);
      found.emplace_back(entry.path, std::move(group));
    }
  }
  m_graphGroups.assign(groups.begin(), groups.end());
  const auto groupCount = static_cast<int>(m_graphGroups.size());
  for (const auto& [path, group] : found) {
    const int g = static_cast<int>(std::ranges::find(m_graphGroups, group) - m_graphGroups.begin());
    float x = spread(random);
    float y = spread(random);
    if (m_graphGrouped && groupCount > 1) {
      // Start each group in its own sector, so the clusters form quickly.
      const float angle = 6.2831853F * static_cast<float>(g) / static_cast<float>(groupCount);
      x = x * 0.4F + std::cos(angle) * 260.0F;
      y = y * 0.4F + std::sin(angle) * 260.0F;
    }
    index[path] = static_cast<int>(m_graphNodes.size());
    m_graphNodes.push_back({.path = path, .x = x, .y = y, .group = g});
  }
  // Clouds sit under the links and dots; the legend sits above them.
  for (int g = 0; g < groupCount; ++g) {
    auto cloud = ui::box({.out = nullptr, .fill = clearColorSpec()});
    cloud->setHitTestVisible(false);
    m_graphClouds.push_back(cloud.get());
    layer.addChild(std::move(cloud));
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
  for (int g = 0; g < groupCount; ++g) {
    auto dot = ui::box({.fill = clearColorSpec()});
    dot->setHitTestVisible(false);
    dot->setZIndex(3);
    const auto& name = m_graphGroups[static_cast<std::size_t>(g)];
    auto label = ui::label({.text = name.empty() ? (inside.empty() ? m_vault->name() : vaultName(m_graphFolder)) : name,
                            .fontSize = Style::fontSizeCaption, .color = colorSpecFromRole(ColorRole::OnSurface),
                            .maxLines = 1});
    label->setHitTestVisible(false);
    label->setZIndex(3);
    m_graphLegend.emplace_back(dot.get(), label.get());
    layer.addChild(std::move(dot));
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
  // Notes of one folder drift towards their group's centre.
  if (m_graphGrouped && m_graphGroups.size() > 1) {
    std::vector<float> cx(m_graphGroups.size(), 0.0F);
    std::vector<float> cy(m_graphGroups.size(), 0.0F);
    std::vector<int> members(m_graphGroups.size(), 0);
    for (const auto& node : m_graphNodes) {
      const auto g = static_cast<std::size_t>(node.group);
      cx[g] += node.x;
      cy[g] += node.y;
      ++members[g];
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto g = static_cast<std::size_t>(m_graphNodes[i].group);
      fx[i] += (cx[g] / static_cast<float>(members[g]) - m_graphNodes[i].x) * 0.04F;
      fy[i] += (cy[g] / static_cast<float>(members[g]) - m_graphNodes[i].y) * 0.04F;
    }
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

ColorSpec Window::graphGroupColor(int group, float alpha) const {
  // Hues spread evenly around the wheel, with the theme's tertiary saturation and lightness,
  // so the groups stay apart and still match the palette.
  float h = 0.0F;
  float s = 0.0F;
  float l = 0.0F;
  rgbToHsl(palette.tertiary, h, s, l);
  const auto count = std::max<std::size_t>(m_graphGroups.size(), 1);
  const float hue = h + 360.0F * static_cast<float>(group) / static_cast<float>(count);
  return ColorSpec{.role = std::nullopt, .fixed = hsl(hue, std::max(s, 0.45F), std::clamp(l, 0.45F, 0.75F)),
                   .alpha = alpha};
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
  const auto displaySize = m_graphDisplayButton->measure(renderer, {});
  m_graphDisplayButton->arrange(renderer, {Style::spaceMd + m_graphFolderButton->width() + Style::spaceSm, Style::spaceMd,
                                           displaySize.width, Style::controlHeightSm});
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
    // With groups on, each folder has its own colour.
    const float strength = m_graphShade ? dotStrength(node.degree, m_graphMaxDegree) : 0.9F;
    const float alpha = faded ? strength * 0.3F : strength;
    node.dot->setFill(hovered || node.path == current ? colorSpecFromRole(ColorRole::Primary)
                      : m_graphGrouped                ? graphGroupColor(node.group, alpha)
                                                      : colorSpecFromRole(ColorRole::Tertiary, alpha));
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
  // A light cloud behind each folder's notes, sized to reach its farthest note.
  const bool clouds = m_graphGrouped && m_graphCloudsOn && m_graphGroups.size() > 1;
  for (std::size_t g = 0; g < m_graphClouds.size(); ++g) {
    Box* cloud = m_graphClouds[g];
    cloud->setVisible(clouds);
    if (!clouds) {
      continue;
    }
    float cx = 0.0F;
    float cy = 0.0F;
    int members = 0;
    for (const auto& node : m_graphNodes) {
      if (static_cast<std::size_t>(node.group) == g) {
        const auto [sx, sy] = screen(node);
        cx += sx;
        cy += sy;
        ++members;
      }
    }
    if (members == 0) {
      cloud->setVisible(false);
      continue;
    }
    cx /= static_cast<float>(members);
    cy /= static_cast<float>(members);
    float reach = 0.0F;
    for (const auto& node : m_graphNodes) {
      if (static_cast<std::size_t>(node.group) == g) {
        const auto [sx, sy] = screen(node);
        reach = std::max(reach, std::hypot(sx - cx, sy - cy) + dotRadius(node.degree) * m_graphZoom);
      }
    }
    const float r = reach + 28.0F * m_graphZoom;
    cloud->setFill(graphGroupColor(static_cast<int>(g), m_graphHover >= 0 ? 0.05F : 0.10F));
    cloud->setRadius(r);
    cloud->arrange(renderer, {cx - r, cy - r, 2 * r, 2 * r});
  }
  // The legend, top right: one coloured dot and name per folder.
  const bool legend = m_graphGrouped && m_graphGroups.size() > 1;
  float top = Style::spaceMd + 4.0F;
  for (std::size_t g = 0; g < m_graphLegend.size(); ++g) {
    auto [dot, label] = m_graphLegend[g];
    dot->setVisible(legend);
    label->setVisible(legend);
    if (!legend) {
      continue;
    }
    label->measure(renderer);
    const float right = width - Style::spaceMd;
    label->arrange(renderer, {right - label->width(), top, label->width(), label->height()});
    const float d = 10.0F;
    dot->setFill(graphGroupColor(static_cast<int>(g), 1.0F));
    dot->setRadius(d / 2);
    dot->arrange(renderer, {right - label->width() - d - 6.0F, top + (label->height() - d) / 2, d, d});
    top += label->height() + 4.0F;
  }
}

} // namespace carnet
