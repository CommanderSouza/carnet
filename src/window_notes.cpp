#include "window.h"

#include "core/deferred_call.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"

#include <gio/gio.h>

#include <algorithm>
#include <format>

namespace carnet {
namespace {

// Visible text of a small piece of our own markup: tags dropped, entities decoded.
std::string plainText(std::string_view markup) {
  std::string out;
  bool tag = false;
  for (std::size_t i = 0; i < markup.size(); ++i) {
    const char c = markup[i];
    if (c == '<') {
      tag = true;
    } else if (c == '>') {
      tag = false;
    } else if (!tag) {
      if (c == '&') {
        const auto end = markup.find(';', i);
        const auto entity = markup.substr(i, end - i + 1);
        out += entity == "&lt;" ? "<" : entity == "&gt;" ? ">" : entity == "&amp;" ? "&"
             : entity == "&quot;" ? "\"" : entity == "&#39;" || entity == "&apos;" ? "'" : std::string(entity);
        i = end;
      } else {
        out += c;
      }
    }
  }
  return out;
}

// Splits Text markup at spaces outside tags, so a paragraph with links can wrap word by word.
std::vector<std::string> words(std::string_view markup) {
  std::vector<std::string> out;
  std::string current;
  int depth = 0;
  for (std::size_t i = 0; i < markup.size(); ++i) {
    const char c = markup[i];
    if (c == '<') {
      depth += (i + 1 < markup.size() && markup[i + 1] == '/') ? -1 : 1;
    }
    current += c == '\n' ? ' ' : c;
    if ((c == ' ' || c == '\n') && depth == 0) {
      out.push_back(std::move(current));
      current.clear();
    }
  }
  if (!current.empty()) {
    out.push_back(std::move(current));
  }
  return out;
}

const char* calloutGlyph(const std::string& type) {
  if (type == "info" || type == "todo") return "info-circle";
  if (type == "tip" || type == "hint" || type == "important") return "bulb";
  if (type == "warning" || type == "caution" || type == "attention" || type == "danger" || type == "error"
      || type == "bug" || type == "failure" || type == "fail" || type == "missing") return "alert-triangle";
  if (type == "success" || type == "check" || type == "done") return "check";
  if (type == "question" || type == "faq" || type == "help") return "help";
  if (type == "quote" || type == "cite") return "quote";
  return "pencil";
}

ColorRole calloutColor(const std::string& type) {
  if (type == "warning" || type == "caution" || type == "attention") return ColorRole::Tertiary;
  if (type == "danger" || type == "error" || type == "bug" || type == "failure" || type == "fail") {
    return ColorRole::Error;
  }
  if (type == "success" || type == "check" || type == "done" || type == "tip" || type == "hint") {
    return ColorRole::Secondary;
  }
  return ColorRole::Primary;
}

} // namespace

Window::Note& Window::note(const std::string& path) {
  auto it = m_notes.find(path);
  if (it == m_notes.end()) {
    Note loaded;
    try {
      loaded.text = m_vault->read(path);
      loaded.modified = m_vault->modified(path);
    } catch (const std::exception& error) {
      showNotice(error.what(), true);
    }
    it = m_notes.emplace(path, std::move(loaded)).first;
  }
  return it->second;
}

void Window::newTab(std::string path) {
  if (!m_tabs.empty() && tab().mode == Mode::Edit && !m_shownPath.empty()) {
    tab().scroll = m_editor->documentScroll();
  }
  m_tabs.push_back({.path = std::move(path)});
  m_selected = m_tabs.size() - 1;
  rebuildTabs();
  showCurrent();
  saveSettings();
}

void Window::selectTab(std::size_t index) {
  if (index >= m_tabs.size()) {
    return;
  }
  if (tab().mode == Mode::Edit && !m_shownPath.empty()) {
    tab().scroll = m_editor->documentScroll();
  }
  m_selected = index;
  m_shownPath.clear();
  rebuildTabs();
  showCurrent();
  saveSettings();
}

void Window::closeTab(std::size_t index) {
  if (index >= m_tabs.size()) {
    return;
  }
  saveNow();
  m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(index));
  if (m_tabs.empty()) {
    m_tabs.push_back({});
  }
  m_selected = std::min(m_selected > index ? m_selected - 1 : m_selected, m_tabs.size() - 1);
  m_shownPath.clear();
  rebuildTabs();
  showCurrent();
  saveSettings();
}

void Window::rebuildTabs() {
  while (!m_tabStrip->children().empty()) {
    m_tabStrip->removeChild(m_tabStrip->children().back().get());
  }
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    const bool selected = i == m_selected;
    const auto title = m_tabs[i].path.empty()       ? std::string("New tab")
                       : m_tabs[i].path == graphTab ? std::string("Graph view")
                       : m_tabs[i].path == cardsTab ? std::string("Cards View")
                                                    : noteName(m_tabs[i].path);
    // Family tabs (as in Luciole and Lucarne): a rounded pill, primary when selected.
    auto chip = ui::row({.align = FlexAlign::Center, .gap = 0.0F, .paddingH = Style::spaceXs,
                         .fill = selected ? colorSpecFromRole(ColorRole::Primary) : clearColorSpec(),
                         .styleRadius = Style::radiusMd, .height = Style::controlHeightSm});
    const auto ink = colorSpecFromRole(selected ? ColorRole::OnPrimary : ColorRole::OnSurfaceVariant);
    const auto hover = colorSpecFromRole(selected ? ColorRole::OnPrimary : ColorRole::OnSurface);
    Button::ButtonPalette palette;
    palette.normal = {clearColorSpec(), clearColorSpec(), ink};
    palette.hover = {clearColorSpec(), clearColorSpec(), hover};
    palette.pressed = palette.hover;
    palette.disabled = palette.normal;
    auto name = ui::button({.text = title, .fontSize = Style::fontSizeCaption, .controlHeight = Style::controlHeightSm,
                            .variant = ButtonVariant::Ghost, .tooltip = m_tabs[i].path, .paddingH = Style::spaceXs,
                            .width = std::max(40.0F, m_tabWidth - Style::controlHeightSm - 2 * Style::spaceXs),
                            .onClick = [this, i] { DeferredCall::callLater([this, i] { selectTab(i); }); }});
    name->setContentAlign(ButtonContentAlign::Start);
    name->setCustomPalette(palette);
    if (selected) {
      name->label()->setFontWeight(FontWeight::SemiBold);
    }
    chip->addChild(std::move(name));
    auto close = ui::button({.glyph = "x", .glyphSize = Style::baseGlyphSize * 0.85F,
                             .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                             .tooltip = "Close tab (Ctrl+W)", .minWidth = Style::controlHeightSm,
                             .onClick = [this, i] { DeferredCall::callLater([this, i] { closeTab(i); }); }});
    close->setCustomPalette(palette);
    close->setOpacity(selected ? 1.0F : 0.7F);
    chip->addChild(std::move(close));
    m_tabStrip->addChild(std::move(chip));
  }
  m_surface.requestLayout();
}

void Window::open(const std::string& path, bool inNewTab) {
  if (inNewTab) {
    newTab(path);
    return;
  }
  auto& current = tab();
  if (current.path == path) {
    return;
  }
  if (current.mode == Mode::Edit && !m_shownPath.empty()) {
    current.scroll = m_editor->documentScroll();
  }
  if (!current.path.empty()) {
    current.back.push_back(current.path);
  }
  current.forward.clear();
  current.path = path;
  current.scroll = {};
  m_shownPath.clear();
  rebuildTabs();
  showCurrent();
  saveSettings();
}

void Window::goBack(bool forward) {
  auto& current = tab();
  auto& from = forward ? current.forward : current.back;
  auto& to = forward ? current.back : current.forward;
  if (from.empty()) {
    return;
  }
  if (!current.path.empty()) {
    to.push_back(current.path);
  }
  current.path = from.back();
  from.pop_back();
  current.scroll = {};
  m_shownPath.clear();
  rebuildTabs();
  showCurrent();
}

void Window::openLink(const md::Run& run) {
  switch (run.kind) {
  case md::Run::Kind::WikiLink: {
    if (const auto path = m_vault->resolve(run.target)) {
      open(*path);
      return;
    }
    // Like Obsidian: following a link to a missing note creates it.
    try {
      const auto created = m_vault->createNote("", run.target);
      m_vault->scan();
      m_fingerprint = m_vault->fingerprint();
      refreshTree();
      open(created);
      setMode(Mode::Edit);
    } catch (const std::exception& error) {
      showNotice(error.what(), true);
    }
    return;
  }
  case md::Run::Kind::Url: {
    const auto& target = run.target;
    if (target.find("://") != std::string::npos || target.starts_with("mailto:")) {
      g_app_info_launch_default_for_uri(target.c_str(), nullptr, nullptr);
      return;
    }
    // [text](Some%20Note.md): a Markdown link to another note.
    char* decoded = g_uri_unescape_string(target.c_str(), nullptr);
    const std::string wanted = decoded ? decoded : target;
    g_free(decoded);
    if (const auto path = m_vault->resolve(wanted)) {
      open(*path);
    } else {
      showNotice(std::format("“{}” was not found in this vault.", wanted), true);
    }
    return;
  }
  case md::Run::Kind::Tag:
    m_searchInput->setValue("#" + run.target);
    setSidebar(true);
    setPanel(Panel::Search);
    refreshSearch();
    return;
  case md::Run::Kind::Text: return;
  }
}

void Window::setMode(Mode mode) {
  if (tab().path.empty() || specialTab(tab().path)) {
    return;
  }
  if (tab().mode == Mode::Edit && !m_shownPath.empty()) {
    tab().scroll = m_editor->documentScroll();
  }
  saveNow();
  tab().mode = mode;
  m_shownPath.clear();
  showCurrent();
  saveSettings();
}

void Window::showCurrent() {
  const auto& current = tab();
  const bool graph = current.path == graphTab;
  const bool cards = current.path == cardsTab;
  const bool empty = current.path.empty() || graph || cards;
  m_graphLayer->setVisible(graph);
  m_cardsLayer->setVisible(cards);
  m_nav->setVisible(!graph && !cards);
  m_welcome->setVisible(current.path.empty());
  m_editorLayer->setVisible(!empty && current.mode == Mode::Edit);
  m_reader->setVisible(!empty && current.mode == Mode::Read);
  m_modeButton->setVisible(!empty);
  m_backButton->setEnabled(!current.back.empty());
  m_forwardButton->setEnabled(!current.forward.empty());
  if (graph) {
    m_surface.setTitle("Graph view");
    m_shownPath.clear();
    m_status->setText("");
    m_editor->setEnabled(false);
    rebuildGraph();
    refreshRight();
    m_surface.requestLayout();
    return;
  }
  m_graphTimer.stop();
  if (cards) {
    m_surface.setTitle("Cards View");
    m_shownPath.clear();
    m_status->setText("");
    m_editor->setEnabled(false);
    rebuildCards();
    refreshRight();
    m_surface.requestLayout();
    return;
  }
  if (empty) {
    m_breadcrumb->setText("");
    m_surface.setTitle("Notes");
    m_shownPath.clear();
    m_status->setText("");
    m_editor->setEnabled(false);
    refreshTree();
    m_surface.requestLayout();
    return;
  }
  // The note's name is on its tab; the bar shows only the folders it lives in.
  std::string crumb;
  for (std::size_t start = 0, slash; (slash = current.path.find('/', start)) != std::string::npos;
       start = slash + 1) {
    crumb += (crumb.empty() ? "" : "  /  ") + current.path.substr(start, slash - start);
  }
  m_breadcrumb->setText(crumb);
  m_surface.setTitle(noteName(current.path));
  m_modeButton->setGlyph(current.mode == Mode::Edit ? "book" : "pencil");
  m_modeButton->setTooltip(current.mode == Mode::Edit ? "Reading view (Ctrl+E)" : "Edit (Ctrl+E)");
  auto& state = note(current.path);
  if (current.mode == Mode::Edit) {
    m_editor->setEnabled(true);
    if (m_shownPath != current.path) {
      m_loading = true;
      m_editor->setValue(state.text);
      m_editor->selectRange(0, 0);
      m_editor->restoreDocumentScroll(current.scroll.first, current.scroll.second);
      m_loading = false;
      m_shownPath = current.path;
    }
    if (!m_shade->visible()) {
      m_input.setFocus(m_editor->inputArea());
    }
  } else {
    m_editor->setEnabled(false);
    m_shownPath.clear();
    rebuildReader();
  }
  updateStatus();
  refreshTree();
  refreshRight();
  m_surface.requestLayout();
}

void Window::updateStatus() {
  const auto& current = tab();
  if (current.path.empty() || specialTab(current.path)) {
    m_status->setText(statusText(""));
    m_surface.requestLayout();
    return;
  }
  const auto [wordCount, characters] = md::counts(note(current.path).text);
  m_backlinkCount = m_vault->backlinks(current.path).size();
  m_status->setText(statusText(std::format("{} backlink{}    {} word{}    {} character{}", m_backlinkCount,
                                           m_backlinkCount == 1 ? "" : "s", wordCount, wordCount == 1 ? "" : "s",
                                           characters, characters == 1 ? "" : "s")));
  m_surface.requestLayout();
}

void Window::edited(const std::string& text) {
  if (m_loading || m_shownPath.empty()) {
    return;
  }
  auto& state = note(m_shownPath);
  if (state.text == text) {
    return;
  }
  state.text = text;
  state.dirty = true;
  // Saved shortly after typing stops, like Obsidian; nothing to press.
  m_saveTimer.start(std::chrono::milliseconds(700), [this] { saveNow(); });
  const auto [wordCount, characters] = md::counts(text);
  m_status->setText(statusText(std::format("{} backlink{}    {} word{}    {} character{}", m_backlinkCount,
                                           m_backlinkCount == 1 ? "" : "s", wordCount, wordCount == 1 ? "" : "s",
                                           characters, characters == 1 ? "" : "s")));
  m_surface.requestLayout();
}

void Window::saveNow() {
  if (!m_vault) {
    return;
  }
  m_saveTimer.stop();
  bool wrote = false;
  for (auto& [path, state] : m_notes) {
    if (!state.dirty) {
      continue;
    }
    try {
      m_vault->write(path, state.text);
      state.modified = m_vault->modified(path);
      state.dirty = false;
      wrote = true;
    } catch (const std::exception& error) {
      showNotice(std::format("Could not save “{}”: {}", noteName(path), error.what()), true);
    }
  }
  if (wrote) {
    m_fingerprint = m_vault->fingerprint(); // our own write is not an outside change
    refreshRight();
    scheduleSync(5); // sync on change, once typing has settled
  }
}

void Window::newNote(std::string folder) {
  // Ask for the name first; nothing is created if the dialog is cancelled.
  openDialog(Dialog::NewNote, std::move(folder));
}

void Window::openDaily() {
  try {
    const auto path = m_vault->dailyNote();
    m_vault->scan();
    m_fingerprint = m_vault->fingerprint();
    open(path);
  } catch (const std::exception& error) {
    showNotice(error.what(), true);
  }
}

void Window::rebuildReader() {
  auto& content = *m_reader->content();
  while (!content.children().empty()) {
    content.removeChild(content.children().back().get());
  }
  m_headings.clear();
  const auto& text = note(tab().path).text;
  // The note name as a title, like Obsidian's inline title.
  Label* title = nullptr;
  content.addChild(ui::label({.out = &title, .text = noteName(tab().path), .fontSize = m_readingSize * 1.4F,
                              .fontWeight = FontWeight::Bold, .color = colorSpecFromRole(ColorRole::OnSurface),
                              .maxLines = 3}));
  if (!m_readingFont.empty()) {
    title->setFontFamily(m_readingFont);
  }
  // Consecutive list items share a tight group, so lists read as one block, like Obsidian's.
  Flex* list = nullptr;
  for (const auto& block : md::parse(text, colors())) {
    if (block.kind != md::Block::Kind::ListItem) {
      list = nullptr;
      addBlock(content, block);
      continue;
    }
    if (!list) {
      auto group = ui::column({.align = FlexAlign::Stretch, .gap = 0.0F});
      list = group.get();
      content.addChild(std::move(group));
    }
    addBlock(*list, block);
  }
  m_reader->setScrollOffset(0.0F);
  m_surface.requestLayout();
}

void Window::addRuns(Flex& parent, const std::vector<md::Run>& runs, float fontSize, bool bold, ColorRole color) {
  const bool links = std::ranges::any_of(runs, [](const md::Run& run) { return run.kind != md::Run::Kind::Text; });
  const auto weight = bold ? FontWeight::Bold : FontWeight::Normal;
  if (!links) {
    std::string markup;
    for (const auto& run : runs) {
      markup += run.markup;
    }
    Label* label = nullptr;
    parent.addChild(ui::label({.out = &label, .fontSize = fontSize, .fontWeight = weight,
                               .color = colorSpecFromRole(color), .maxLines = 0}));
    label->setUseMarkup(true);
    label->setText(markup);
    if (!m_readingFont.empty()) {
      label->setFontFamily(m_readingFont);
    }
    return;
  }
  // Links need their own clickable pieces, so the paragraph flows word by word.
  auto flow = ui::row({.align = FlexAlign::Center, .wrap = true, .gap = 0.0F});
  for (const auto& run : runs) {
    if (run.kind == md::Run::Kind::Text) {
      for (auto& word : words(run.markup)) {
        Label* label = nullptr;
        flow->addChild(ui::label({.out = &label, .fontSize = fontSize, .fontWeight = weight,
                                  .color = colorSpecFromRole(color), .maxLines = 1}));
        label->setUseMarkup(true);
        label->setText(word);
        if (!m_readingFont.empty()) {
          label->setFontFamily(m_readingFont);
        }
      }
      continue;
    }
    const bool missing = run.kind == md::Run::Kind::WikiLink && !m_vault->resolve(run.target);
    Button* link = nullptr;
    const auto target = run;
    flow->addChild(ui::button({.out = &link, .text = plainText(run.markup), .fontSize = fontSize,
                               .controlHeight = fontSize + 10.0F, .variant = ButtonVariant::Ghost,
                               .tooltip = run.kind == md::Run::Kind::Url ? run.target : std::string{},
                               .paddingH = 2.0F,
                               .onClick = [this, target] {
                                 DeferredCall::callLater([this, target] { openLink(target); });
                               }}));
    if (!m_readingFont.empty()) {
      link->label()->setFontFamily(m_readingFont);
    }
    link->label()->setColor(colorSpecFromRole(run.kind == md::Run::Kind::Tag ? ColorRole::Secondary
                                              : missing                     ? ColorRole::OnSurfaceVariant
                                                                            : ColorRole::Primary));
    flow->addChild(ui::label({.text = " ", .fontSize = fontSize}));
  }
  parent.addChild(std::move(flow));
}

void Window::addBlock(Flex& parent, const md::Block& block) {
  const float body = m_readingSize;
  switch (block.kind) {
  case md::Block::Kind::Heading: {
    const float sizes[] = {body * 1.6F, body * 1.4F, body * 1.22F, body * 1.1F, body, body * 0.94F};
    parent.addChild(ui::label({.text = "", .height = block.level <= 2 ? 10.0F : 4.0F}));
    addRuns(parent, block.runs, sizes[std::clamp(block.level, 1, 6) - 1], true, ColorRole::OnSurface);
    m_headings.emplace_back(block.line, parent.children().back().get()); // for the outline
    break;
  }
  case md::Block::Kind::Paragraph: addRuns(parent, block.runs, body, false, ColorRole::OnSurface); break;
  case md::Block::Kind::ListItem: {
    auto line = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm});
    if (block.level > 0) {
      line->addChild(ui::label({.text = "", .width = static_cast<float>(block.level) * 24.0F}));
    }
    if (block.task >= 0) {
      const int source = block.line;
      line->addChild(ui::checkbox({.checked = block.task == 1, .scale = 0.62F, .onChange = [this, source](bool) {
                                     DeferredCall::callLater([this, source] {
                                       auto& state = note(tab().path);
                                       state.text = md::toggleTask(state.text, source);
                                       state.dirty = true;
                                       saveNow();
                                       rebuildReader();
                                       updateStatus();
                                     });
                                   }}));
    } else {
      line->addChild(ui::label({.text = block.marker, .fontSize = body,
                                .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .width = 18.0F,
                                .textAlign = TextAlign::Center}));
    }
    auto content = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    addRuns(*content, block.runs, body, false, block.task == 1 ? ColorRole::OnSurfaceVariant : ColorRole::OnSurface);
    line->addChild(std::move(content));
    parent.addChild(std::move(line));
    break;
  }
  case md::Block::Kind::Quote: {
    auto quote = ui::row({.align = FlexAlign::Stretch, .gap = Style::spaceMd});
    quote->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Primary, 0.7F), .styleRadius = 2.0F,
                             .width = 3.0F}));
    auto content = ui::column({.align = FlexAlign::Stretch, .paddingV = 2.0F, .flexGrow = 1.0F});
    addRuns(*content, block.runs, body, false, ColorRole::OnSurfaceVariant);
    quote->addChild(std::move(content));
    parent.addChild(std::move(quote));
    break;
  }
  case md::Block::Kind::Callout: {
    const auto role = calloutColor(block.marker);
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceXs, .padding = Style::spaceMd,
                            .fill = colorSpecFromRole(role, 0.12F), .styleRadius = Style::radiusLg});
    card->addChild(ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm},
                           ui::glyph({.glyph = calloutGlyph(block.marker), .glyphSize = 18.0F,
                                      .color = colorSpecFromRole(role)}),
                           ui::label({.text = block.title, .fontSize = body, .fontWeight = FontWeight::SemiBold,
                                      .color = colorSpecFromRole(role), .maxLines = 2})));
    if (!block.runs.empty()) {
      addRuns(*card, block.runs, body, false, ColorRole::OnSurface);
    }
    parent.addChild(std::move(card));
    break;
  }
  case md::Block::Kind::Code: {
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceXs, .padding = Style::spaceMd,
                            .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh), .styleRadius = Style::radiusMd});
    if (!block.title.empty()) {
      card->addChild(ui::label({.text = block.title, .fontSize = Style::fontSizeCaption,
                                .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
    }
    Label* code = nullptr;
    card->addChild(ui::label({.out = &code, .fontSize = Style::fontSizeBody,
                              .color = colorSpecFromRole(ColorRole::OnSurface), .maxLines = 0}));
    code->setUseMarkup(true);
    code->setText("<span font_family=\"monospace\">" + md::escape(block.code) + "</span>");
    parent.addChild(std::move(card));
    break;
  }
  case md::Block::Kind::Rule:
    parent.addChild(ui::box({.fill = colorSpecFromRole(ColorRole::OnSurfaceVariant, 0.3F), .height = 1.0F}));
    break;
  case md::Block::Kind::Table: {
    auto table = ui::column({.align = FlexAlign::Stretch, .padding = Style::spaceXs,
                             .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow), .styleRadius = Style::radiusMd});
    for (std::size_t r = 0; r < block.rows.size(); ++r) {
      auto line = ui::row({.align = FlexAlign::Start, .gap = Style::spaceMd, .padding = Style::spaceXs});
      for (const auto& cell : block.rows[r]) {
        auto content = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
        addRuns(*content, cell, body * 0.94F, r == 0, ColorRole::OnSurface);
        line->addChild(std::move(content));
      }
      table->addChild(std::move(line));
      if (r == 0) {
        table->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::OnSurfaceVariant, 0.3F), .height = 1.0F}));
      }
    }
    parent.addChild(std::move(table));
    break;
  }
  case md::Block::Kind::Properties: {
    auto card = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceXs, .padding = Style::spaceMd,
                            .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow), .styleRadius = Style::radiusMd});
    for (const auto& [name, value] : block.properties) {
      card->addChild(ui::row({.align = FlexAlign::Start, .gap = Style::spaceMd},
                             ui::label({.text = name, .fontSize = Style::fontSizeCaption,
                                        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .width = 130.0F,
                                        .maxLines = 1, .ellipsize = TextEllipsize::End}),
                             ui::label({.text = value, .fontSize = Style::fontSizeCaption,
                                        .color = colorSpecFromRole(ColorRole::OnSurface), .maxLines = 4,
                                        .flexGrow = 1.0F})));
    }
    parent.addChild(std::move(card));
    break;
  }
  case md::Block::Kind::Embed: addRuns(parent, block.runs, body, false, ColorRole::OnSurface); break;
  }
}

} // namespace carnet
