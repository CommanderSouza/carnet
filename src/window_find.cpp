#include "window.h"

#include "table_view.h"

#include "core/input/key_modifiers.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <format>
#include <functional>
#include <utility>
#include <xkbcommon/xkbcommon.h>

// Find in the open note, as in Lucarne: a bar over the note, Enter and F3 step through the
// matches. The editing view matches the Markdown and selects it; the reading view matches the
// text as it reads and marks every match; a table selects the rows that hold one.

namespace carnet {
namespace {

// Selects [start, end) and scrolls to it: selectRange alone leaves the view where it is, a step of
// the caret brings it into view.
void showRange(Input& input, std::size_t start, std::size_t end) {
  auto last = end;
  while (last > start && (static_cast<unsigned char>(input.value()[--last]) & 0xC0U) == 0x80U) {
  }
  input.selectRange(start, last);
  input.moveCaretRight(true);
}

} // namespace

void Window::buildFind() {
  const auto button = [](const char* glyph, const char* tooltip, std::function<void()> click) {
    return ui::button({.glyph = glyph, .glyphSize = Style::baseGlyphSize, .controlHeight = Style::controlHeightSm,
                       .variant = ButtonVariant::Ghost, .tooltip = tooltip, .minWidth = Style::controlHeightSm,
                       .onClick = std::move(click)});
  };
  auto bar = ui::row({.out = &m_findBar, .align = FlexAlign::Center, .gap = Style::spaceXs, .visible = false});
  bar->addChild(ui::input({.out = &m_findQuery, .placeholder = "Find in note…", .fontSize = Style::fontSizeBody,
                           .controlHeight = Style::controlHeightSm, .flexGrow = 1.0F}));
  bar->addChild(ui::label({.out = &m_findCount, .fontSize = Style::fontSizeCaption, .fontFeatures = "tnum=1",
                           .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .maxLines = 1}));
  bar->addChild(ui::button({.out = &m_findCaseButton, .text = "Aa", .fontSize = Style::fontSizeBody,
                            .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                            .tooltip = "Match case", .minWidth = Style::controlHeightSm, .onClick = [this] {
                              m_findCase = !m_findCase;
                              updateFind(true);
                            }}));
  bar->addChild(button("chevron-up", "Previous match (Shift+F3)", [this] { findNext(-1); }));
  bar->addChild(button("chevron-down", "Next match (F3)", [this] { findNext(1); }));
  bar->addChild(button("x", "Close (Esc)", [this] { setFind(false); }));
  m_findQuery->setOnChange([this](const std::string&) { updateFind(true); });
  m_findQuery->setOnSubmit([this](const std::string&) { findNext(1); });
  m_root->addChild(std::move(bar));
}

void Window::setFind(bool open) {
  if (tab().path.empty() || specialTab(tab().path)) {
    return;
  }
  const bool editing = tab().mode == Mode::Edit;
  m_findOpen = open;
  m_findBar->setVisible(open);
  if (open) {
    // Selected words are what to look for.
    std::string selected;
    if (editing && !m_editor->composing()) {
      const auto start = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
      const auto end = std::max(m_editor->anchorOffset(), m_editor->cursorOffset());
      selected = m_editor->value().substr(start, end - start);
    } else if (m_reader->visible()) {
      selected = m_selection.text(m_surface.renderTarget().renderer());
    }
    if (!selected.empty() && selected.size() <= 160 && selected.find_first_of("\r\n") == std::string::npos) {
      m_findQuery->setValue(selected);
    }
    m_input.setFocus(m_findQuery->inputArea());
    m_findQuery->selectAll();
    updateFind(true);
  } else {
    m_selection.clearMatches();
    m_input.setFocus(editing ? m_editor->inputArea() : nullptr);
  }
  m_surface.requestLayout();
}

void Window::updateFind(bool select) {
  if (!m_findBar->visible()) {
    return;
  }
  if (m_findPending && m_reader->visible()) {
    m_findSelect = m_findSelect || select; // once the rebuilt view is laid out
    return;
  }
  const auto& query = m_findQuery->value();
  const auto matcher = [&](std::string_view text) { return findMatches(text, query, m_findCase); };
  const auto previous = std::exchange(m_findIndex, std::nullopt);
  m_findMatches.clear();
  m_findRows.clear();
  if (tab().mode == Mode::Edit) {
    m_findMatches = matcher(m_editor->value());
    m_findTotal = m_findMatches.size();
    if (previous && *previous < m_findTotal
        && m_findMatches[*previous] == Match{m_editor->anchorOffset(), m_editor->cursorOffset()}) {
      m_findIndex = previous;
    }
  } else if (tableFormat()) {
    m_findRows = m_table->findRows([&](std::string_view cell) { return !matcher(cell).empty(); });
    m_findTotal = m_findRows.size();
    if (previous && *previous < m_findTotal && m_findRows[*previous] == m_table->selected()) {
      m_findIndex = previous;
    }
  } else {
    auto& renderer = m_surface.renderTarget().renderer();
    // Typing more of a word stays on the match it was at.
    m_findFrom = previous ? m_selection.showMatch(renderer, *previous).first : 0.0F;
    m_findTotal = m_selection.find(renderer, matcher);
  }
  if (select && m_findTotal > 0) {
    m_findIndex.reset();
    findNext(0);
    return;
  }
  showFound();
}

void Window::findNext(int delta) {
  if (!m_findBar->visible() || m_findTotal == 0) {
    return;
  }
  const auto count = static_cast<std::ptrdiff_t>(m_findTotal);
  if (m_findIndex) {
    m_findIndex = static_cast<std::size_t>((static_cast<std::ptrdiff_t>(*m_findIndex) + delta + count) % count);
  } else {
    // From where the reader is: the caret, the selected row or the top of the page.
    std::ptrdiff_t at = 0;
    if (tab().mode == Mode::Edit) {
      const auto caret = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
      at = std::ranges::lower_bound(m_findMatches, caret, {}, &Match::first) - m_findMatches.begin();
    } else if (tableFormat()) {
      at = std::ranges::lower_bound(m_findRows, m_table->selected().value_or(0)) - m_findRows.begin();
    } else {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(m_reader, x, y);
      at = static_cast<std::ptrdiff_t>(m_selection.matchFrom(m_surface.renderTarget().renderer(), std::max(y, m_findFrom)));
    }
    m_findIndex = static_cast<std::size_t>((at + (delta < 0 ? -1 : 0) + count) % count);
  }
  if (tab().mode == Mode::Edit) {
    const auto [start, end] = m_findMatches[*m_findIndex];
    showRange(*m_editor, start, end);
  } else if (tableFormat()) {
    m_table->select(m_findRows[*m_findIndex]);
  } else {
    const auto [top, bottom] = m_selection.showMatch(m_surface.renderTarget().renderer(), *m_findIndex);
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_reader, x, y);
    if (top < y + Style::spaceMd || bottom > y + m_reader->height() - Style::spaceMd) {
      m_reader->setScrollOffset(std::max(0.0F, m_reader->scrollOffset() + top - y - m_reader->height() / 3));
    }
  }
  showFound();
}

void Window::showFound() {
  m_findCaseButton->setVariant(m_findCase ? ButtonVariant::Primary : ButtonVariant::Ghost);
  m_findCount->setText(m_findQuery->value().empty() ? std::string{}
                       : m_findIndex                ? std::format("{} / {}", *m_findIndex + 1, m_findTotal)
                                                    : std::format("{}", m_findTotal));
  m_surface.requestLayout();
}

bool Window::findKey(const KeyboardEvent& event) {
  if (!m_findBar->visible() || event.preedit || m_findQuery->composing()) {
    return false;
  }
  const auto modifiers = event.modifiers;
  if (event.sym == XKB_KEY_F3 && (modifiers == 0 || modifiers == KeyMod::Shift)) {
    findNext(modifiers == KeyMod::Shift ? -1 : 1);
    return true;
  }
  const auto* focused = m_input.focusedArea();
  if ((event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) && modifiers == KeyMod::Shift
      && focused == m_findQuery->inputArea()) {
    findNext(-1);
    return true;
  }
  // A block being edited in the reading view closes first.
  if (event.sym == XKB_KEY_Escape && modifiers == 0 && !(m_inline && focused == m_inline->input->inputArea())) {
    setFind(false);
    return true;
  }
  return false;
}

} // namespace carnet
