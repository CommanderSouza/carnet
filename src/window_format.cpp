#include "window.h"

#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/input.h"

#include <algorithm>
#include <format>
#include <xkbcommon/xkbcommon.h>

namespace carnet {
namespace {

enum EditorMenu {
  AddLink = 1,
  AddExternalLink,
  FormatMenu = 10,
  ParagraphMenu,
  InsertMenu,
  Cut = 20,
  Copy,
  Paste,
  PastePlain,
  SelectAll,
  Bold = 101,
  Italic,
  Strike,
  Highlight,
  Code,
  Math,
  Comment,
  ClearFormatting,
  Bullet = 201,
  Numbered,
  Task,
  Heading1 = 211, // ... Heading6 = 216
  Body = 217,
  Quote,
  Footnote = 301,
  Table,
  Callout,
  Rule,
  CodeBlock,
  MathBlock,
  InsertPicture,
};

// The Markdown prefix a line starts with: heading, list, task or quote marker.
std::size_t prefixLength(std::string_view line) {
  std::size_t i = 0;
  while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
    ++i;
  }
  const auto rest = line.substr(i);
  if (rest.starts_with('#')) {
    std::size_t hashes = 0;
    while (hashes < rest.size() && rest[hashes] == '#') {
      ++hashes;
    }
    if (hashes <= 6 && hashes < rest.size() && rest[hashes] == ' ') {
      return i + hashes + 1;
    }
  }
  for (const char* marker : {"- [ ] ", "- [x] ", "- [X] ", "- ", "* ", "+ ", "> "}) {
    if (rest.starts_with(marker)) {
      return i + std::string_view(marker).size();
    }
  }
  std::size_t digits = 0;
  while (digits < rest.size() && std::isdigit(static_cast<unsigned char>(rest[digits]))) {
    ++digits;
  }
  if (digits > 0 && digits + 1 < rest.size() && (rest[digits] == '.' || rest[digits] == ')') && rest[digits + 1] == ' ') {
    return i + digits + 2;
  }
  return i;
}

int lineKind(std::string_view line) {
  const auto t = line.substr(line.find_first_not_of(" \t") == std::string_view::npos ? line.size()
                                                                                       : line.find_first_not_of(" \t"));
  if (t.starts_with('#')) {
    const auto hashes = t.find_first_not_of('#');
    if (hashes != std::string_view::npos && hashes <= 6 && t[hashes] == ' ') {
      return Heading1 + static_cast<int>(hashes) - 1;
    }
  }
  if (t.starts_with("- [")) return Task;
  if (t.starts_with("- ") || t.starts_with("* ") || t.starts_with("+ ")) return Bullet;
  if (t.starts_with("> ")) return Quote;
  if (!t.empty() && std::isdigit(static_cast<unsigned char>(t[0]))) return Numbered;
  return Body;
}

} // namespace

void Window::openEditorMenu(float x, float y) {
  const bool selection = m_editor->anchorOffset() != m_editor->cursorOffset();
  m_menu->setEntries({
      {.id = AddLink, .label = "Add link", .glyph = "link"},
      {.id = AddExternalLink, .label = "Add external link", .glyph = "external-link"},
      {.label = "", .separator = true},
      {.id = FormatMenu, .label = "Format", .hasSubmenu = true, .glyph = "bold"},
      {.id = ParagraphMenu, .label = "Paragraph", .hasSubmenu = true, .glyph = "heading"},
      {.id = InsertMenu, .label = "Insert", .hasSubmenu = true, .glyph = "plus"},
      {.label = "", .separator = true},
      {.id = Cut, .label = "Cut", .enabled = selection, .glyph = "cut", .shortcut = "Ctrl+X"},
      {.id = Copy, .label = "Copy", .enabled = selection, .glyph = "copy", .shortcut = "Ctrl+C"},
      {.id = Paste, .label = "Paste", .glyph = "clipboard", .shortcut = "Ctrl+V"},
      {.id = PastePlain, .label = "Paste as plain text", .glyph = "clipboard-text", .shortcut = "Ctrl+Shift+V"},
      {.id = SelectAll, .label = "Select all", .glyph = "select-all", .shortcut = "Ctrl+A"},
  });
  m_menu->setOnActivate([this](const ContextMenuControlEntry& entry) {
    const int id = entry.id;
    closeMenu();
    DeferredCall::callLater([this, id] { format(id); });
  });
  m_menu->setOnSubmenuOpen([this](const ContextMenuControlEntry& entry, float rowY) { openSubmenu(entry.id, rowY); });
  m_menu->setHighlightedIndex(0);
  m_menuKind = Menu::Editor;
  m_menuPath.clear();
  m_menuX = x;
  m_menuY = y;
  m_subFrame->setVisible(false);
  m_menuDismiss->setVisible(true);
  m_menuFrame->setVisible(true);
  fadeIn(*m_menuFrame);
  m_surface.requestLayout();
}

void Window::openSubmenu(int id, float rowY) {
  std::vector<ContextMenuControlEntry> entries;
  if (id == FormatMenu) {
    entries = {
        {.id = Bold, .label = "Bold", .glyph = "bold", .shortcut = "**"},
        {.id = Italic, .label = "Italic", .glyph = "italic", .shortcut = "*"},
        {.id = Strike, .label = "Strikethrough", .glyph = "strikethrough", .shortcut = "~~"},
        {.id = Highlight, .label = "Highlight", .glyph = "highlight", .shortcut = "=="},
        {.label = "", .separator = true},
        {.id = Code, .label = "Code", .glyph = "code", .shortcut = "`"},
        {.id = Math, .label = "Math", .glyph = "math", .shortcut = "$"},
        {.id = Comment, .label = "Comment", .glyph = "message", .shortcut = "%%"},
        {.label = "", .separator = true},
        {.id = ClearFormatting, .label = "Clear formatting", .glyph = "clear-formatting"},
    };
  } else if (id == ParagraphMenu) {
    // The kind of the line under the caret gets the check, as in Obsidian.
    const auto& text = m_editor->value();
    const auto caret = std::min(m_editor->cursorOffset(), text.size());
    const auto start = caret == 0 ? 0 : text.rfind('\n', caret - 1) + 1;
    const int kind = lineKind(std::string_view(text).substr(start, text.find('\n', start) - start));
    entries = {
        {.id = Bullet, .label = "Bullet list", .radio = true, .toggleState = kind == Bullet ? 1 : 0, .glyph = "list"},
        {.id = Numbered, .label = "Numbered list", .radio = true, .toggleState = kind == Numbered ? 1 : 0, .glyph = "list-numbers"},
        {.id = Task, .label = "Task list", .radio = true, .toggleState = kind == Task ? 1 : 0, .glyph = "list-check"},
        {.label = "", .separator = true},
    };
    for (int level = 1; level <= 6; ++level) {
      entries.push_back({.id = Heading1 + level - 1, .label = std::format("Heading {}", level), .radio = true,
                         .toggleState = kind == Heading1 + level - 1 ? 1 : 0, .glyph = std::format("h-{}", level)});
    }
    entries.push_back({.id = Body, .label = "Body", .radio = true, .toggleState = kind == Body ? 1 : 0, .glyph = "align-left"});
    entries.push_back({.label = "", .separator = true});
    entries.push_back({.id = Quote, .label = "Quote", .radio = true, .toggleState = kind == Quote ? 1 : 0, .glyph = "blockquote"});
  } else if (id == InsertMenu) {
    entries = {
        {.id = InsertPicture, .label = "Picture…", .glyph = "photo"},
        {.id = Footnote, .label = "Footnote", .glyph = "note"},
        {.id = Table, .label = "Table", .glyph = "table"},
        {.id = Callout, .label = "Callout", .glyph = "info-circle"},
        {.id = Rule, .label = "Horizontal rule", .glyph = "separator-horizontal"},
        {.label = "", .separator = true},
        {.id = CodeBlock, .label = "Code block", .glyph = "code"},
        {.id = MathBlock, .label = "Math block", .glyph = "square-root-2"},
    };
  } else {
    return;
  }
  m_subMenu->setEntries(std::move(entries));
  m_subMenu->setHighlightedIndex(0);
  m_subMenu->setOnActivate([this](const ContextMenuControlEntry& entry) {
    const int chosen = entry.id;
    closeMenu();
    DeferredCall::callLater([this, chosen] { format(chosen); });
  });
  m_subRowY = rowY;
  m_subFrame->setVisible(true);
  fadeIn(*m_subFrame);
  m_surface.requestLayout();
}

void Window::editorKey(std::uint32_t sym) {
  m_input.setFocus(m_editor->inputArea());
  m_input.keyEvent(sym, 0, KeyMod::Ctrl, true, false);
  m_input.keyEvent(sym, 0, KeyMod::Ctrl, false, false);
}

void Window::wrapSelection(std::string_view open, std::string_view close) {
  const auto& text = m_editor->value();
  const auto start = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto end = std::max(m_editor->anchorOffset(), m_editor->cursorOffset());
  // Already wrapped: unwrap, so the same command toggles.
  if (start >= open.size() && end + close.size() <= text.size()
      && std::string_view(text).substr(start - open.size(), open.size()) == open
      && std::string_view(text).substr(end, close.size()) == close && start != end) {
    const std::string inner = text.substr(start, end - start);
    m_editor->replaceRange(start - open.size(), end + close.size(), inner);
    m_editor->selectRange(start - open.size(), start - open.size() + inner.size());
    return;
  }
  const std::string inner = text.substr(start, end - start);
  m_editor->replaceRange(start, end, std::string(open) + inner + std::string(close));
  m_editor->selectRange(start + open.size(), start + open.size() + inner.size());
}

void Window::setLinePrefix(int kind) {
  const auto& text = m_editor->value();
  const auto selStart = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto selEnd = std::max(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto start = selStart == 0 ? 0 : text.rfind('\n', selStart - 1) + 1;
  auto end = text.find('\n', selEnd);
  end = end == std::string::npos ? text.size() : end;
  std::string out;
  int number = 1;
  for (std::size_t at = start; at <= end;) {
    auto next = text.find('\n', at);
    next = next == std::string::npos || next > end ? end : next;
    const auto line = std::string_view(text).substr(at, next - at);
    const auto indent = line.substr(0, line.find_first_not_of(" \t") == std::string_view::npos
                                           ? 0 : line.find_first_not_of(" \t"));
    const auto body = line.substr(prefixLength(line));
    std::string prefix;
    if (kind == Bullet) prefix = "- ";
    else if (kind == Numbered) prefix = std::format("{}. ", number++);
    else if (kind == Task) prefix = "- [ ] ";
    else if (kind == Quote) prefix = "> ";
    else if (kind >= Heading1 && kind < Heading1 + 6) prefix = std::string(static_cast<std::size_t>(kind - Heading1 + 1), '#') + " ";
    out += std::string(kind >= Heading1 && kind <= Body ? std::string_view{} : indent) + prefix + std::string(body);
    if (next >= end) {
      break;
    }
    out += '\n';
    at = next + 1;
  }
  m_editor->replaceRange(start, end, out);
  m_editor->selectRange(start + out.size(), start + out.size());
}

void Window::insertSnippet(std::string_view before, std::string_view after) {
  const auto start = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto end = std::max(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto& text = m_editor->value();
  const std::string selected = text.substr(start, end - start);
  m_editor->replaceRange(start, end, std::string(before) + selected + std::string(after));
  const auto caret = start + before.size() + selected.size();
  m_editor->selectRange(caret, caret);
}

void Window::format(int id) {
  if (tab().path.empty() || specialTab(tab().path) || tab().mode != Mode::Edit) {
    return;
  }
  m_input.setFocus(m_editor->inputArea());
  const auto& text = m_editor->value();
  const auto start = std::min(m_editor->anchorOffset(), m_editor->cursorOffset());
  const auto end = std::max(m_editor->anchorOffset(), m_editor->cursorOffset());
  // Block snippets start on a line of their own.
  const std::string lineBreak = start > 0 && text[start - 1] != '\n' ? "\n" : "";
  switch (id) {
  case AddLink: wrapSelection("[[", "]]"); break;
  case AddExternalLink:
    insertSnippet("[", "]()");
    if (start != end) {
      m_editor->selectRange(end + 3, end + 3); // between the parentheses, for the address
    }
    break;
  case Bold: wrapSelection("**", "**"); break;
  case Italic: wrapSelection("*", "*"); break;
  case Strike: wrapSelection("~~", "~~"); break;
  case Highlight: wrapSelection("==", "=="); break;
  case Code: wrapSelection("`", "`"); break;
  case Math: wrapSelection("$", "$"); break;
  case Comment: wrapSelection("%%", "%%"); break;
  case ClearFormatting: {
    std::string inner = text.substr(start, end - start);
    for (const char* marker : {"**", "~~", "==", "%%", "`", "$", "*"}) {
      for (std::size_t at; (at = inner.find(marker)) != std::string::npos;) {
        inner.erase(at, std::string_view(marker).size());
      }
    }
    m_editor->replaceRange(start, end, inner);
    m_editor->selectRange(start, start + inner.size());
    break;
  }
  case Bullet:
  case Numbered:
  case Task:
  case Body:
  case Quote: setLinePrefix(id); break;
  case Footnote: {
    int number = 1;
    while (text.find(std::format("[^{}]", number)) != std::string::npos) {
      ++number;
    }
    const auto mark = std::format("[^{}]", number);
    m_editor->replaceRange(end, end, mark);
    const auto& updated = m_editor->value();
    const std::string tail = std::string(updated.ends_with('\n') ? "" : "\n") + "\n" + mark + ": ";
    m_editor->replaceRange(updated.size(), updated.size(), tail);
    const auto caret = m_editor->value().size();
    m_editor->selectRange(caret, caret);
    break;
  }
  case Table: insertSnippet(lineBreak + "| Column 1 | Column 2 |\n| --- | --- |\n| ", " |  |\n"); break;
  case Callout: insertSnippet(lineBreak + "> [!note]\n> ", "\n"); break;
  case Rule: insertSnippet(lineBreak + "\n---\n"); break;
  case CodeBlock: insertSnippet(lineBreak + "```\n", "\n```\n"); break;
  case MathBlock: insertSnippet(lineBreak + "$$\n", "\n$$\n"); break;
  case InsertPicture: chooseImage(); break;
  case Cut: editorKey(XKB_KEY_x); break;
  case Copy: editorKey(XKB_KEY_c); break;
  case Paste:
    if (!pastePicture()) {
      editorKey(XKB_KEY_v);
    }
    break;
  case PastePlain: editorKey(XKB_KEY_v); break; // the editor itself pastes plain text only
  case SelectAll: m_editor->selectAll(); break;
  default:
    if (id >= Heading1 && id < Heading1 + 6) {
      setLinePrefix(id);
    }
    break;
  }
  m_surface.requestLayout();
}

} // namespace carnet
