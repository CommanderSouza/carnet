#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "ui/controls/input.h"

#include <glib.h>

#include <algorithm>
#include <format>
#include <map>
#include <set>

namespace carnet {
namespace {

std::string folded(std::string_view text) {
  gchar* value = g_utf8_casefold(text.data(), static_cast<gssize>(text.size()));
  std::string out = value ? value : "";
  g_free(value);
  return out;
}

// Wikilink and Markdown-link targets in a note, in order, without duplicates.
std::vector<std::string> outgoing(std::string_view text) {
  std::vector<std::string> out;
  const auto add = [&out](std::string target) {
    if (!target.empty() && std::ranges::find(out, target) == out.end()) {
      out.push_back(std::move(target));
    }
  };
  for (std::size_t at = 0; (at = text.find("[[", at)) != std::string_view::npos;) {
    const auto end = text.find("]]", at + 2);
    if (end == std::string_view::npos) {
      break;
    }
    auto inside = text.substr(at + 2, end - at - 2);
    add(std::string(inside.substr(0, std::min(inside.find('|'), inside.find('#')))));
    at = end + 2;
  }
  for (std::size_t at = 0; (at = text.find("](", at)) != std::string_view::npos;) {
    const auto end = text.find(')', at + 2);
    if (end == std::string_view::npos) {
      break;
    }
    auto target = std::string(text.substr(at + 2, end - at - 2));
    if (target.find("://") == std::string::npos && !target.starts_with("mailto:")) {
      char* decoded = g_uri_unescape_string(target.c_str(), nullptr);
      add(decoded ? decoded : target);
      g_free(decoded);
    }
    at = end + 1;
  }
  return out;
}

// Whether `word` appears in `text` as a whole word (both already case-folded), so a note named
// "Home" is not mentioned by "homework".
bool containsWord(std::string_view text, std::string_view word) {
  const auto letter = [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) || u >= 0x80 || c == '_';
  };
  for (auto at = text.find(word); at != std::string_view::npos; at = text.find(word, at + 1)) {
    const bool startOk = at == 0 || !letter(text[at - 1]);
    const auto end = at + word.size();
    if (startOk && (end >= text.size() || !letter(text[end]))) {
      return true;
    }
  }
  return false;
}

} // namespace

// #tags in the body (outside code) plus the frontmatter's tags list.
void collectTags(std::string_view text, std::map<std::string, int>& counts) {
  const auto body = md::frontmatterEnd(text);
  std::set<std::string> seen;
  // Frontmatter: "tags: [a, b]", "tags: a" or a "  - a" list.
  if (body > 0) {
    const auto front = text.substr(0, body);
    const auto key = front.find("\ntags:");
    if (key != std::string_view::npos) {
      std::size_t at = key + 6;
      std::string values;
      const auto lineEnd = front.find('\n', at);
      values = std::string(front.substr(at, lineEnd - at));
      for (at = lineEnd + 1; at < front.size();) {
        const auto end = front.find('\n', at);
        const auto line = front.substr(at, end - at);
        const auto first = line.find_first_not_of(' ');
        // The list ends at the next key or at the closing "---".
        if (first == std::string_view::npos || line[first] != '-' || line.starts_with("---")) {
          break;
        }
        values += "," + std::string(line.substr(first + 1));
        at = end + 1;
      }
      std::string current;
      for (const char c : values + ",") {
        if (c == ',' || c == '[' || c == ']') {
          const auto first = current.find_first_not_of(" \"'#");
          const auto last = current.find_last_not_of(" \"'");
          if (first != std::string::npos) {
            seen.insert(current.substr(first, last - first + 1));
          }
          current.clear();
        } else {
          current += c;
        }
      }
    }
  }
  bool code = false;
  for (std::size_t start = body; start < text.size();) {
    const auto end = std::min(text.find('\n', start), text.size());
    const auto line = text.substr(start, end - start);
    if (line.starts_with("```")) {
      code = !code;
    } else if (!code) {
      for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '#' && (i == 0 || line[i - 1] == ' ') && i + 1 < line.size()
            && (std::isalpha(static_cast<unsigned char>(line[i + 1])) || static_cast<unsigned char>(line[i + 1]) >= 0x80)) {
          std::size_t j = i + 1;
          while (j < line.size() && (std::isalnum(static_cast<unsigned char>(line[j])) || line[j] == '_' || line[j] == '-'
                                     || line[j] == '/' || static_cast<unsigned char>(line[j]) >= 0x80)) {
            ++j;
          }
          seen.insert(std::string(line.substr(i + 1, j - i - 1)));
          i = j;
        }
      }
    }
    start = end + 1;
  }
  for (const auto& tag : seen) {
    ++counts[tag];
  }
}

namespace {

std::unique_ptr<Label> heading(std::string text, std::string count = {}) {
  return ui::label({.text = count.empty() ? text : text + "   " + count, .fontSize = Style::fontSizeCaption,
                    .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
                    .maxLines = 1});
}

std::unique_ptr<Label> hint(std::string text) {
  return ui::label({.text = std::move(text), .fontSize = Style::fontSizeCaption,
                    .color = colorSpecFromRole(ColorRole::OnSurfaceVariant, 0.8F), .maxLines = 3});
}

std::vector<std::pair<std::string, int>> ordered(const std::map<std::string, int>& counts, std::string_view filter,
                                                 bool byCount) {
  std::vector<std::pair<std::string, int>> out;
  const auto needle = folded(filter);
  for (const auto& item : counts) {
    if (needle.empty() || folded(item.first).find(needle) != std::string::npos) {
      out.push_back(item);
    }
  }
  if (byCount) {
    std::ranges::stable_sort(out, [](const auto& a, const auto& b) { return a.second > b.second; });
  }
  return out;
}

// The icon Obsidian would show for a property, guessed from its name and a sample value.
const char* propertyGlyph(const std::string& key, const std::string& sample) {
  if (key == "tags") return "tag";
  if (key == "aliases") return "corner-down-right";
  if (key == "cssclasses") return "list";
  if (sample == "true" || sample == "false") return "checkbox";
  if (sample.size() >= 10 && std::isdigit(static_cast<unsigned char>(sample[0])) && sample[4] == '-' && sample[7] == '-') {
    return "calendar";
  }
  if (!sample.empty() && sample.find_first_not_of("0123456789.-") == std::string::npos) return "hash";
  if (sample.find(", ") != std::string::npos) return "list";
  return "align-left";
}

} // namespace

void Window::buildRightBar() {
  auto bar = std::make_unique<ManualBox>();
  m_rightBar = bar.get();
  bar->setFill(clearColorSpec());
  bar->setClipChildren(true);
  auto list = std::make_unique<ScrollView>();
  m_rightList = list.get();
  list->setFill(clearColorSpec());
  list->setRadius(0);
  list->setViewportPaddingH(Style::spaceMd);
  list->setViewportPaddingV(Style::spaceSm);
  list->content()->setAlign(FlexAlign::Stretch);
  list->content()->setGap(1.0F);
  bar->addChild(std::move(list));
  // Tags and properties: filter as you type, sort by name or by how often they are used.
  auto tools = ui::row({.out = &m_rightTools, .align = FlexAlign::Center, .gap = Style::spaceXs, .visible = false});
  tools->addChild(ui::input({.out = &m_rightFilter, .placeholder = "Filter…", .fontSize = Style::fontSizeCaption,
                             .controlHeight = Style::controlHeightSm, .clearButtonEnabled = true, .flexGrow = 1.0F}));
  tools->addChild(ui::button({.out = &m_rightSort, .glyph = "sort-ascending-letters", .glyphSize = Style::baseGlyphSize,
                              .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                              .tooltip = "Sort by name", .minWidth = Style::controlHeightSm, .onClick = [this] {
                                m_rightByCount = !m_rightByCount;
                                saveSettings();
                                refreshRight();
                              }}));
  bar->addChild(std::move(tools));
  m_rightFilter->setOnChange([this](const std::string&) { refreshRight(); });
  m_root->addChild(std::move(bar));
  m_root->addChild(ui::box({.out = &m_rightDivider, .fill = colorSpecFromRole(ColorRole::OnSurface, 0.08F)}));

  // In the header, above the bar: one icon per panel, then the toggle at the far right.
  const char* glyphs[] = {"arrow-right-to-arc", "arrow-right-from-arc", "tag", "list-details", "list"};
  const char* tips[] = {"Backlinks", "Outgoing links", "Tags", "All properties", "Outline"};
  for (int i = 0; i < 5; ++i) {
    m_header->addChild(ui::button({.out = &m_rightButtons[i], .glyph = glyphs[i], .glyphSize = Style::baseGlyphSize,
                                   .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                   .tooltip = tips[i], .minWidth = Style::controlHeightSm,
                                   .onClick = [this, i] { setRightPanel(static_cast<RightPanel>(i)); }}));
  }
  m_header->addChild(ui::button({.out = &m_rightToggle, .glyph = "layout-sidebar-right",
                                 .glyphSize = Style::baseGlyphSize, .controlHeight = Style::controlHeightSm,
                                 .variant = ButtonVariant::Ghost, .tooltip = "Toggle right sidebar",
                                 .minWidth = Style::controlHeightSm, .onClick = [this] { setRightBar(!m_rightOpen); }}));
  m_header->addChild(ui::button({.out = &m_tabsMenuButton, .glyph = "chevron-down", .glyphSize = Style::baseGlyphSize,
                                 .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                 .tooltip = "Open tabs", .minWidth = Style::controlHeightSm, .onClick = [this] {
                                   float x = 0.0F;
                                   float y = 0.0F;
                                   Node::absolutePosition(m_tabsMenuButton, x, y);
                                   openMenu(Menu::Tabs, {}, x + Style::controlHeightSm, y + Style::controlHeightSm + 2.0F);
                                 }}));
}

void Window::setRightBar(bool open) {
  if (open == m_rightOpen) {
    return;
  }
  m_rightOpen = open;
  if (open) {
    refreshRight();
  }
  saveSettings();
  m_animations.animate(m_rightProgress, open ? 1.0F : 0.0F, 180.0F, Easing::EaseOutCubic,
                       [this](float value) {
                         m_rightProgress = value;
                         m_surface.requestLayout();
                       },
                       {}, &m_rightProgress);
}

void Window::setRightPanel(RightPanel panel) {
  m_rightPanel = panel;
  setRightBar(true);
  refreshRight();
  saveSettings();
}

void Window::goToLine(int line) {
  const auto& path = tab().path;
  if (path.empty() || specialTab(path)) {
    return;
  }
  if (tab().mode == Mode::Read) {
    for (const auto& [source, node] : m_headings) {
      if (source == line) {
        float nodeX = 0.0F;
        float nodeY = 0.0F;
        float topX = 0.0F;
        float topY = 0.0F;
        Node::absolutePosition(node, nodeX, nodeY);
        Node::absolutePosition(m_reader->content(), topX, topY);
        m_reader->setScrollOffset(std::max(0.0F, nodeY - topY - Style::spaceSm));
        m_surface.requestLayout();
        return;
      }
    }
    return;
  }
  // Editing view: put the caret on that line; the editor scrolls to it.
  const auto& text = note(path).text;
  std::size_t offset = 0;
  for (int i = 0; i < line && offset != std::string::npos; ++i) {
    offset = text.find('\n', offset);
    offset = offset == std::string::npos ? text.size() : offset + 1;
  }
  m_editor->selectRange(offset, offset);
  m_input.setFocus(m_editor->inputArea());
  m_surface.requestLayout();
}

void Window::refreshRight() {
  if (!m_rightBar || !m_vault) {
    return;
  }
  for (int i = 0; i < 5; ++i) {
    styleRow(*m_rightButtons[i], static_cast<int>(m_rightPanel) == i);
  }
  // In the graph and Cards View, the panels describe the hovered note instead of the open tab.
  const bool inGraph = !m_tabs.empty() && (tab().path == graphTab || tab().path == cardsTab);
  const bool peeking = inGraph && !m_peekPath.empty() && m_vault->exists(m_peekPath);
  // With no note hovered there, the note panels list every note the view shows instead.
  const bool allNotes = inGraph && !peeking && m_rightPanel != RightPanel::Tags && m_rightPanel != RightPanel::Properties;
  if (allNotes != m_rightAllNotes) {
    m_rightAllNotes = allNotes;
    m_surface.requestLayout();
  }
  m_rightSort->setGlyph(m_rightByCount ? (allNotes ? "sort-descending" : "sort-descending-numbers") : "sort-ascending-letters");
  m_rightSort->setTooltip(allNotes ? (m_rightByCount ? "Recently changed first; click to sort by name"
                                                     : "Sorted by name; click to sort by last change")
                                   : (m_rightByCount ? "Sorted by use; click to sort by name"
                                                     : "Sorted by name; click to sort by use"));
  m_rightFilter->setPlaceholder(allNotes ? "Find a note by name or text…" : "Filter…");
  if (!m_rightOpen) {
    return;
  }
  auto& content = *m_rightList->content();
  while (!content.children().empty()) {
    content.removeChild(content.children().back().get());
  }
  const auto current = peeking ? m_peekPath : m_tabs.empty() ? std::string{} : tab().path;
  const bool noteOpen = !current.empty() && !specialTab(current);
  const auto textOf = [this](const std::string& path) -> std::string {
    if (const auto it = m_notes.find(path); it != m_notes.end()) {
      return it->second.text;
    }
    try {
      return m_vault->read(path);
    } catch (const std::exception&) {
      return {};
    }
  };
  const char* openHint = "Open a note to see ";
  const auto openRow = [this](std::string text, const char* glyph, std::string path, bool dim = false) {
    auto button = listRow(std::move(text), glyph, 0.0F, false, [this, path] {
      DeferredCall::callLater([this, path] { open(path); });
    });
    if (dim) {
      button->setOpacity(0.6F);
    }
    return button;
  };
  // Every note's text, read once for this refresh.
  std::vector<std::pair<std::string, std::string>> notes;
  const auto loadAll = [&] {
    for (const auto& entry : m_vault->entries()) {
      if (!entry.folder && entry.kind.empty()) {
        try {
          notes.emplace_back(entry.path, entry.path == current ? textOf(current) : m_vault->read(entry.path));
        } catch (const std::exception&) {
        }
      }
    }
  };

  if (allNotes) {
    // Every note in the view's folder, matched by name or by text; a text match shows its line.
    const auto& folder = tab().path == graphTab ? m_graphFolder : m_cardsFolder;
    const auto inside = folder.empty() ? std::string{} : folder + "/";
    const auto needle = folded(m_rightFilter->value());
    struct Found {
      std::string path;
      std::string line;
      std::int64_t modified = 0;
    };
    std::vector<Found> found;
    for (const auto& entry : m_vault->entries()) {
      if (entry.folder || !entry.kind.empty() || !entry.path.starts_with(inside)) {
        continue;
      }
      Found item{entry.path, {}, m_vault->modified(entry.path)};
      if (!needle.empty() && folded(entry.name).find(needle) == std::string::npos) {
        // The first line that contains the text, for context.
        const auto text = textOf(entry.path);
        std::string line;
        for (std::size_t start = 0; start < text.size();) {
          const auto end = std::min(text.find('\n', start), text.size());
          if (folded(std::string_view(text).substr(start, end - start)).find(needle) != std::string::npos) {
            line = text.substr(start, end - start);
            break;
          }
          start = end + 1;
        }
        if (line.empty()) {
          continue;
        }
        const auto first = line.find_first_not_of(" \t-*>#");
        item.line = first == std::string::npos ? line : line.substr(first);
      }
      found.push_back(std::move(item));
    }
    if (m_rightByCount) {
      std::ranges::sort(found, std::greater{}, &Found::modified);
    } else {
      std::ranges::sort(found, {}, [](const Found& item) { return folded(noteName(item.path)); });
    }
    content.addChild(heading(needle.empty() ? "All notes" : "Matching notes", std::to_string(found.size())));
    if (found.empty()) {
      content.addChild(hint(needle.empty() ? "No notes here yet." : "No note matches."));
    }
    for (const auto& item : found) {
      content.addChild(openRow(noteName(item.path), "file-text", item.path));
      if (!item.line.empty()) {
        const auto path = item.path;
        auto row = listRow(item.line, nullptr, 22.0F, false, [this, path] {
          DeferredCall::callLater([this, path] { open(path); });
        });
        row->setFontSize(Style::fontSizeCaption);
        content.addChild(std::move(row));
      }
    }
    m_surface.requestLayout();
    return;
  }
  if (peeking) {
    // Which note the panels describe; click it to open it.
    content.addChild(openRow(noteName(current), "eye", current));
    content.addChild(ui::label({.text = "", .height = Style::spaceSm}));
  }
  switch (m_rightPanel) {
  case RightPanel::Backlinks: {
    if (!noteOpen) {
      content.addChild(hint(std::string(openHint) + "what links to it."));
      break;
    }
    loadAll();
    const auto name = noteName(current);
    std::vector<std::pair<std::string, std::vector<std::string>>> linked;
    std::vector<std::string> unlinked;
    for (const auto& [path, text] : notes) {
      if (path == current) {
        continue;
      }
      bool links = false;
      for (const auto& target : outgoing(text)) {
        if (m_vault->resolve(target) == current) {
          links = true;
          break;
        }
      }
      if (links) {
        // The lines that mention it, for context.
        std::vector<std::string> lines;
        for (std::size_t start = 0; start < text.size() && lines.size() < 3;) {
          const auto end = std::min(text.find('\n', start), text.size());
          const auto line = text.substr(start, end - start);
          if (line.find("[[") != std::string::npos && folded(line).find(folded(name)) != std::string::npos) {
            const auto first = line.find_first_not_of(" \t-*>");
            lines.push_back(first == std::string::npos ? line : line.substr(first));
          }
          start = end + 1;
        }
        linked.emplace_back(path, std::move(lines));
      } else if (name.size() > 2 && containsWord(folded(text), folded(name))) {
        unlinked.push_back(path);
      }
    }
    content.addChild(heading("Linked mentions", std::to_string(linked.size())));
    if (linked.empty()) {
      content.addChild(hint("No backlinks found."));
    }
    for (const auto& [path, lines] : linked) {
      content.addChild(openRow(noteName(path), "file-text", path));
      for (const auto& line : lines) {
        auto row = listRow(line, nullptr, 22.0F, false, [this, path] {
          DeferredCall::callLater([this, path] { open(path); });
        });
        row->setFontSize(Style::fontSizeCaption);
        content.addChild(std::move(row));
      }
    }
    content.addChild(ui::label({.text = "", .height = Style::spaceMd}));
    content.addChild(heading("Unlinked mentions", std::to_string(unlinked.size())));
    for (const auto& path : unlinked) {
      content.addChild(openRow(noteName(path), "file-text", path, true));
    }
    break;
  }
  case RightPanel::Outgoing: {
    if (!noteOpen) {
      content.addChild(hint(std::string(openHint) + "where it links."));
      break;
    }
    const auto text = textOf(current);
    const auto targets = outgoing(text);
    content.addChild(heading("Links", std::to_string(targets.size())));
    if (targets.empty()) {
      content.addChild(hint("This note has no links."));
    }
    std::set<std::string> linked;
    for (const auto& target : targets) {
      if (const auto path = m_vault->resolve(target)) {
        linked.insert(*path);
        content.addChild(openRow(noteName(*path), "file-text", *path));
      } else {
        auto row = listRow(target + "  (not created yet)", "file-plus", 0.0F, false, [this, target] {
          DeferredCall::callLater([this, target] { openLink({md::Run::Kind::WikiLink, target, target}); });
        });
        row->setOpacity(0.6F);
        content.addChild(std::move(row));
      }
    }
    content.addChild(ui::label({.text = "", .height = Style::spaceMd}));
    // Other notes named in this one without a link.
    std::vector<std::string> mentions;
    const auto haystack = folded(text);
    for (const auto& entry : m_vault->entries()) {
      if (!entry.folder && entry.kind.empty() && entry.path != current && !linked.contains(entry.path)
          && entry.name.size() > 2 && containsWord(haystack, folded(entry.name))) {
        mentions.push_back(entry.path);
      }
    }
    content.addChild(heading("Unlinked mentions", std::to_string(mentions.size())));
    for (const auto& path : mentions) {
      content.addChild(openRow(noteName(path), "file-text", path, true));
    }
    break;
  }
  case RightPanel::Tags: {
    // The note's own tags (open or hovered); every tag in the vault only when no note is shown.
    std::map<std::string, int> counts;
    if (noteOpen) {
      collectTags(textOf(current), counts);
    } else {
      loadAll();
      for (const auto& [path, text] : notes) {
        collectTags(text, counts);
      }
    }
    if (counts.empty()) {
      content.addChild(hint(noteOpen ? "This note has no tags." : "No tags found."));
    }
    for (const auto& [tag, count] : ordered(counts, m_rightFilter->value(), m_rightByCount)) {
      const auto query = "#" + tag;
      auto row = listRow(std::format("#{}", tag), "hash", 0.0F, false, [this, query] {
        m_searchInput->setValue(query);
        setSidebar(true);
        setPanel(Panel::Search);
        refreshSearch();
      });
      row->setBadge(std::to_string(count));
      content.addChild(std::move(row));
    }
    break;
  }
  case RightPanel::Properties: {
    if (noteOpen) {
      // The note's own properties (open or hovered), with their values.
      const auto text = textOf(current);
      bool any = false;
      for (const auto& block : md::parse(text.substr(0, md::frontmatterEnd(text)), colors())) {
        if (block.kind == md::Block::Kind::Properties) {
          for (const auto& [key, value] : block.properties) {
            any = true;
            // The value on its own line under the name: a badge would cover the name when long.
            content.addChild(listRow(key, propertyGlyph(key, value), 0.0F, false, [] {}));
            if (!value.empty()) {
              auto row = listRow(value, nullptr, 22.0F, false, [] {});
              row->setFontSize(Style::fontSizeCaption);
              row->setOpacity(0.8F);
              content.addChild(std::move(row));
            }
          }
        }
      }
      if (!any) {
        content.addChild(hint("This note has no properties."));
      }
      break;
    }
    loadAll();
    // Obsidian always lists its three built-in properties, used or not.
    std::map<std::string, int> counts{{"aliases", 0}, {"cssclasses", 0}, {"tags", 0}};
    std::map<std::string, std::string> samples;
    for (const auto& [path, text] : notes) {
      for (const auto& block : md::parse(text.substr(0, md::frontmatterEnd(text)), colors())) {
        if (block.kind == md::Block::Kind::Properties) {
          for (const auto& [key, value] : block.properties) {
            ++counts[key];
            if (samples[key].empty()) {
              samples[key] = value;
            }
          }
        }
      }
    }
    for (const auto& [key, count] : ordered(counts, m_rightFilter->value(), m_rightByCount)) {
      auto row = listRow(key, propertyGlyph(key, samples[key]), 0.0F, false, [] {});
      row->setBadge(std::to_string(count));
      content.addChild(std::move(row));
    }
    break;
  }
  case RightPanel::Outline: {
    if (!noteOpen) {
      content.addChild(hint(std::string(openHint) + "its headings."));
      break;
    }
    bool any = false;
    for (const auto& block : md::parse(textOf(current), colors())) {
      if (block.kind != md::Block::Kind::Heading) {
        continue;
      }
      any = true;
      std::string title;
      for (const auto& run : block.runs) {
        title += run.markup;
      }
      // Markup to plain text for the row.
      std::string plain;
      bool tag = false;
      for (const char c : title) {
        tag = c == '<' ? true : c == '>' ? false : tag;
        if (!tag && c != '>') {
          plain += c;
        }
      }
      const int line = block.line;
      // A hovered note's heading opens the note at that heading.
      const auto target = peeking ? current : std::string{};
      content.addChild(listRow(plain, nullptr, static_cast<float>(block.level - 1) * 14.0F, false, [this, line, target] {
        DeferredCall::callLater([this, line, target] {
          if (!target.empty()) {
            open(target);
          }
          goToLine(line);
        });
      }));
    }
    if (!any) {
      content.addChild(hint("No headings found."));
    }
    break;
  }
  }
  m_surface.requestLayout();
}

} // namespace carnet
