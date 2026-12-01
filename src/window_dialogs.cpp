#include "window.h"

#include "core/deferred_call.h"
#include "ui/builders.h"
#include "ui/controls/input.h"

#include <pango/pangocairo.h>

#include <algorithm>
#include <format>
#include <linux/input-event-codes.h>

namespace carnet {
namespace {

constexpr std::size_t maxRows = 60; // the list scrolls, so it may hold more than fit

// Installed font families, sorted, read once from Pango.
const std::vector<std::string>& fontFamilies() {
  static const std::vector<std::string> families = [] {
    std::vector<std::string> out;
    PangoFontFamily** list = nullptr;
    int count = 0;
    pango_font_map_list_families(pango_cairo_font_map_get_default(), &list, &count);
    for (int i = 0; i < count; ++i) {
      out.emplace_back(pango_font_family_get_name(list[i]));
    }
    g_free(list);
    std::ranges::sort(out, [](const std::string& a, const std::string& b) {
      return g_ascii_strcasecmp(a.c_str(), b.c_str()) < 0;
    });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
  }();
  return families;
}

std::string lowered(std::string_view text) {
  std::string out(text);
  std::ranges::transform(out, out.begin(), [](unsigned char c) { return std::tolower(c); });
  return out;
}

} // namespace

void Window::buildDialogs() {
  auto shade = ui::box({.out = &m_shade, .fill = colorSpecFromRole(ColorRole::Scrim, 0.45F), .visible = false});
  shade->setZIndex(20);
  shade->addChild(ui::inputArea({.acceptedButtons = InputArea::buttonMask(BTN_LEFT),
                                 .onPress = [this](const InputArea::PointerData& event) {
                                   if (event.pressed) {
                                     closeDialog();
                                   }
                                 }}));
  shade->addChild(ui::column(
      {.out = &m_dialog, .align = FlexAlign::Stretch, .gap = Style::spaceMd, .padding = Style::spaceLg,
       .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh), .styleRadius = Style::radiusLg},
      ui::label({.out = &m_dialogTitle, .fontSize = Style::fontSizeTitle, .fontWeight = FontWeight::SemiBold,
                 .color = colorSpecFromRole(ColorRole::OnSurface), .maxLines = 2}),
      ui::label({.out = &m_dialogText, .fontSize = Style::fontSizeBody,
                 .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .maxLines = 0}),
      ui::input({.out = &m_dialogInput, .fontSize = Style::fontSizeBody, .controlHeight = Style::controlHeight}),
      ui::column({.out = &m_dialogList, .align = FlexAlign::Stretch, .gap = 1.0F}),
      ui::row({.out = &m_dialogActions, .align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Style::spaceSm},
              ui::button({.text = "Cancel", .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                          .tooltip = "Esc", .onClick = [this] { closeDialog(); }}),
              ui::button({.out = &m_dialogConfirm, .text = "Rename", .controlHeight = Style::controlHeightSm,
                          .variant = ButtonVariant::Primary, .onClick = [this] { confirmDialog(); }}))));
  m_dialogInput->setOnChange([this](const std::string&) { filterDialog(); });
  m_root->addChild(std::move(shade));
}

std::vector<Window::Command> Window::commands() {
  return {
      {"New note", "file-plus", "Ctrl+N", [this] { newNote(); }},
      {"Open quick switcher", "files", "Ctrl+O", [this] { DeferredCall::callLater([this] { openDialog(Dialog::Switcher); }); }},
      {"Open today's daily note", "calendar", "", [this] { openDaily(); }},
      {"Open graph view", "affiliate", "", [this] { openGraph(); }},
      {"Open Cards View", "layout-grid", "", [this] { openCards(); }},
      {"Toggle right sidebar", "layout-sidebar-right", "", [this] { setRightBar(!m_rightOpen); }},
      {"Show backlinks", "arrow-right-to-arc", "", [this] { setRightPanel(RightPanel::Backlinks); }},
      {"Show outgoing links", "arrow-right-from-arc", "", [this] { setRightPanel(RightPanel::Outgoing); }},
      {"Show tags", "tag", "", [this] { setRightPanel(RightPanel::Tags); }},
      {"Show all properties", "list-details", "", [this] { setRightPanel(RightPanel::Properties); }},
      {"Show outline", "list", "", [this] { setRightPanel(RightPanel::Outline); }},
      {"Toggle reading view", "book", "Ctrl+E", [this] { setMode(tab().mode == Mode::Edit ? Mode::Read : Mode::Edit); }},
      {"Search in all notes", "search", "Ctrl+Shift+F", [this] { setSidebar(true); setPanel(Panel::Search); }},
      {"Show bookmarks", "bookmark", "", [this] { setSidebar(true); setPanel(Panel::Bookmarks); }},
      {"Show files", "folder", "", [this] { setSidebar(true); setPanel(Panel::Files); }},
      {"Toggle sidebar", "layout-sidebar", "", [this] { setSidebar(!m_sidebarOpen); }},
      {"Bookmark current note", "bookmark", "", [this] {
         if (!tab().path.empty()) {
           m_vault->setBookmarked(tab().path, !m_vault->bookmarked(tab().path));
           refreshBookmarks();
         }
       }},
      {"Rename current note", "pencil", "", [this] {
         if (!tab().path.empty()) {
           DeferredCall::callLater([this] { openDialog(Dialog::Rename, tab().path); });
         }
       }},
      {"Move current note to trash", "trash", "", [this] {
         if (!tab().path.empty()) {
           DeferredCall::callLater([this] { openDialog(Dialog::Delete, tab().path); });
         }
       }},
      {"New folder", "folder-plus", "", [this] { DeferredCall::callLater([this] { openDialog(Dialog::NewFolder); }); }},
      {"New tab", "plus", "Ctrl+T", [this] { newTab(); }},
      {"Close tab", "x", "Ctrl+W", [this] { closeTab(m_selected); }},
      {"Go back", "arrow-left", "Alt+←", [this] { goBack(false); }},
      {"Go forward", "arrow-right", "Alt+→", [this] { goBack(true); }},
      {"Open another vault…", "folder-open", "", [this] { chooseVault(); }},
      {"Toggle fullscreen", "maximize", "F11", [this] { m_surface.toggleFullscreen(); }},
      {"Settings", "settings", "", [this] { DeferredCall::callLater([this] { openDialog(Dialog::Settings); }); }},
      {"Keyboard shortcuts", "keyboard", "F1", [this] { DeferredCall::callLater([this] { openDialog(Dialog::Shortcuts); }); }},
  };
}

void Window::openDialog(Dialog dialog, std::string path) {
  if (!m_vault) {
    return;
  }
  closeMenu();
  saveNow();
  m_dialogKind = dialog;
  m_dialogPath = std::move(path);
  const bool picker = dialog == Dialog::Switcher || dialog == Dialog::Commands || dialog == Dialog::FontPicker;
  const bool question = dialog == Dialog::NewNote || dialog == Dialog::Rename || dialog == Dialog::NewFolder
                        || dialog == Dialog::Delete;
  m_dialogTitle->setVisible(!picker);
  m_dialogText->setVisible(dialog == Dialog::Delete);
  m_dialogInput->setVisible(dialog != Dialog::Delete && dialog != Dialog::Shortcuts && dialog != Dialog::Settings);
  m_dialogList->setVisible(picker || dialog == Dialog::Shortcuts || dialog == Dialog::Settings);
  m_dialogActions->setVisible(question);
  m_dialogInput->setValue("");
  switch (dialog) {
  case Dialog::Switcher: m_dialogInput->setPlaceholder("Find or create a note…"); break;
  case Dialog::Commands: m_dialogInput->setPlaceholder("Type a command…"); break;
  case Dialog::NewNote:
    m_dialogTitle->setText(m_dialogPath.empty() ? "New note" : std::format("New note in {}", m_dialogPath));
    m_dialogConfirm->setText("Create");
    m_dialogConfirm->setVariant(ButtonVariant::Primary);
    m_dialogInput->setPlaceholder("Untitled");
    break;
  case Dialog::Rename:
    m_dialogTitle->setText("Rename");
    m_dialogConfirm->setText("Rename");
    m_dialogConfirm->setVariant(ButtonVariant::Primary);
    m_dialogInput->setPlaceholder("Name");
    m_dialogInput->setValue(m_dialogPath.ends_with(".md") ? noteName(m_dialogPath)
                                                          : std::string(vaultName(m_dialogPath)));
    m_dialogInput->selectAll();
    break;
  case Dialog::NewFolder:
    m_dialogTitle->setText(m_dialogPath.empty() ? "New folder" : std::format("New folder in {}", m_dialogPath));
    m_dialogConfirm->setText("Create");
    m_dialogConfirm->setVariant(ButtonVariant::Primary);
    m_dialogInput->setPlaceholder("Folder name");
    break;
  case Dialog::Delete:
    m_dialogTitle->setText(std::format("Move “{}” to the trash?", noteName(m_dialogPath)));
    m_dialogText->setText("It goes to the vault's .trash folder, the same one Obsidian uses, so it can be restored "
                          "from there.");
    m_dialogConfirm->setText("Move to Trash");
    m_dialogConfirm->setVariant(ButtonVariant::Destructive);
    break;
  case Dialog::Shortcuts: m_dialogTitle->setText("Keyboard Shortcuts"); break;
  case Dialog::Settings: m_dialogTitle->setText("Settings"); break;
  case Dialog::FontPicker:
    m_dialogInput->setPlaceholder(m_pickingEditorFont ? "Font for editing…" : "Font for reading…");
    break;
  case Dialog::None: return;
  }
  if (!m_shade->visible()) {
    fadeIn(*m_shade);
  }
  m_shade->setVisible(true);
  if (m_dialogInput->visible()) {
    m_input.setFocus(m_dialogInput->inputArea());
  } else {
    m_input.setFocus(nullptr);
  }
  filterDialog();
}

void Window::closeDialog() {
  if (m_dialogKind == Dialog::Settings) {
    storePassword(); // address, user and password typed in Settings
    m_syncStatusLabel = nullptr;
  }
  m_dialogKind = Dialog::None;
  m_shade->setVisible(false);
  m_choices.clear();
  m_choiceButtons.clear();
  if (!tab().path.empty() && tab().mode == Mode::Edit) {
    m_input.setFocus(m_editor->inputArea());
  } else {
    m_input.setFocus(nullptr);
  }
  m_surface.requestLayout();
}

void Window::filterDialog() {
  while (!m_dialogList->children().empty()) {
    m_dialogList->removeChild(m_dialogList->children().back().get());
  }
  m_choices.clear();
  m_choiceButtons.clear();
  m_choiceRows.clear();
  m_syncStatusLabel = nullptr; // rebuilt below if Settings shows again
  m_highlight = 0;
  m_rowOffset = 0;
  const auto query = m_dialogInput->value();
  const auto addRow = [this](std::string text, std::string detail, const char* glyph, std::function<void()> run) {
    const auto index = m_choices.size();
    Button* button = nullptr;
    auto line = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm},
                        ui::button({.out = &button, .text = std::move(text),
                                    .glyph = glyph ? std::optional<std::string>(glyph) : std::nullopt,
                                    .fontSize = Style::fontSizeBody, .glyphSize = Style::baseGlyphSize,
                                    .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                    .flexGrow = 1.0F, .onClick = [this, index] { activate(index); }}),
                        ui::label({.text = std::move(detail), .fontSize = Style::fontSizeCaption,
                                   .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .maxLines = 1,
                                   .ellipsize = TextEllipsize::Start}));
    button->setContentAlign(ButtonContentAlign::Start);
    styleRow(*button, false);
    m_choiceRows.push_back(line.get());
    m_dialogList->addChild(std::move(line));
    m_choices.push_back(std::move(run));
    m_choiceButtons.push_back(button);
  };
  switch (m_dialogKind) {
  case Dialog::Switcher: {
    for (const auto& path : m_vault->match(query, maxRows)) {
      const auto slash = path.rfind('/');
      addRow(noteName(path), slash == std::string::npos ? std::string{} : path.substr(0, slash),
             path.ends_with(".md") ? "file-text" : "file", [this, path] {
               closeDialog();
               if (path.ends_with(".md")) {
                 open(path);
               }
             });
    }
    // Enter on a name that does not exist creates the note, as in Obsidian.
    if (!query.empty() && !m_vault->resolve(query)) {
      addRow(std::format("Create “{}”", query), "Enter", "file-plus", [this, query] {
        closeDialog();
        try {
          const auto path = m_vault->createNote("", query);
          m_vault->scan();
          m_fingerprint = m_vault->fingerprint();
          refreshTree();
          open(path);
          setMode(Mode::Edit);
        } catch (const std::exception& error) {
          showNotice(error.what(), true);
        }
      });
    }
    break;
  }
  case Dialog::Commands: {
    const auto needle = lowered(query);
    for (auto& command : commands()) {
      if ((needle.empty() || lowered(command.label).find(needle) != std::string::npos)) {
        auto run = std::move(command.run);
        addRow(command.label, command.shortcut, nullptr, [this, run] {
          closeDialog();
          run();
        });
      }
    }
    break;
  }
  case Dialog::FontPicker: {
    const auto needle = lowered(query);
    addRow("System font", "", nullptr, [this] {
      (m_pickingEditorFont ? m_editorFont : m_readingFont).clear();
      saveSettings();
      applyFonts();
      DeferredCall::callLater([this] { openDialog(Dialog::Settings); });
    });
    for (const auto& family : fontFamilies()) {
      if (m_choices.size() > 300) {
        break;
      }
      if (needle.empty() || lowered(family).find(needle) != std::string::npos) {
        addRow(family, "", nullptr, [this, family] {
          (m_pickingEditorFont ? m_editorFont : m_readingFont) = family;
          saveSettings();
          applyFonts();
          DeferredCall::callLater([this] { openDialog(Dialog::Settings); });
        });
        // Each family shows in its own face.
        m_choiceButtons.back()->label()->setFontFamily(family);
      }
    }
    break;
  }
  case Dialog::Settings: {
    const auto section = [this](const char* text) {
      m_dialogList->addChild(ui::label({.text = text, .fontSize = Style::fontSizeCaption,
                                        .fontWeight = FontWeight::SemiBold,
                                        .color = colorSpecFromRole(ColorRole::Primary)}));
    };
    const auto line = [this](const char* text, std::unique_ptr<Node> control) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd, .paddingV = 2.0F},
                         ui::label({.text = text, .fontSize = Style::fontSizeBody,
                                    .color = colorSpecFromRole(ColorRole::OnSurface), .flexGrow = 1.0F}));
      row->addChild(std::move(control));
      m_dialogList->addChild(std::move(row));
    };
    const auto fontButton = [this](bool editor) {
      const auto& family = editor ? m_editorFont : m_readingFont;
      auto button = ui::button({.text = family.empty() ? std::string("System font") : family,
                                .glyph = "chevron-right", .fontSize = Style::fontSizeBody,
                                .glyphSize = Style::baseGlyphSize, .controlHeight = Style::controlHeightSm,
                                .variant = ButtonVariant::Outline, .minWidth = 200.0F,
                                .onClick = [this, editor] {
                                  m_pickingEditorFont = editor;
                                  DeferredCall::callLater([this] { openDialog(Dialog::FontPicker); });
                                }});
      if (!family.empty()) {
        button->label()->setFontFamily(family);
      }
      return button;
    };
    const auto sizeStepper = [this](bool editor) {
      return ui::stepper({.minValue = 10, .maxValue = 32, .step = 1,
                          .value = static_cast<int>(editor ? m_editorSize : m_readingSize), .valueSuffix = " px",
                          .onValueChanged = [this, editor](int value) {
                            (editor ? m_editorSize : m_readingSize) = static_cast<float>(value);
                            saveSettings();
                            applyFonts();
                          }});
    };
    section("Editing view");
    line("Font", fontButton(true));
    line("Size", sizeStepper(true));
    section("Reading view");
    line("Font", fontButton(false));
    line("Size", sizeStepper(false));
    section("Sync (WebDAV, e.g. Nextcloud)");
    const auto field = [this, &line](const char* text, std::string value, const char* placeholder, bool password,
                                     std::function<void(const std::string&)> changed) {
      Input* input = nullptr;
      line(text, ui::input({.out = &input, .value = std::move(value), .placeholder = placeholder,
                            .fontSize = Style::fontSizeCaption, .controlHeight = Style::controlHeightSm,
                            .passwordMode = password, .width = 280.0F}));
      input->setOnChange(std::move(changed));
    };
    field("Folder address", m_syncUrl, "https://cloud.example/remote.php/dav/files/you/Notes", false,
          [this](const std::string& value) { m_syncUrl = value; });
    field("Username", m_syncUser, "you", false, [this](const std::string& value) { m_syncUser = value; });
    field("Password", m_syncPassword, "app password", true, [this](const std::string& value) {
      m_syncPassword = value;
      m_syncPasswordDirty = true;
    });
    line("Sync on start and on change", ui::checkbox({.checked = m_syncEnabled, .onChange = [this](bool on) {
                                                        m_syncEnabled = on;
                                                        storePassword();
                                                        if (on) {
                                                          scheduleSync(1);
                                                        }
                                                      }}));
    {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd, .paddingV = 2.0F});
      row->addChild(ui::label({.out = &m_syncStatusLabel, .text = m_syncStatus.empty() ? std::string("Not synced yet")
                                                                                       : m_syncStatus,
                               .fontSize = Style::fontSizeCaption,
                               .color = colorSpecFromRole(ColorRole::OnSurfaceVariant), .maxLines = 3,
                               .flexGrow = 1.0F}));
      row->addChild(ui::button({.text = "Sync now", .glyph = "refresh", .glyphSize = Style::baseGlyphSize,
                                .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Outline,
                                .onClick = [this] {
                                  storePassword();
                                  // A deliberate sync may delete many files; the guard asked for this click.
                                  startSync(true);
                                }}));
      m_dialogList->addChild(std::move(row));
    }
    m_dialogList->addChild(ui::label({.text = "Use a Nextcloud app password (Settings › Security). Keep desktop "
                                              "Obsidian from syncing this vault at the same time; your phone is fine.",
                                      .fontSize = Style::fontSizeCaption,
                                      .color = colorSpecFromRole(ColorRole::OnSurfaceVariant, 0.8F), .maxLines = 4}));
    section("Layout");
    line("Readable line length", ui::checkbox({.checked = m_readableLine, .onChange = [this](bool on) {
                                                 m_readableLine = on;
                                                 saveSettings();
                                                 m_surface.requestLayout();
                                               }}));
    break;
  }
  case Dialog::Shortcuts:
    for (const auto& [action, keys] : std::initializer_list<std::pair<const char*, const char*>>{
             {"New note", "Ctrl+N"}, {"Quick switcher", "Ctrl+O"}, {"Command palette", "Ctrl+P / F10"},
             {"Toggle reading view", "Ctrl+E"}, {"Search all notes", "Ctrl+Shift+F"}, {"New tab / close tab", "Ctrl+T / Ctrl+W"},
             {"Next / previous tab", "Ctrl+Tab / Ctrl+Shift+Tab"}, {"Back / forward", "Alt+← / Alt+→"},
             {"Save now (it saves by itself)", "Ctrl+S"}, {"Fullscreen", "F11"}, {"Quit", "Ctrl+Q"}}) {
      m_dialogList->addChild(ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd, .paddingV = 3.0F},
                                     ui::label({.text = action, .fontSize = Style::fontSizeCaption,
                                                .color = colorSpecFromRole(ColorRole::OnSurface), .flexGrow = 1.0F}),
                                     ui::label({.text = keys, .fontSize = Style::fontSizeCaption,
                                                .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)})));
    }
    break;
  default: break;
  }
  if (m_dialogKind == Dialog::Settings || m_dialogKind == Dialog::Shortcuts) {
    // Long lists of settings scroll like the pickers when the window is short.
    for (const auto& child : m_dialogList->children()) {
      m_choiceRows.push_back(child.get());
    }
    showRowWindow();
  }
  moveHighlight(0);
  m_surface.requestLayout();
}

void Window::moveHighlight(int delta) {
  if (m_choiceButtons.empty()) {
    return;
  }
  const auto count = static_cast<int>(m_choiceButtons.size());
  m_highlight = static_cast<std::size_t>(((static_cast<int>(m_highlight) + delta) % count + count) % count);
  for (std::size_t i = 0; i < m_choiceButtons.size(); ++i) {
    styleRow(*m_choiceButtons[i], i == m_highlight);
  }
  // Keep the highlighted row inside the shown window.
  if (m_highlight < m_rowOffset) {
    m_rowOffset = m_highlight;
  } else if (m_highlight >= m_rowOffset + m_visibleRows) {
    m_rowOffset = m_highlight + 1 - m_visibleRows;
  }
  showRowWindow();
}

void Window::showRowWindow() {
  const auto count = m_choiceRows.size();
  m_rowOffset = count > m_visibleRows ? std::min(m_rowOffset, count - m_visibleRows) : 0;
  for (std::size_t i = 0; i < count; ++i) {
    const bool shown = i >= m_rowOffset && i < m_rowOffset + m_visibleRows;
    m_choiceRows[i]->setVisible(shown);
    m_choiceRows[i]->setParticipatesInLayout(shown);
  }
  m_surface.requestLayout();
}

void Window::activate(std::size_t index) {
  if (index < m_choices.size()) {
    auto run = m_choices[index];
    DeferredCall::callLater([run] { run(); });
  }
}

void Window::confirmDialog() {
  switch (m_dialogKind) {
  case Dialog::Switcher:
  case Dialog::Commands:
  case Dialog::FontPicker: activate(m_highlight); return;
  case Dialog::Shortcuts:
  case Dialog::Settings: closeDialog(); return;
  case Dialog::Rename: {
    const auto name = m_dialogInput->value();
    const auto from = m_dialogPath;
    try {
      const auto to = m_vault->rename(from, name);
      // Keep open tabs, history and the cache pointing at the new name.
      if (auto it = m_notes.find(from); it != m_notes.end()) {
        auto state = std::move(it->second);
        m_notes.erase(it);
        m_notes[to] = std::move(state);
      }
      for (auto& open : m_tabs) {
        if (open.path == from) {
          open.path = to;
        } else if (open.path.starts_with(from + "/")) {
          open.path = to + open.path.substr(from.size());
        }
      }
      if (m_vault->bookmarked(from)) {
        m_vault->setBookmarked(from, false);
        m_vault->setBookmarked(to, true);
      }
      m_vault->scan();
      m_fingerprint = m_vault->fingerprint();
      m_shownPath.clear();
      closeDialog();
      refreshTree();
      refreshBookmarks();
      rebuildTabs();
      showCurrent();
      saveSettings();
    } catch (const std::exception& error) {
      m_dialogText->setText(error.what());
      m_dialogText->setVisible(true);
      m_surface.requestLayout();
    }
    return;
  }
  case Dialog::NewNote: {
    auto name = m_dialogInput->value();
    while (!name.empty() && name.back() == ' ') {
      name.pop_back();
    }
    if (name.empty()) {
      name = "Untitled";
    }
    if (name.find('/') != std::string::npos || name.front() == '.') {
      m_dialogText->setText("That name cannot be used.");
      m_dialogText->setVisible(true);
      m_surface.requestLayout();
      return;
    }
    const auto folder = m_dialogPath;
    closeDialog();
    try {
      const auto path = m_vault->createNote(folder, name);
      m_vault->scan();
      m_fingerprint = m_vault->fingerprint();
      if (tab().path.empty()) {
        open(path);
      } else {
        newTab(path);
      }
      tab().mode = Mode::Edit;
      m_shownPath.clear();
      showCurrent();
    } catch (const std::exception& error) {
      showNotice(error.what(), true);
    }
    return;
  }
  case Dialog::NewFolder: {
    const auto name = m_dialogInput->value();
    if (name.empty() || name.find('/') != std::string::npos || name.front() == '.') {
      m_dialogText->setText("That name cannot be used.");
      m_dialogText->setVisible(true);
      m_surface.requestLayout();
      return;
    }
    try {
      m_vault->createFolder(m_dialogPath, name);
      m_vault->scan();
      m_fingerprint = m_vault->fingerprint();
      closeDialog();
      refreshTree();
    } catch (const std::exception& error) {
      showNotice(error.what(), true);
    }
    return;
  }
  case Dialog::Delete: {
    const auto path = m_dialogPath;
    try {
      saveNow();
      m_vault->trash(path);
      if (m_vault->bookmarked(path)) {
        m_vault->setBookmarked(path, false);
      }
      m_notes.erase(path);
      for (auto& open : m_tabs) {
        if (open.path == path || open.path.starts_with(path + "/")) {
          open.path.clear();
        }
      }
      m_vault->scan();
      m_fingerprint = m_vault->fingerprint();
      m_shownPath.clear();
      closeDialog();
      refreshTree();
      refreshBookmarks();
      rebuildTabs();
      showCurrent();
    } catch (const std::exception& error) {
      showNotice(error.what(), true);
    }
    return;
  }
  case Dialog::None: return;
  }
}

} // namespace carnet
