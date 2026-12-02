#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/input.h"

#include <gio/gio.h>

#include <algorithm>
#include <format>

namespace carnet {
namespace {

enum MenuId {
  OpenNewTab = 1,
  RenameItem,
  ToggleBookmark,
  TrashItem,
  NewNoteHere,
  NewFolderHere,
  OpenFolderVault = 50,
  ManageVaults,
  VaultBase = 100,
};

void clear(ScrollView& list) {
  auto& content = *list.content();
  while (!content.children().empty()) {
    content.removeChild(content.children().back().get());
  }
}

} // namespace

std::unique_ptr<Button> listRow(std::string text, const char* glyph, float indent, bool selected,
                                std::function<void()> click, std::function<void(float, float)> rightClick) {
  auto button = ui::button({.text = std::move(text), .glyph = glyph ? std::optional<std::string>(glyph) : std::nullopt, .fontSize = Style::fontSizeBody,
                            .glyphSize = Style::baseGlyphSize - 2.0F, .controlHeight = 28.0F,
                            .variant = ButtonVariant::Ghost, .paddingRight = Style::spaceSm,
                            .paddingLeft = Style::spaceSm + indent, .radius = Style::radiusMd,
                            .onClick = std::move(click)});
  button->setContentAlign(ButtonContentAlign::Start);
  styleRow(*button, selected);
  if (rightClick) {
    // The menu opens where the pointer is, next to the row it belongs to.
    button->setOnRightClickWithPointer([rightClick](float x, float y, std::uint32_t, std::uint32_t) { rightClick(x, y); });
  }
  return button;
}

void Window::buildSidebar() {
  auto sidebar = std::make_unique<ManualBox>();
  m_sidebar = sidebar.get();
  sidebar->setFill(clearColorSpec());
  sidebar->setClipChildren(true); // it slides open and closed

  auto tools = ui::row({.out = &m_fileTools, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                        .gap = Style::spaceXs});
  const auto tool = [](const char* glyph, const char* tip, std::function<void()> click) {
    return ui::button({.glyph = glyph, .glyphSize = Style::baseGlyphSize, .controlHeight = Style::controlHeightSm,
                       .variant = ButtonVariant::Ghost, .tooltip = tip, .minWidth = Style::controlHeightSm,
                       .onClick = std::move(click)});
  };
  tools->addChild(tool("file-plus", "New note (Ctrl+N)", [this] { newNote(); }));
  tools->addChild(tool("folder-plus", "New folder", [this] { openDialog(Dialog::NewFolder); }));
  tools->addChild(tool("fold", "Collapse all", [this] {
    for (const auto& entry : m_vault->entries()) {
      if (entry.folder) {
        m_collapsed.insert(entry.path);
      }
    }
    saveSettings();
    DeferredCall::callLater([this] { refreshTree(); });
  }));
  sidebar->addChild(std::move(tools));

  for (ScrollView** list : {&m_tree, &m_searchResults, &m_bookmarkList}) {
    auto view = std::make_unique<ScrollView>();
    *list = view.get();
    view->setFill(clearColorSpec());
    view->setRadius(0);
    view->setViewportPaddingH(Style::spaceSm);
    view->setViewportPaddingV(Style::spaceXs);
    view->content()->setAlign(FlexAlign::Stretch);
    view->content()->setGap(1.0F);
    sidebar->addChild(std::move(view));
  }
  sidebar->addChild(ui::input({.out = &m_searchInput, .placeholder = "Search notes…", .fontSize = Style::fontSizeBody,
                               .controlHeight = Style::controlHeightSm, .clearButtonEnabled = true}));
  m_searchInput->setOnChange([this](const std::string&) {
    m_searchTimer.start(std::chrono::milliseconds(200), [this] { refreshSearch(); });
  });

  // The vault switcher sits at the bottom left, as in Obsidian.
  sidebar->addChild(ui::button({.out = &m_vaultButton, .text = "", .glyph = "selector",
                                .fontSize = Style::fontSizeBody, .glyphSize = Style::baseGlyphSize,
                                .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                .tooltip = "Switch vault", .onClick = [this] {
                                  float x = 0.0F;
                                  float y = 0.0F;
                                  Node::absolutePosition(m_vaultButton, x, y);
                                  openMenu(Menu::Vault, {}, x, y);
                                }}));
  m_vaultButton->setContentAlign(ButtonContentAlign::Start);
  sidebar->addChild(ui::button({.out = &m_settingsButton, .glyph = "settings", .glyphSize = Style::baseGlyphSize,
                                .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                .tooltip = "Settings", .minWidth = Style::controlHeightSm,
                                .onClick = [this] { openDialog(Dialog::Settings); }}));
  sidebar->addChild(ui::button({.out = &m_helpButton, .glyph = "help", .glyphSize = Style::baseGlyphSize,
                                .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                                .tooltip = "Keyboard shortcuts (F1)", .minWidth = Style::controlHeightSm,
                                .onClick = [this] { openDialog(Dialog::Shortcuts); }}));
  m_root->addChild(std::move(sidebar));
  m_root->addChild(ui::box({.out = &m_divider, .fill = clearColorSpec(), .visible = false})); // no line by the ribbon
  setPanel(m_panel);
}

void Window::setPanel(Panel panel) {
  m_panel = panel;
  m_fileTools->setVisible(panel == Panel::Files);
  m_tree->setVisible(panel == Panel::Files);
  m_searchInput->setVisible(panel == Panel::Search);
  m_searchResults->setVisible(panel == Panel::Search);
  m_bookmarkList->setVisible(panel == Panel::Bookmarks);
  if (panel == Panel::Search) {
    m_input.setFocus(m_searchInput->inputArea());
    m_searchInput->selectAll();
  }
  if (panel == Panel::Bookmarks && m_vault) {
    refreshBookmarks();
  }
  saveSettings();
  m_surface.requestLayout();
}

void Window::refreshTree() {
  if (!m_vault) {
    return;
  }
  clear(*m_tree);
  const auto current = m_tabs.empty() ? std::string{} : tab().path;
  std::string hiddenUnder; // a collapsed folder: skip everything inside it
  for (const auto& entry : m_vault->entries()) {
    if (!hiddenUnder.empty() && entry.path.starts_with(hiddenUnder)) {
      continue;
    }
    hiddenUnder.clear();
    // Like Luciole's tree: an even step per level; a file lines up with its sibling folders' icons.
    const float indent = static_cast<float>(entry.depth) * 14.0F;
    const float chevronSlot = Style::baseGlyphSize - 2.0F + Style::spaceXs;
    const auto path = entry.path;
    const auto menu = [this, path](float x, float y) {
      DeferredCall::callLater([this, path, x, y] { openMenu(Menu::Tree, path, x, y); });
    };
    if (entry.folder) {
      const bool collapsed = m_collapsed.contains(path);
      if (collapsed) {
        hiddenUnder = path + "/";
      }
      auto folderRow = listRow(entry.name, collapsed ? "chevron-right" : "chevron-down", indent, false,
                               [this, path] {
                                 if (!m_collapsed.erase(path)) {
                                   m_collapsed.insert(path);
                                 }
                                 saveSettings();
                                 DeferredCall::callLater([this] { refreshTree(); });
                               },
                               menu);
      // A folder icon between the chevron and the name, open while expanded.
      auto icon = ui::glyph({.glyph = collapsed ? "folder" : "folder-open", .glyphSize = Style::baseGlyphSize - 1.0F,
                             .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)});
      icon->setHitTestVisible(false);
      const auto& children = folderRow->children();
      std::size_t at = children.size();
      for (std::size_t i = 0; i < children.size(); ++i) {
        if (children[i].get() == folderRow->label()) {
          at = i;
          break;
        }
      }
      folderRow->insertChildAt(at, std::move(icon));
      m_tree->content()->addChild(std::move(folderRow));
      continue;
    }
    auto button = listRow(entry.name, nullptr, indent + chevronSlot, path == current,
                      [this, path, kind = entry.kind] {
                        if (kind.empty()) {
                          DeferredCall::callLater([this, path] { open(path); });
                        } else if (kind == "canvas" || kind == "base") {
                          showNotice(std::format("{} files open in a later version of Carnet.",
                                                 kind == "canvas" ? "Canvas" : "Base"));
                        } else {
                          // Images, PDFs, ...: the desktop's default app.
                          const auto uri = g_filename_to_uri(m_vault->absolute(path).c_str(), nullptr, nullptr);
                          g_app_info_launch_default_for_uri(uri, nullptr, nullptr);
                          g_free(uri);
                        }
                      },
                      menu);
    if (!entry.kind.empty()) {
      auto upper = entry.kind;
      std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return std::toupper(c); });
      button->setBadge(upper);
    }
    m_tree->content()->addChild(std::move(button));
  }
  // Right-clicking empty space offers new notes and folders at the top level.
  m_tree->content()->addChild(ui::inputArea({.acceptedButtons = InputArea::buttonMask(BTN_RIGHT), .height = 120.0F,
                                             .onPress = [this](const InputArea::PointerData& event) {
                                               if (event.pressed) {
                                                 openMenu(Menu::Tree, {}, m_pointerX, m_pointerY);
                                               }
                                             }}));
  m_surface.requestLayout();
}

void Window::refreshSearch() {
  clear(*m_searchResults);
  if (!m_vault) {
    return;
  }
  const auto query = m_searchInput->value();
  if (query.empty()) {
    m_searchResults->content()->addChild(ui::label({.text = "Type to search note names and text.",
                                                    .fontSize = Style::fontSizeCaption,
                                                    .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
                                                    .maxLines = 3}));
    m_surface.requestLayout();
    return;
  }
  const auto hits = m_vault->search(query);
  std::string lastPath;
  for (const auto& hit : hits) {
    const auto path = hit.path;
    if (path != lastPath) {
      lastPath = path;
      auto title = listRow(noteName(path), "file-text", 0.0F, false,
                       [this, path] { DeferredCall::callLater([this, path] { open(path); }); });
      title->setFontSize(Style::fontSizeBody);
      m_searchResults->content()->addChild(std::move(title));
    }
    if (hit.line > 0) {
      auto line = listRow(hit.text, nullptr, 22.0F, false,
                      [this, path] { DeferredCall::callLater([this, path] { open(path); }); });
      line->setFontSize(Style::fontSizeCaption);
      m_searchResults->content()->addChild(std::move(line));
    }
  }
  if (hits.empty()) {
    m_searchResults->content()->addChild(ui::label({.text = "No matches.", .fontSize = Style::fontSizeCaption,
                                                    .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
  }
  m_surface.requestLayout();
}

void Window::refreshBookmarks() {
  clear(*m_bookmarkList);
  if (!m_vault) {
    return;
  }
  const auto bookmarks = m_vault->bookmarks();
  for (const auto& bookmark : bookmarks) {
    if (bookmark.type == "file" && m_vault->exists(bookmark.path)) {
      const auto path = bookmark.path;
      m_bookmarkList->content()->addChild(
          listRow(bookmark.title.empty() ? noteName(path) : bookmark.title, "bookmark", 0.0F,
              !m_tabs.empty() && tab().path == path,
              [this, path] { DeferredCall::callLater([this, path] { open(path); }); }));
    } else if (bookmark.type == "search") {
      const auto query = bookmark.query;
      m_bookmarkList->content()->addChild(listRow(bookmark.title.empty() ? query : bookmark.title, "search", 0.0F, false,
                                              [this, query] {
                                                m_searchInput->setValue(query);
                                                setPanel(Panel::Search);
                                                refreshSearch();
                                              }));
    }
  }
  if (m_bookmarkList->content()->children().empty()) {
    m_bookmarkList->content()->addChild(ui::label({.text = "No bookmarks yet. Use ⋮ › Bookmark on a note.",
                                                   .fontSize = Style::fontSizeCaption,
                                                   .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
                                                   .maxLines = 3}));
  }
  m_surface.requestLayout();
}

void Window::openMenu(Menu menu, std::string path, float x, float y) {
  std::vector<ContextMenuControlEntry> entries;
  const bool folder = !path.empty() && std::ranges::any_of(m_vault->entries(), [&path](const Entry& entry) {
    return entry.folder && entry.path == path;
  });
  switch (menu) {
  case Menu::Note:
    if (path.empty()) {
      return;
    }
    entries = {
        {.id = ToggleBookmark, .label = m_vault->bookmarked(path) ? "Remove bookmark" : "Bookmark",
         .glyph = "bookmark"},
        {.id = RenameItem, .label = "Rename…", .glyph = "pencil"},
        {.label = "", .separator = true},
        {.id = TrashItem, .label = "Move to trash", .glyph = "trash"},
    };
    break;
  case Menu::Tree:
    if (path.empty() || folder) {
      entries.push_back({.id = NewNoteHere, .label = "New note", .glyph = "file-plus"});
      entries.push_back({.id = NewFolderHere, .label = "New folder", .glyph = "folder-plus"});
    } else {
      entries.push_back({.id = OpenNewTab, .label = "Open in new tab", .glyph = "plus"});
      entries.push_back({.id = ToggleBookmark, .label = m_vault->bookmarked(path) ? "Remove bookmark" : "Bookmark",
                         .glyph = "bookmark"});
    }
    if (!path.empty()) {
      entries.push_back({.id = RenameItem, .label = "Rename…", .glyph = "pencil"});
      entries.push_back({.label = "", .separator = true});
      entries.push_back({.id = TrashItem, .label = "Move to trash", .glyph = "trash"});
    }
    break;
  case Menu::Vault: {
    const std::vector<std::string> vaults = m_knownVaults;
    for (std::size_t i = 0; i < vaults.size() && i < 20; ++i) {
      // Where it lives, beside the name: two vaults may both be called "Notes".
      entries.push_back({.id = VaultBase + static_cast<int>(i), .label = vaultName(vaults[i]), .radio = true,
                         .toggleState = vaults[i] == m_vault->root().string() ? 1 : 0, .glyph = "folder",
                         .shortcut = tildePath(std::filesystem::path(vaults[i]).parent_path())});
    }
    entries.push_back({.label = "", .separator = true});
    entries.push_back({.id = OpenFolderVault, .label = "Open folder as vault…", .glyph = "folder-open"});
    entries.push_back({.id = ManageVaults, .label = "Manage vaults…", .glyph = "settings"});
    m_menu->setOnActivate([this, vaults](const ContextMenuControlEntry& entry) {
      const int id = entry.id;
      closeMenu();
      if (id == OpenFolderVault) {
        chooseVault();
      } else if (id == ManageVaults) {
        DeferredCall::callLater([this] { openDialog(Dialog::Vaults); });
      } else if (id >= VaultBase && static_cast<std::size_t>(id - VaultBase) < vaults.size()) {
        const auto chosen = vaults[static_cast<std::size_t>(id - VaultBase)];
        DeferredCall::callLater([this, chosen] { openVault(chosen); });
      }
    });
    break;
  }
  case Menu::Tabs: {
    entries.push_back({.id = 1, .label = std::format("Bookmark {} tab{}", m_tabs.size(), m_tabs.size() == 1 ? "" : "s"),
                       .glyph = "bookmark"});
    entries.push_back({.id = 2, .label = "Close all tabs", .glyph = "x"});
    entries.push_back({.label = "", .separator = true});
    for (std::size_t i = 0; i < m_tabs.size() && i < 30; ++i) {
      const auto& item = m_tabs[i].path;
      entries.push_back({.id = 100 + static_cast<int>(i),
                         .label = item.empty()        ? std::string("New tab")
                                  : item == graphTab ? std::string("Graph view")
                                  : item == cardsTab ? std::string("Cards View")
                                                     : noteName(item),
                         .radio = true, .toggleState = i == m_selected ? 1 : 0,
                         .glyph = item.empty() ? "plus" : item == graphTab ? "affiliate" : item == cardsTab ? "layout-grid"
                                                                                                         : "file-text"});
    }
    m_menu->setOnActivate([this](const ContextMenuControlEntry& entry) {
      const int id = entry.id;
      closeMenu();
      DeferredCall::callLater([this, id] {
        if (id == 1) {
          for (const auto& item : m_tabs) {
            if (!item.path.empty() && !specialTab(item.path) && !m_vault->bookmarked(item.path)) {
              m_vault->setBookmarked(item.path, true);
            }
          }
          refreshBookmarks();
          showNotice("Open tabs bookmarked.");
        } else if (id == 2) {
          saveNow();
          m_tabs.assign(1, Tab{});
          m_selected = 0;
          m_shownPath.clear();
          rebuildTabs();
          showCurrent();
          saveSettings();
        } else if (id >= 100) {
          selectTab(static_cast<std::size_t>(id - 100));
        }
      });
    });
    break;
  }
  case Menu::None:
  case Menu::Editor: return;
  }
  if (menu != Menu::Vault && menu != Menu::Tabs) {
    m_menu->setOnActivate([this, path](const ContextMenuControlEntry& entry) {
      const int id = entry.id;
      closeMenu();
      DeferredCall::callLater([this, id, path] {
        switch (id) {
        case OpenNewTab: open(path, true); break;
        case RenameItem: openDialog(Dialog::Rename, path); break;
        case ToggleBookmark:
          try {
            m_vault->setBookmarked(path, !m_vault->bookmarked(path));
          } catch (const std::exception& error) {
            showNotice(error.what(), true);
          }
          refreshBookmarks();
          break;
        case TrashItem: openDialog(Dialog::Delete, path); break;
        case NewNoteHere: newNote(path); break;
        case NewFolderHere: openDialog(Dialog::NewFolder, path); break;
        default: break;
        }
      });
    });
  }
  m_menu->setOnSubmenuOpen({});
  m_menu->setEntries(std::move(entries));
  m_menu->setHighlightedIndex(0);
  m_menuKind = menu;
  m_menuPath = std::move(path);
  m_menuX = x;
  m_menuY = y;
  m_menuDismiss->setVisible(true);
  m_menuFrame->setVisible(true);
  fadeIn(*m_menuFrame);
  m_surface.requestLayout();
}

void Window::closeMenu() {
  m_menuKind = Menu::None;
  m_subFrame->setVisible(false);
  m_menuDismiss->setVisible(false);
  m_menuFrame->setVisible(false);
  m_surface.requestLayout();
}

} // namespace carnet
