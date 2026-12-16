#include "window.h"

#include "cloud.h"
#include "table.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "render/core/texture_manager.h"
#include "ui/controls/image.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"

#include <algorithm>
#include <cairo.h>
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
  // Under the dots: drag to pan, wheel to zoom, click a dot to open its note, and drag a dot with
  // the right button to move it.
  layer->addChild(ui::inputArea({
      .out = &m_graphInput, .acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}),
      .onMotion = [this](const InputArea::PointerData& event) {
        if (m_graphDragging) {
          const float dx = event.localX - m_graphDragX;
          const float dy = event.localY - m_graphDragY;
          // Measured from the press, so a slow drag is never taken for a click.
          if (std::abs(event.localX - m_graphPressX) + std::abs(event.localY - m_graphPressY) > 3.0F) {
            m_graphMoved = true;
          }
          if (m_graphHeld >= 0) {
            // A held node follows the pointer and its neighbours follow it.
            auto& node = m_graphNodes[static_cast<std::size_t>(m_graphHeld)];
            node.x += dx / m_graphZoom;
            node.y += dy / m_graphZoom;
            node.vx = 0.0F;
            node.vy = 0.0F;
            if (m_graphMoved) {
              resettleGraph();
            }
          } else {
            m_graphPanX += dx / m_graphZoom;
            m_graphPanY += dy / m_graphZoom;
          }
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
          const bool note = hover >= 0 && !m_graphNodes[static_cast<std::size_t>(hover)].tag;
          peek(note ? m_graphNodes[static_cast<std::size_t>(hover)].path : std::string{});
          focusGraph();
        }
      },
      .onPress = [this](const InputArea::PointerData& event) {
        if (event.pressed) {
          if (m_graphDragging) {
            return; // one button at a time
          }
          m_graphPanel->setVisible(false);
          m_graphDragging = true;
          m_graphButton = event.button;
          m_graphMoved = false;
          m_graphDragX = m_graphPressX = event.localX;
          m_graphDragY = m_graphPressY = event.localY;
          // The right button holds a node: it stays lit with its links, and dragging moves it.
          // The left button pans and clicks.
          m_graphHeld = event.button == BTN_RIGHT ? graphNodeAt(event.localX, event.localY) : -1;
          focusGraph();
          return;
        }
        if (!m_graphDragging || event.button != m_graphButton) {
          return;
        }
        const bool click = !m_graphMoved && m_graphButton == BTN_LEFT;
        if (m_graphMoved && m_graphHeld < 0) {
          m_graphSaveTimer.start(std::chrono::milliseconds(600), [this] { saveSettings(); });
        }
        m_graphDragging = false;
        m_graphHeld = -1;
        // The pointer may have left the node while dragging the view.
        if (const int hover = graphNodeAt(event.localX, event.localY); hover != m_graphHover) {
          m_graphHover = hover;
          const bool note = hover >= 0 && !m_graphNodes[static_cast<std::size_t>(hover)].tag;
          peek(note ? m_graphNodes[static_cast<std::size_t>(hover)].path : std::string{});
        }
        focusGraph();
        if (click) {
          const int index = graphNodeAt(event.localX, event.localY);
          if (index >= 0) {
            const auto& node = m_graphNodes[static_cast<std::size_t>(index)];
            if (node.tag) {
              // A tag searches the vault for it, as in the Tags panel.
              const auto query = "#" + node.path;
              DeferredCall::callLater([this, query] {
                m_searchInput->setValue(query);
                setSidebar(true);
                setPanel(Panel::Search);
                refreshSearch();
              });
            } else {
              const auto path = node.path;
              DeferredCall::callLater([this, path] { open(path); });
            }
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
                              .tooltip = "Folder groups, clouds, shading, tags and spacing", .onClick = [this] {
                                if (!m_graphPanel->visible()) {
                                  syncGraphPanel();
                                }
                                m_graphPanel->setVisible(!m_graphPanel->visible());
                                m_surface.requestLayout();
                              }}));
  m_graphDisplayButton->setZIndex(3);
  // The Display panel, under its button: four switches and two spacing sliders.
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
  m_graphPanel->addChild(switchRow("Show tags", m_graphTagsOn, true));
  m_graphPanel->addChild(sliderRow("Spacing", m_graphSpacing, 0.4, 3.0));
  m_graphPanel->addChild(sliderRow("Group spacing", m_graphGroupSpacing, 0.0, 1.0));
  m_graphPanel->setVisible(false);
  m_graphPanel->setZIndex(4);
  layer->addChild(std::move(panel));
  m_root->addChild(std::move(layer));
}

void Window::openGraph() {
  if (selectOpenTab(graphTab)) {
    return;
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
  for (Image* cloud : m_graphClouds) {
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
  m_graphHeld = -1;
  m_graphLit = -1;
  m_graphFade = 0.0F;
  m_graphFadeTimer.stop();
  std::mt19937 random(42); // the same start every time, so the graph keeps its shape
  std::uniform_real_distribution<float> spread(-200.0F, 200.0F);
  std::map<std::string, int> index;
  checkViewFolders();
  const auto inside = m_graphFolder.empty() ? std::string{} : m_graphFolder + "/";
  // Each note's group is its first folder below the shown one. TSV and CSV tables open in
  // Carnet, so they are dots too; other files are not.
  std::vector<std::pair<std::string, std::string>> found;
  std::set<std::string> groups;
  for (const auto& entry : m_vault->entries()) {
    if (!entry.folder && (entry.kind.empty() || table::formatFor(entry.path)) && entry.path.starts_with(inside)) {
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
    auto cloud = ui::image({.fit = ImageFit::Stretch});
    cloud->setHitTestVisible(false);
    m_graphClouds.push_back(cloud.get());
    layer.addChild(std::move(cloud));
  }
  std::set<std::pair<int, int>> edges;
  std::map<std::string, int> tagIndex;
  const std::size_t noteCount = m_graphNodes.size();
  for (std::size_t n = 0; n < noteCount; ++n) {
    const auto path = m_graphNodes[n].path; // a copy: tag nodes grow the vector
    if (table::formatFor(path)) {
      continue; // a table's cells are data, not links or tags
    }
    std::string text;
    try {
      text = m_notes.contains(path) ? m_notes[path].text : m_vault->read(path);
    } catch (const std::exception&) {
      continue;
    }
    if (m_graphTagsOn) {
      // Each tag is one node, linked to every note that uses it.
      std::map<std::string, int> tags;
      collectTags(text, tags);
      for (const auto& [tag, count] : tags) {
        auto [at, added] = tagIndex.try_emplace(tag, static_cast<int>(m_graphNodes.size()));
        if (added) {
          m_graphNodes.push_back({.path = tag, .x = spread(random), .y = spread(random), .group = -1, .tag = true});
        }
        edges.insert({static_cast<int>(n), at->second});
      }
    }
    for (std::size_t at = 0; (at = text.find("[[", at)) != std::string::npos;) {
      const auto end = text.find("]]", at + 2);
      if (end == std::string::npos) {
        break;
      }
      auto inside = text.substr(at + 2, end - at - 2);
      inside = inside.substr(0, std::min(inside.find('|'), inside.find('#')));
      if (const auto target = m_vault->resolve(inside); target && index.contains(*target)) {
        const int a = static_cast<int>(n);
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
    auto line = ui::box({.fill = colorSpecFromRole(ColorRole::OnSurface, 0.18F)});
    // Clicks pass through links to the graph's input area, so a busy dot is as easy to open.
    line->setHitTestVisible(false);
    m_graphEdgeBoxes.push_back(line.get());
    layer.addChild(std::move(line));
  }
  // Shading compares notes with notes: a tag used everywhere would make every note faint.
  for (const auto& node : m_graphNodes) {
    if (!node.tag) {
      m_graphMaxDegree = std::max(m_graphMaxDegree, node.degree);
    }
  }
  for (auto& node : m_graphNodes) {
    auto dot = ui::box({.out = &node.dot, .fill = colorSpecFromRole(ColorRole::Tertiary)});
    dot->setHitTestVisible(false);
    layer.addChild(std::move(dot));
    auto label = ui::label({.out = &node.label, .text = node.tag ? "#" + node.path : noteName(node.path), .fontSize = Style::fontSizeCaption,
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
          push / distance2
          * (grouped && m_graphNodes[i].group >= 0 && m_graphNodes[j].group >= 0
                     && m_graphNodes[i].group != m_graphNodes[j].group
                 ? apart
                 : 1.0F);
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
      if (node.group < 0) {
        continue;
      }
      const auto g = static_cast<std::size_t>(node.group);
      cx[g] += node.x;
      cy[g] += node.y;
      ++members[g];
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (m_graphNodes[i].group < 0) {
        continue;
      }
      const auto g = static_cast<std::size_t>(m_graphNodes[i].group);
      fx[i] += (cx[g] / static_cast<float>(members[g]) - m_graphNodes[i].x) * 0.04F;
      fy[i] += (cy[g] / static_cast<float>(members[g]) - m_graphNodes[i].y) * 0.04F;
    }
  }
  for (std::size_t i = 0; i < count; ++i) {
    auto& node = m_graphNodes[i];
    if (static_cast<int>(i) == m_graphHeld) {
      continue; // the pointer places it
    }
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

void Window::focusGraph() {
  // The held node wins over the hovered one. The light fades in and out over a few frames.
  const int target = m_graphHeld >= 0 ? m_graphHeld : m_graphHover;
  if (target >= 0) {
    m_graphLit = target;
  }
  m_graphFadeTimer.startRepeating(std::chrono::milliseconds(16), [this] {
    const bool on = (m_graphHeld >= 0 ? m_graphHeld : m_graphHover) >= 0;
    m_graphFade = std::clamp(m_graphFade + (on ? 0.2F : -0.15F), 0.0F, 1.0F);
    if (m_graphFade <= 0.0F) {
      m_graphLit = -1;
    }
    if (m_graphFade <= 0.0F || m_graphFade >= 1.0F) {
      m_graphFadeTimer.stop();
    }
    m_surface.requestLayout();
  });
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
  // Hovering or holding a node lights it, its links and its neighbours; the rest dims away.
  const int lit = m_graphLit;
  const float fade = lit >= 0 ? m_graphFade : 0.0F;
  const auto mix = [fade](float off, float on) { return off + (on - off) * fade; };
  std::set<int> neighbours;
  if (lit >= 0) {
    neighbours.insert(lit);
    for (const auto& [a, b] : m_graphEdges) {
      if (a == lit) {
        neighbours.insert(b);
      } else if (b == lit) {
        neighbours.insert(a);
      }
    }
  }
  const auto& current = tab().path;
  for (std::size_t e = 0; e < m_graphEdges.size(); ++e) {
    const auto [a, b] = m_graphEdges[e];
    const auto& from = m_graphNodes[static_cast<std::size_t>(a)];
    const auto& to = m_graphNodes[static_cast<std::size_t>(b)];
    const auto [ax, ay] = screen(from);
    const auto [bx, by] = screen(to);
    // Links run from the edge of one dot to the edge of the other, not through the dots.
    const float span = std::hypot(bx - ax, by - ay);
    const float ra = std::max(dotRadius(from.degree) * m_graphZoom, 2.5F);
    const float rb = std::max(dotRadius(to.degree) * m_graphZoom, 2.5F);
    const float ux = span > 0.0F ? (bx - ax) / span : 0.0F;
    const float uy = span > 0.0F ? (by - ay) / span : 0.0F;
    const float x0 = ax + ux * ra;
    const float y0 = ay + uy * ra;
    const float x1 = bx - ux * rb;
    const float y1 = by - uy * rb;
    const float length = std::max(span - ra - rb, 0.0F);
    const bool on = lit >= 0 && (a == lit || b == lit);
    auto* line = m_graphEdgeBoxes[e];
    line->setFill(on ? colorSpecFromRole(ColorRole::Primary, mix(0.18F, 0.85F))
                     : colorSpecFromRole(ColorRole::OnSurface, mix(0.18F, 0.03F)));
    const float thickness = on ? mix(1.0F, 1.8F) : 1.0F;
    line->arrange(renderer, {(x0 + x1 - length) / 2, (y0 + y1 - thickness) / 2, length, thickness});
    line->setRotation(std::atan2(by - ay, bx - ax));
  }
  for (std::size_t i = 0; i < m_graphNodes.size(); ++i) {
    auto& node = m_graphNodes[i];
    const auto [sx, sy] = screen(node);
    const float r = std::max(dotRadius(node.degree) * m_graphZoom, 2.5F);
    const bool focused = static_cast<int>(i) == lit && fade > 0.0F;
    const bool faded = lit >= 0 && !neighbours.contains(static_cast<int>(i));
    // Notes are tertiary, stronger the more links they have; tags are secondary; the lit and open
    // notes are primary. With groups on, each folder has its own colour.
    const float strength = node.tag ? 0.9F : m_graphShade ? dotStrength(node.degree, m_graphMaxDegree) : 0.9F;
    const float alpha = faded ? mix(strength, 0.08F) : strength;
    node.dot->setFill(focused || node.path == current ? colorSpecFromRole(ColorRole::Primary)
                      : node.tag                      ? colorSpecFromRole(ColorRole::Secondary, alpha)
                      : m_graphGrouped                ? graphGroupColor(node.group, alpha)
                                                      : colorSpecFromRole(ColorRole::Tertiary, alpha));
    if (node.tag) {
      // Tags are small diamonds: a square turned on its corner, no wider than a note's dot.
      const float side = r * 1.45F;
      node.dot->setRadius(std::min(2.0F, side / 4));
      node.dot->arrange(renderer, {sx - side / 2, sy - side / 2, side, side});
      node.dot->setRotation(0.785398F);
    } else {
      node.dot->setRadius(r);
      node.dot->arrange(renderer, {sx - r, sy - r, 2 * r, 2 * r});
    }
    // Names show once zoomed in enough, and always for the lit node and its neighbours.
    const bool named = lit >= 0 && fade > 0.5F ? neighbours.contains(static_cast<int>(i)) : m_graphZoom > 0.55F;
    node.label->setVisible(named);
    if (named) {
      node.label->setOpacity(faded ? mix(1.0F, 0.0F) : 1.0F);
      node.label->measure(renderer);
      node.label->arrange(renderer, {sx - node.label->width() / 2, sy + r + 3.0F, node.label->width(),
                                     node.label->height()});
    }
  }
  // A light cloud behind each folder's notes: a free outline that hugs them (see cloud.h), drawn
  // with Cairo in white and tinted with the folder's colour, with the folder's name above it.
  const bool clouds = m_graphGrouped && m_graphCloudsOn && m_graphGroups.size() > 1;
  const float scale = std::max(renderer.bufferScale().x, 1.0F);
  for (std::size_t g = 0; g < m_graphClouds.size(); ++g) {
    Image* cloud = m_graphClouds[g];
    Label* name = m_graphCloudLabels[g];
    std::vector<std::pair<float, float>> points;
    float pad = 0.0F;
    for (const auto& node : m_graphNodes) {
      if (node.group == static_cast<int>(g)) {
        points.push_back(screen(node));
        pad = std::max(pad, dotRadius(node.degree) * m_graphZoom);
      }
    }
    pad += 18.0F * m_graphZoom;
    const auto line = clouds ? cloudOutline(points, pad) : std::vector<std::pair<float, float>>{};
    cloud->setVisible(!line.empty());
    name->setVisible(!line.empty());
    if (line.empty()) {
      continue;
    }
    const auto [left, right] = std::ranges::minmax(line, {}, &std::pair<float, float>::first);
    const auto [high, low] = std::ranges::minmax(line, {}, &std::pair<float, float>::second);
    const float border = 1.5F;
    const float x0 = std::floor(left.first - border);
    const float y0 = std::floor(high.second - border);
    const float w = std::ceil(right.first + border) - x0;
    const float h = std::ceil(low.second + border) - y0;
    const int pw = std::max(1, static_cast<int>(std::ceil(w * scale)));
    const int ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    cairo_t* cr = cairo_create(surface);
    cairo_scale(cr, scale, scale);
    // Quadratic curves through the midpoints, as cubic ones, so the outline has no corners.
    const auto count = line.size();
    const auto mid = [&](std::size_t j) {
      const auto& [ax, ay] = line[j % count];
      const auto& [bx, by] = line[(j + 1) % count];
      return std::pair{(ax + bx) / 2 - x0, (ay + by) / 2 - y0};
    };
    auto [px, py] = mid(0);
    cairo_move_to(cr, px, py);
    for (std::size_t j = 1; j <= count; ++j) {
      const float cx = line[j % count].first - x0;
      const float cy = line[j % count].second - y0;
      const auto [ex, ey] = mid(j);
      cairo_curve_to(cr, px + 2.0F / 3 * (cx - px), py + 2.0F / 3 * (cy - py), ex + 2.0F / 3 * (cx - ex),
                     ey + 2.0F / 3 * (cy - ey), ex, ey);
      px = ex;
      py = ey;
    }
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.55);
    cairo_set_line_width(cr, border);
    cairo_stroke(cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    // Cairo keeps premultiplied BGRA; the image wants plain RGBA, and the colour comes from the tint.
    const auto* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(pw) * ph * 4, 255);
    for (int row = 0; row < ph; ++row) {
      for (int col = 0; col < pw; ++col) {
        pixels[(static_cast<std::size_t>(row) * pw + col) * 4 + 3] = data[row * stride + col * 4 + 3];
      }
    }
    cairo_surface_destroy(surface);
    cloud->setSourceRaw(renderer, pixels.data(), pixels.size(), pw, ph, pw * 4, PixmapFormat::RGBA);
    cloud->setTint(resolveColorSpec(graphGroupColor(static_cast<int>(g), 1.0F)));
    cloud->setOpacity(mix(1.0F, 0.35F));
    cloud->arrange(renderer, {x0, y0, w, h});
    // The name sits just above the cloud's highest point.
    name->setColor(graphGroupColor(static_cast<int>(g), mix(1.0F, 0.35F)));
    name->measure(renderer);
    name->arrange(renderer, {high.first - name->width() / 2, high.second - name->height() - 2.0F, name->width(),
                             name->height()});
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
