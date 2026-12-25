#include "window.h"

#include "table_view.h"

#include "core/deferred_call.h"
#include "core/text_clipboard.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"

#include <gio/gio.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <format>
#include <utility>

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

bool Window::selectOpenTab(const std::string& path) {
  if (path.empty()) {
    return false; // the new tab page may be open many times
  }
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    if (m_tabs[i].path == path) {
      if (i != m_selected) {
        selectTab(i);
      }
      return true;
    }
  }
  return false;
}

void Window::newTab(std::string path) {
  if (selectOpenTab(path)) {
    return;
  }
  if (!m_tabs.empty() && tab().mode == Mode::Edit && !m_shownPath.empty()) {
    tab().scroll = m_editor->documentScroll();
  }
  m_tabs.push_back({.path = std::move(path), .mode = m_noteMode});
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
                            .variant = ButtonVariant::Ghost, .tooltip = m_tabs[i].path,
                            .maxWidth = std::max(40.0F, m_tabWidth - Style::controlHeightSm - 2 * Style::spaceXs),
                            .paddingH = Style::spaceXs,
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
  if (selectOpenTab(path)) {
    return;
  }
  if (inNewTab) {
    newTab(path);
    return;
  }
  auto& current = tab();
  if (current.mode == Mode::Edit && !m_shownPath.empty()) {
    current.scroll = m_editor->documentScroll();
  }
  if (!current.path.empty()) {
    current.back.push_back(current.path);
  }
  if (current.path.empty() || specialTab(current.path)) {
    // From Cards View, the graph or the welcome page: keep the mode the user last chose.
    current.mode = m_noteMode;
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
      setMode(Mode::Edit, false); // a new note is for writing, without changing the user's choice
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
  case md::Run::Kind::Text:
  case md::Run::Kind::Image: return;
  }
}

void Window::setMode(Mode mode, bool remember) {
  if (tab().path.empty() || specialTab(tab().path)) {
    return;
  }
  if (tab().mode == Mode::Edit && !m_shownPath.empty()) {
    tab().scroll = m_editor->documentScroll();
  }
  saveNow();
  tab().mode = mode;
  if (remember) {
    m_noteMode = mode;
  }
  m_findSelect = m_findOpen; // the other view goes to the match nearest its place
  m_shownPath.clear();
  showCurrent();
  saveSettings();
}

void Window::showCurrent() {
  const auto& current = tab();
  if (m_inline && (m_inline->path != current.path || current.mode != Mode::Read)) {
    dropInlineEdit();
  }
  const bool graph = current.path == graphTab;
  const bool cards = current.path == cardsTab;
  const bool empty = current.path.empty() || graph || cards;
  m_graphLayer->setVisible(graph);
  m_cardsLayer->setVisible(cards);
  m_nav->setVisible(!graph && !cards);
  m_welcome->setVisible(current.path.empty());
  m_editorLayer->setVisible(!empty && current.mode == Mode::Edit);
  const bool table = !empty && tableFormat().has_value();
  m_reader->setVisible(!empty && current.mode == Mode::Read && !table);
  m_table->setVisible(!empty && current.mode == Mode::Read && table);
  m_modeButton->setVisible(!empty);
  m_findButton->setVisible(!empty);
  m_findBar->setVisible(m_findOpen && !empty);
  const bool finding = m_input.focusedArea() == m_findQuery->inputArea();
  if (finding && !m_findBar->visible()) {
    m_input.setFocus(nullptr);
  }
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
  m_modeButton->setGlyph(current.mode == Mode::Read ? "pencil" : table ? "table" : "book");
  m_modeButton->setTooltip(current.mode == Mode::Read ? "Edit (Ctrl+E)"
                           : table                    ? "Table view (Ctrl+E)"
                                                      : "Reading view (Ctrl+E)");
  auto& state = note(current.path);
  if (current.mode == Mode::Edit) {
    m_editor->setEnabled(true);
    if (m_shownPath != current.path) {
      m_loading = true;
      m_editor->setValue(state.text);
      m_editor->selectRange(0, 0);
      if (!m_findSelect) { // Find goes to its match instead
        m_editor->restoreDocumentScroll(current.scroll.first, current.scroll.second);
      }
      m_loading = false;
      m_shownPath = current.path;
    }
    if (!m_shade->visible() && !finding) {
      m_input.setFocus(m_editor->inputArea());
    }
    updateFind(std::exchange(m_findSelect, false));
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
    m_status->setText((""));
    m_surface.requestLayout();
    return;
  }
  m_backlinkCount = m_vault->backlinks(current.path).size();
  m_status->setText(statusText(note(current.path).text));
  m_surface.requestLayout();
}

std::string Window::statusText(const std::string& text) {
  if (const auto format = tableFormat()) {
    const auto shape = table::parse(text, *format);
    const auto rows = shape.rows.empty() ? 0 : shape.rows.size() - 1;
    return std::format("{} row{}    {} column{}", rows, rows == 1 ? "" : "s", shape.columns,
                       shape.columns == 1 ? "" : "s");
  }
  const auto [wordCount, characters] = md::counts(text);
  return std::format("{} backlink{}    {} word{}    {} character{}", m_backlinkCount, m_backlinkCount == 1 ? "" : "s",
                     wordCount, wordCount == 1 ? "" : "s", characters, characters == 1 ? "" : "s");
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
  m_status->setText(statusText(text));
  updateFind(false);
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
  }
}

void Window::newNote(std::string folder) {
  // Ask for the name first; nothing is created if the dialog is cancelled.
  openDialog(Dialog::NewNote, std::move(folder));
}

void Window::setupReaderInput() {
  // The scroll view's viewport holds the whole note, so a press anywhere on it but a link or a
  // checkbox lands here: dragging selects text (instead of dragging the page) and a right-click
  // offers to copy. The wheel and the scrollbar still scroll.
  auto* viewport = static_cast<InputArea*>(m_reader->content()->parent());
  viewport->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  viewport->setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT);
  viewport->setOnMotion([this, viewport](const InputArea::PointerData& event) {
    if (m_readerDragging) {
      // Motion events carry local coordinates only.
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(viewport, x, y);
      m_selection.drag(m_surface.renderTarget().renderer(), x + event.localX, y + event.localY);
      m_surface.requestLayout();
    }
  });
  viewport->setOnPress([this](const InputArea::PointerData& event) {
    if (event.button == BTN_LEFT) {
      m_readerDragging = event.pressed;
      if (event.pressed) {
        m_input.setFocus(nullptr); // Ctrl+C now copies the selection
        m_selection.press(m_surface.renderTarget().renderer(), event.sceneX, event.sceneY, event.time);
        m_surface.requestLayout();
      } else if (m_selection.empty()) {
        readerClicked(event.sceneY);
      }
      return;
    }
    if (!event.pressed) {
      return;
    }
    m_readerMenuBlock = -1;
    for (std::size_t i = 0; i < m_readerBlocks.size(); ++i) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(m_readerBlocks[i].node, x, y);
      if (event.sceneY >= y - 4.0F && event.sceneY <= y + m_readerBlocks[i].node->height() + 4.0F) {
        m_readerMenuBlock = static_cast<int>(i);
        break;
      }
    }
    const float x = event.sceneX;
    const float y = event.sceneY;
    DeferredCall::callLater([this, x, y] { openMenu(Menu::Reader, {}, x, y); });
  });
}

void Window::readerClicked(float sceneY) {
  // A click that selected nothing edits the block under it, as in Obsidian's Live Preview; below
  // the last block it starts a new paragraph. A block being edited goes back to its rendering.
  std::optional<std::size_t> target;
  bool below = true;
  for (std::size_t i = 0; i < m_readerBlocks.size(); ++i) {
    Node* node = m_readerBlocks[i].node;
    if (!node->visible()) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(node, x, y);
    if (sceneY >= y - 4.0F && sceneY <= y + node->height() + 4.0F) {
      target = i;
    }
    below = below && sceneY > y + node->height() + 4.0F;
  }
  if (m_inline && m_inline->input) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_inline->input, x, y);
    below = below && sceneY > y + m_inline->input->height() + 4.0F;
  }
  const auto first = target ? std::optional(m_readerBlocks[*target].first) : std::nullopt;
  DeferredCall::callLater([this, first, below] {
    std::optional<std::size_t> edited;
    std::ptrdiff_t delta = 0;
    if (m_inline) {
      edited = m_inline->fresh ? std::nullopt : std::optional(m_inline->first);
      const bool wasFresh = m_inline->fresh;
      delta = finishInlineEdit();
      if (below && wasFresh) {
        return; // a click under a new, empty paragraph just closes it
      }
    }
    if (below) {
      editNewBlock();
      return;
    }
    if (!first) {
      return;
    }
    auto line = static_cast<std::ptrdiff_t>(*first);
    if (edited && *first > *edited) {
      line += delta; // the edit above moved this block
    }
    for (std::size_t i = 0; i < m_readerBlocks.size(); ++i) {
      if (static_cast<std::ptrdiff_t>(m_readerBlocks[i].first) == line) {
        editBlock(i);
        return;
      }
    }
  });
}

void Window::rebuildReader() {
  if (const auto format = tableFormat()) {
    m_table->setText(note(tab().path).text, *format, m_readingFont, m_readingSize);
    updateFind(std::exchange(m_findSelect, false));
    m_surface.requestLayout();
    return;
  }
  // A block being edited stays in edit across a rebuild (an outside change, a ticked task).
  std::optional<std::pair<std::size_t, std::size_t>> resume;
  if (m_inline) {
    if (m_inline->path == tab().path && m_inline->input && !m_inline->fresh) {
      resume.emplace(m_inline->first, m_inline->input->cursorOffset());
    }
    dropInlineEdit();
  }
  const bool sameNote = m_readerPath == tab().path;
  m_readerScroll = sameNote ? m_reader->scrollOffset() : 0.0F;
  m_readerPath = tab().path;
  auto& content = *m_reader->content();
  while (!content.children().empty()) {
    content.removeChild(content.children().back().get());
  }
  m_headings.clear();
  m_readerBlocks.clear();
  m_readerImages.clear();
  m_selection.reset(); // the labels go with the old view
  const auto& text = note(tab().path).text;
  // Each block's Markdown runs from its first line to the line before the next block.
  std::vector<std::string_view> lines;
  for (std::size_t start = 0; start <= text.size();) {
    const auto end = std::min(text.find('\n', start), text.size());
    lines.push_back(std::string_view(text).substr(start, end - start));
    start = end + 1;
  }
  const auto blocks = md::parse(text, colors());
  const auto rangeOf = [&](std::size_t index) {
    const auto first = static_cast<std::size_t>(std::max(blocks[index].line, 0));
    auto last = index + 1 < blocks.size() ? static_cast<std::size_t>(blocks[index + 1].line) : lines.size();
    while (last > first + 1 && (last - 1 >= lines.size() || lines[last - 1].find_first_not_of(" \t\r") == std::string_view::npos)) {
      --last;
    }
    return std::pair{first, std::min(last, lines.size())};
  };
  const auto blockOf = [&](Node* node, std::size_t index) {
    const auto [first, last] = rangeOf(index);
    std::string out;
    for (auto i = first; i < last; ++i) {
      out += std::string(lines[i]) + "\n";
    }
    return ReaderBlock{node, std::move(out), first, last};
  };
  // No title at the top: the note's name is already on its tab, and edit mode shows none either.
  if (blocks.empty()) {
    content.addChild(ui::label({.text = "This note is empty.", .fontSize = m_readingSize,
                                .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
  }
  // Consecutive list items share a tight group, so lists read as one block, like Obsidian's.
  Flex* list = nullptr;
  for (std::size_t index = 0; index < blocks.size(); ++index) {
    const auto& block = blocks[index];
    if (block.kind != md::Block::Kind::ListItem) {
      list = nullptr;
      addBlock(content, block);
      if (!content.children().empty()) {
        m_readerBlocks.push_back(blockOf(content.children().back().get(), index));
      }
      continue;
    }
    if (!list) {
      // Room between items, so each one reads as its own.
      auto group = ui::column({.align = FlexAlign::Stretch, .gap = std::round(m_readingSize * 0.6F)});
      list = group.get();
      content.addChild(std::move(group));
    }
    addBlock(*list, block);
    m_readerBlocks.push_back(blockOf(list->children().back().get(), index));
  }
  m_selection.collect(content);
  m_findPending = m_findBar->visible();
  m_surface.requestLayout();
  if (resume) {
    for (std::size_t i = 0; i < m_readerBlocks.size(); ++i) {
      if (m_readerBlocks[i].first == resume->first) {
        editBlock(i, resume->second);
        break;
      }
    }
  }
}

bool Window::readerFocused() {
  return m_reader->visible() && !m_input.focusedArea();
}

std::optional<table::Format> Window::tableFormat() {
  return specialTab(tab().path) ? std::nullopt : table::formatFor(tab().path);
}

bool Window::tableFocused() {
  return m_table->visible() && !m_input.focusedArea();
}

bool Window::copySelection() {
  auto* clipboard = Input::textClipboard();
  auto text = m_selection.text(m_surface.renderTarget().renderer());
  if (!clipboard || text.empty()) {
    return false;
  }
  clipboard->setClipboardText(std::move(text));
  return true;
}

void Window::addRuns(Flex& parent, const std::vector<md::Run>& runs, float fontSize, bool bold, ColorRole color) {
  if (std::ranges::any_of(runs, [](const md::Run& run) { return run.kind == md::Run::Kind::Image; })) {
    // Pictures sit on lines of their own between the text around them.
    std::vector<md::Run> text;
    const auto flushText = [&] {
      if (std::ranges::any_of(text, [](const md::Run& run) {
            return run.kind != md::Run::Kind::Text || plainText(run.markup).find_first_not_of(" \t\n") != std::string::npos;
          })) {
        addRuns(parent, text, fontSize, bold, color);
      }
      text.clear();
    };
    for (const auto& run : runs) {
      if (run.kind == md::Run::Kind::Image) {
        flushText();
        addImage(parent, run);
      } else {
        text.push_back(run);
      }
    }
    flushText();
    return;
  }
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
    // The marker sits beside the item's first line, not the middle of a long item.
    const bool links = std::ranges::any_of(block.runs, [](const md::Run& run) { return run.kind != md::Run::Kind::Text; });
    const float firstLine = links ? body + 10.0F : std::round(body * 1.32F);
    auto line = ui::row({.align = FlexAlign::Start, .gap = Style::spaceSm});
    if (block.level > 0) {
      line->addChild(ui::label({.text = "", .width = static_cast<float>(block.level) * 24.0F}));
    }
    auto mark = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = 20.0F,
                            .height = firstLine});
    if (block.task >= 0) {
      const int source = block.line;
      mark->addChild(ui::checkbox({.checked = block.task == 1, .scale = 0.62F, .onChange = [this, source](bool) {
                                     DeferredCall::callLater([this, source] {
                                       auto& state = note(tab().path);
                                       state.text = md::toggleTask(state.text, source);
                                       state.dirty = true;
                                       saveNow();
                                       rebuildReader();
                                       updateStatus();
                                     });
                                   }}));
    } else if (block.marker == "•") {
      // A clear dot in the accent colour; nested items get a ring.
      const float size = std::round(body * 0.5F);
      auto dot = ui::box({.fill = block.level % 2 == 0 ? colorSpecFromRole(ColorRole::Primary, 0.9F) : clearColorSpec(),
                          .styleRadius = size / 2, .width = size, .height = size});
      if (block.level % 2 == 1) {
        dot->setBorder(colorSpecFromRole(ColorRole::Primary, 0.9F), 1.5F);
      }
      mark->addChild(std::move(dot));
    } else {
      mark->addChild(ui::label({.text = block.marker, .fontSize = body, .fontWeight = FontWeight::SemiBold,
                                .color = colorSpecFromRole(ColorRole::Primary, 0.9F)}));
    }
    line->addChild(std::move(mark));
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
      m_selection.setRowJoin(line.get(), "\t"); // cells copy as tab-separated values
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
      auto* row = card->addChild(ui::row({.align = FlexAlign::Start, .gap = Style::spaceMd},
                             ui::label({.text = name, .fontSize = Style::fontSizeCaption,
                                        .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .width = 130.0F,
                                        .maxLines = 1, .ellipsize = TextEllipsize::End}),
                             ui::label({.text = value, .fontSize = Style::fontSizeCaption,
                                        .color = colorSpecFromRole(ColorRole::OnSurface), .maxLines = 4,
                                        .flexGrow = 1.0F})));
      m_selection.setRowJoin(row, ": "); // a property copies as it is written
    }
    parent.addChild(std::move(card));
    break;
  }
  case md::Block::Kind::Embed: addRuns(parent, block.runs, body, false, ColorRole::OnSurface); break;
  }
}

} // namespace carnet
