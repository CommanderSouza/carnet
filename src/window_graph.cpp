#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"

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
          // The right sidebar shows the hovered note, and nothing when no note is hovered.
          // The short delay skips the gaps and dots the pointer only crosses.
          peek(hover >= 0 ? m_graphNodes[static_cast<std::size_t>(hover)].path : std::string{});
          m_surface.requestLayout();
        }
      },
      .onPress = [this](const InputArea::PointerData& event) {
        if (event.pressed) {
          m_graphPanel->setVisible(false);
          m_graphDragging = true;
          m_graphMoved = false;
          m_graphDragX = event.localX;
          m_graphDragY = event.localY;
          return;
        }
        const bool click = m_graphDragging && !m_graphMoved;
        if (m_graphMoved) {
          m_graphSaveTimer.start(std::chrono::milliseconds(600), [this] { saveSettings(); });
        }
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
        m_graphSaveTimer.start(std::chrono::milliseconds(600), [this] { saveSettings(); });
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
                              .tooltip = "Folder groups, clouds, shading and spacing", .onClick = [this] {
                                if (!m_graphPanel->visible()) {
                                  syncGraphPanel();
                                }
                                m_graphPanel->setVisible(!m_graphPanel->visible());
                                m_surface.requestLayout();
                              }}));
  m_graphDisplayButton->setZIndex(3);
  // The Display panel, under its button: three switches and two spacing sliders.
  auto panel = ui::column({.out = &m_graphPanel, .align = FlexAlign::Stretch, .gap = Style::spaceSm,
                           .padding = Style::spaceMd, .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh),
                           .styleRadius = Style::radiusLg});
  m_graphPanel->setBorder(colorSpecFromRole(ColorRole::OnSurface, 0.08F), 1.0F);
  const auto switchRow = [this](const char* text, bool& flag, bool regroup) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd});
    row->addChild(ui::label({.text = text, .fontSize = Style::fontSizeBody,
                             .color = colorSpecFromRole(ColorRole::OnSurface), .flexGrow = 1.0F}));
    Toggle* control = nullptr;
    row->addChild(ui::toggle({.out = &control, .checked = flag, .onChange = [this, &flag, regroup](bool on) {
                                if (m_graphSyncing) {
                                  return;
                                }
                                flag = on;
                                if (regroup) {
                                  rebuildGraph(); // regroup and let the forces settle again
                                }
                                saveSettings();
                                m_surface.requestLayout();
                              }}));
    m_graphToggles.emplace_back(control, &flag);
    return row;
  };
  const auto sliderRow = [this](const char* text, float& value, double low, double high) {
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = 2.0F});
    group->addChild(ui::label({.text = text, .fontSize = Style::fontSizeCaption,
                               .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
    Slider* control = nullptr;
    group->addChild(ui::slider({.out = &control, .minValue = low, .maxValue = high, .step = 0.05, .value = value,
                                .onValueChanged = [this, &value](double chosen) {
                                  if (m_graphSyncing) {
                                    return;
                                  }
                                  value = static_cast<float>(chosen);
                                  resettleGraph();
                                },
                                .onDragEnd = [this] { saveSettings(); }}));
    m_graphSliders.emplace_back(control, &value);
    return group;
  };
  m_graphPanel->addChild(switchRow("Group by folder", m_graphGrouped, true));
  m_graphPanel->addChild(switchRow("Folder clouds", m_graphCloudsOn, false));
  m_graphPanel->addChild(switchRow("Shade by links", m_graphShade, false));
  m_graphPanel->addChild(sliderRow("Spacing", m_graphSpacing, 0.4, 3.0));
  m_graphPanel->addChild(sliderRow("Group spacing", m_graphGroupSpacing, 0.0, 1.0));
  m_graphPanel->setVisible(false);
  m_graphPanel->setZIndex(4);
  layer->addChild(std::move(panel));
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
  for (Label* label : m_graphCloudLabels) {
    layer.removeChild(label);
  }
  m_graphCloudLabels.clear();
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
    // The same name above the group's cloud, in its colour.
    auto above = ui::label({.text = label->text(), .fontSize = Style::fontSizeCaption,
                            .fontWeight = FontWeight::SemiBold, .maxLines = 1});
    above->setHitTestVisible(false);
    above->setVisible(false);
    m_graphCloudLabels.push_back(above.get());
    layer.addChild(std::move(above));
    layer.addChild(std::move(dot));
    layer.addChild(std::move(label));
  }
  // Let the forces settle over a few seconds, drawing as they go.
  m_graphSteps = 0;
  m_graphTimer.startRepeating(std::chrono::milliseconds(16), [this] { stepGraph(); });
  m_surface.requestLayout();
}

void Window::peek(std::string path) {
  // The right sidebar follows the hovered note; the short delay skips what the pointer only crosses.
  m_peekPath = std::move(path);
  if (m_rightOpen) {
    m_peekTimer.start(std::chrono::milliseconds(150), [this] { refreshRight(); });
  }
}

void Window::syncGraphPanel() {
  // The controls show the current values, saved ones included, without acting on them.
  m_graphSyncing = true;
  for (auto [control, flag] : m_graphToggles) {
    control->setCheckedImmediate(*flag);
  }
  for (auto [control, value] : m_graphSliders) {
    control->setValue(*value);
  }
  m_graphSyncing = false;
}

void Window::resettleGraph() {
  // Settle again from where the notes are, gently, after a spacing change.
  if (m_graphNodes.empty()) {
    return;
  }
  m_graphSteps = simulationSteps / 2;
  m_graphTimer.startRepeating(std::chrono::milliseconds(16), [this] { stepGraph(); });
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
  // Every pair pushes apart, notes of different folders harder; links pull together;
  // everything drifts to the middle.
  const bool grouped = m_graphGrouped && m_graphGroups.size() > 1;
  const float push = 9000.0F * m_graphSpacing;
  const float apart = 1.0F + 4.0F * m_graphGroupSpacing;
  const float rest = 90.0F * std::sqrt(m_graphSpacing);
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t j = i + 1; j < count; ++j) {
      float dx = m_graphNodes[i].x - m_graphNodes[j].x;
      float dy = m_graphNodes[i].y - m_graphNodes[j].y;
      const float distance2 = std::max(dx * dx + dy * dy, 25.0F);
      const float force =
          push / distance2 * (grouped && m_graphNodes[i].group != m_graphNodes[j].group ? apart : 1.0F);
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
    const float force = (distance - rest) * 0.05F;
    fx[static_cast<std::size_t>(a)] += dx / distance * force;
    fy[static_cast<std::size_t>(a)] += dy / distance * force;
    fx[static_cast<std::size_t>(b)] -= dx / distance * force;
    fy[static_cast<std::size_t>(b)] -= dy / distance * force;
  }
  // Notes of one folder drift towards their group's centre.
  if (grouped) {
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
  if (m_graphPanel->visible()) {
    const float panelWidth = 240.0F;
    // As tall as its contents: only the width is fixed when measuring.
    const float panelTop = Style::spaceMd + Style::controlHeightSm + 4.0F;
    LayoutConstraints fit;
    fit.minWidth = panelWidth;
    fit.maxWidth = panelWidth;
    fit.hasMaxWidth = true;
    const auto panelSize = m_graphPanel->measure(renderer, fit);
    m_graphPanel->arrange(renderer, {m_graphDisplayButton->x(), panelTop, panelWidth, panelSize.height});
  }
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
  // A light cloud behind each folder's notes: a rounded box fitted to the group, turned along its
  // longest direction, with the folder's name above it.
  const bool clouds = m_graphGrouped && m_graphCloudsOn && m_graphGroups.size() > 1;
  for (std::size_t g = 0; g < m_graphClouds.size(); ++g) {
    Box* cloud = m_graphClouds[g];
    Label* name = m_graphCloudLabels[g];
    std::vector<std::pair<float, float>> points;
    float pad = 0.0F;
    for (const auto& node : m_graphNodes) {
      if (static_cast<std::size_t>(node.group) == g) {
        points.push_back(screen(node));
        pad = std::max(pad, dotRadius(node.degree) * m_graphZoom);
      }
    }
    cloud->setVisible(clouds && !points.empty());
    name->setVisible(clouds && !points.empty());
    if (!clouds || points.empty()) {
      continue;
    }
    float mx = 0.0F;
    float my = 0.0F;
    for (const auto& [px, py] : points) {
      mx += px;
      my += py;
    }
    mx /= static_cast<float>(points.size());
    my /= static_cast<float>(points.size());
    float sxx = 0.0F;
    float syy = 0.0F;
    float sxy = 0.0F;
    for (const auto& [px, py] : points) {
      sxx += (px - mx) * (px - mx);
      syy += (py - my) * (py - my);
      sxy += (px - mx) * (py - my);
    }
    const float angle = points.size() > 1 ? 0.5F * std::atan2(2.0F * sxy, sxx - syy) : 0.0F;
    const float ux = std::cos(angle);
    const float uy = std::sin(angle);
    float minU = 0.0F;
    float maxU = 0.0F;
    float minV = 0.0F;
    float maxV = 0.0F;
    float top = 1e9F;
    for (const auto& [px, py] : points) {
      const float u = (px - mx) * ux + (py - my) * uy;
      const float v = -(px - mx) * uy + (py - my) * ux;
      minU = std::min(minU, u);
      maxU = std::max(maxU, u);
      minV = std::min(minV, v);
      maxV = std::max(maxV, v);
      top = std::min(top, py);
    }
    pad += 18.0F * m_graphZoom;
    const float w = maxU - minU + 2 * pad;
    const float h = maxV - minV + 2 * pad;
    const float cu = (minU + maxU) / 2;
    const float cv = (minV + maxV) / 2;
    const float cx = mx + cu * ux - cv * uy;
    const float cy = my + cu * uy + cv * ux;
    const bool quiet = m_graphHover >= 0;
    cloud->setFill(graphGroupColor(static_cast<int>(g), quiet ? 0.05F : 0.12F));
    cloud->setBorder(graphGroupColor(static_cast<int>(g), quiet ? 0.25F : 0.55F), 1.5F);
    cloud->setRadius(std::min(std::min(w, h) / 2, 40.0F * m_graphZoom + 8.0F));
    cloud->arrange(renderer, {cx - w / 2, cy - h / 2, w, h});
    cloud->setRotation(angle);
    // The name sits just above the cloud's highest point.
    const float halfHeight = (std::abs(w * std::sin(angle)) + std::abs(h * std::cos(angle))) / 2;
    name->setColor(graphGroupColor(static_cast<int>(g), quiet ? 0.4F : 1.0F));
    name->measure(renderer);
    name->arrange(renderer, {cx - name->width() / 2, std::min(cy - halfHeight, top - pad) - name->height() - 2.0F,
                             name->width(), name->height()});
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
    // The name, then its dot, so the dots line up along the right edge.
    label->measure(renderer);
    const float d = 10.0F;
    const float right = width - Style::spaceMd;
    dot->setFill(graphGroupColor(static_cast<int>(g), 1.0F));
    dot->setRadius(d / 2);
    dot->arrange(renderer, {right - d, top + (label->height() - d) / 2, d, d});
    label->arrange(renderer, {right - d - 6.0F - label->width(), top, label->width(), label->height()});
    top += label->height() + 4.0F;
  }
}

} // namespace carnet
