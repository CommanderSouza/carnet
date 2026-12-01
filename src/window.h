#pragma once

#include "core/timer_manager.h"
#include "markdown.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "ui/palette.h"
#include "vault.h"
#include "wayland/toplevel_surface.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

class Box;
class Button;
class ContextMenuControl;
class Flex;
class Glyph;
class Input;
class InputArea;
class Label;
class Node;
class RenderContext;
class Renderer;
class ScrollView;
class TextInputService;
struct KeyboardEvent;
struct PointerEvent;
typedef struct _XdpPortal XdpPortal;

namespace carnet {

// Quiet list rows like Obsidian's: no fill until hovered, a soft grey when selected.
void styleRow(Button& button, bool selected);
// A sidebar list row; `rightClick` gets the pointer position.
std::unique_ptr<Button> listRow(std::string text, const char* glyph, float indent, bool selected,
                                std::function<void()> click, std::function<void(float, float)> rightClick = nullptr);
// The tab path that shows the graph instead of a note.
inline constexpr const char* graphTab = "::graph";
// The tab path that shows every note as a card, like Google Keep.
inline constexpr const char* cardsTab = "::cards";
// Tabs that show a view of the vault rather than one note.
inline bool specialTab(const std::string& path) { return path == graphTab || path == cardsTab; }

// The Obsidian-style window: icon ribbon, sidebar (files, search, bookmarks) with the vault
// switcher, note tabs in the header, and each note in an editing or reading view.
class Window {
public:
  Window(WaylandConnection& connection, RenderContext& renderer, TextInputService& textInput, std::string vault);
  ~Window();
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  bool running() const noexcept { return m_surface.isRunning(); }

private:
  static constexpr float headerHeight = 46.0F;
  static constexpr float ribbonWidth = 46.0F;

  static constexpr float navHeight = 40.0F;
  static constexpr float statusHeight = 28.0F;
  static constexpr float readableWidth = 760.0F;


  enum class Panel { Files, Search, Bookmarks };
  enum class Mode { Edit, Read };
  enum class Dialog { None, Switcher, Commands, NewNote, Rename, NewFolder, Delete, Shortcuts, Settings, FontPicker };
  enum class Menu { None, Note, Tree, Vault, Tabs, Editor };
  enum class RightPanel { Backlinks, Outgoing, Tags, Properties, Outline };
  struct GraphNode {
    std::string path;
    float x = 0.0F, y = 0.0F, vx = 0.0F, vy = 0.0F;
    int degree = 0;
    Box* dot = nullptr;
    Label* label = nullptr;
  };

  struct Tab {
    std::string path; // empty: the new tab page
    Mode mode = Mode::Edit;
    std::vector<std::string> back;
    std::vector<std::string> forward;
    std::pair<float, float> scroll{};
  };
  struct Note {
    std::string text;
    std::int64_t modified = 0;
    bool dirty = false;
  };
  struct Command {
    std::string label;
    std::string glyph;
    std::string shortcut;
    std::function<void()> run;
  };

  // window.cpp
  void buildScene();
  void buildHeader();
  void buildMain();
  void prepareFrame();
  void pointer(const PointerEvent& event);
  void key(const KeyboardEvent& event);
  bool shortcut(const KeyboardEvent& event);
  void openVault(const std::filesystem::path& root);
  void chooseVault();
  void loadSettings();
  void saveSettings() const;
  void pollChanges();
  void showNotice(std::string text, bool error = false);
  void setSidebar(bool open);
  md::Colors colors() const;
  void applyFonts();
  void fadeIn(Node& node);

  // window_sidebar.cpp
  void buildSidebar();
  void setPanel(Panel panel);
  void refreshTree();
  void refreshSearch();
  void refreshBookmarks();
  void openMenu(Menu menu, std::string path, float x, float y);
  void closeMenu();

  // window_panels.cpp: the right sidebar
  void buildRightBar();
  void setRightBar(bool open);
  void setRightPanel(RightPanel panel);
  void refreshRight();
  void goToLine(int line);

  // window_format.cpp: the editor's right-click menu
  void openEditorMenu(float x, float y);
  void openSubmenu(int id, float rowY);
  void format(int id);
  void wrapSelection(std::string_view open, std::string_view close);
  void setLinePrefix(int kind);
  void insertSnippet(std::string_view before, std::string_view after = {});
  void editorKey(std::uint32_t sym);

  // window_graph.cpp
  void buildGraph();
  void openGraph();
  void rebuildGraph();
  void stepGraph();
  void layoutGraph(Renderer& renderer, float x, float y, float width, float height);
  int graphNodeAt(float localX, float localY) const;

  // window_sync.cpp: WebDAV sync
  void loadSyncSettings();
  void startSync(bool force = false);
  void scheduleSync(int seconds);
  void finishSync(std::string status, std::string error);
  void storePassword();
  std::string statusText(const std::string& counts) const;

  // window_cards.cpp
  void buildCards();
  void openCards();
  void rebuildCards();
  void layoutCards(Renderer& renderer, float x, float y, float width, float height);

  // window_notes.cpp
  void newTab(std::string path = {});
  void selectTab(std::size_t index);
  void closeTab(std::size_t index);
  void rebuildTabs();
  void open(const std::string& path, bool inNewTab = false);
  void openLink(const md::Run& run);
  void goBack(bool forward);
  void setMode(Mode mode);
  void showCurrent();
  void rebuildReader();
  void addBlock(Flex& parent, const md::Block& block);
  void addRuns(Flex& parent, const std::vector<md::Run>& runs, float fontSize, bool bold, ColorRole color);
  void updateStatus();
  void edited(const std::string& text);
  void saveNow();
  Note& note(const std::string& path);
  void newNote(std::string folder = {});
  void openDaily();
  Tab& tab() { return m_tabs[m_selected]; }

  // window_dialogs.cpp
  void buildDialogs();
  void openDialog(Dialog dialog, std::string path = {});
  void closeDialog();
  void filterDialog();
  void moveHighlight(int delta);
  void showRowWindow();
  void activate(std::size_t index);
  void confirmDialog();
  std::vector<Command> commands();

  WaylandConnection& m_connection;
  RenderContext& m_renderer;
  AnimationManager m_animations;
  std::unique_ptr<Box> m_root;
  ToplevelSurface m_surface;
  InputDispatcher m_input;
  std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
  XdpPortal* m_portal = nullptr;

  std::unique_ptr<Vault> m_vault;
  std::vector<std::string> m_knownVaults; // opened in Carnet, besides Obsidian's list
  std::uint64_t m_fingerprint = 0;
  std::map<std::string, Note> m_notes;
  std::vector<Tab> m_tabs;
  std::size_t m_selected = 0;
  std::string m_shownPath; // what the editor currently holds
  bool m_loading = false;  // setValue in progress: not a user edit
  std::set<std::string> m_collapsed;
  Panel m_panel = Panel::Files;
  bool m_sidebarOpen = true;
  float m_sidebarProgress = 1.0F; // animated width share of the sidebar
  float sidebarWidth = 272.0F;    // both sidebars: drag their inner edge to resize
  float rightWidth = 290.0F;
  InputArea* m_resizeHandles[2] = {}; // left, right
  Box* m_resizeLines[2] = {};
  int m_resizing = -1;
  float m_resizeStartX = 0.0F;
  float m_resizeStartWidth = 0.0F;
  void buildResizeHandles();
  float m_pointerX = 0.0F;
  float m_pointerY = 0.0F;
  // Settings
  std::string m_editorFont;  // empty: the system font
  std::string m_readingFont;
  float m_editorSize = 16.0F;
  float m_readingSize = 16.0F;
  bool m_readableLine = true;
  bool m_pickingEditorFont = true;
  Timer m_saveTimer;
  Timer m_pollTimer;
  Timer m_searchTimer;
  Timer m_noticeTimer;
  // Right sidebar
  bool m_rightOpen = false;
  float m_rightProgress = 0.0F;
  RightPanel m_rightPanel = RightPanel::Backlinks;
  Box* m_rightBar = nullptr;
  Box* m_rightDivider = nullptr;
  ScrollView* m_rightList = nullptr;
  Button* m_rightToggle = nullptr;
  Button* m_rightButtons[5] = {};
  Button* m_tabsMenuButton = nullptr;
  Flex* m_rightTools = nullptr;   // sort and filter, for the tags and properties panels
  Input* m_rightFilter = nullptr;
  Button* m_rightSort = nullptr;
  bool m_rightByCount = false;
  float m_tabWidth = 176.0F;      // shrinks as tabs are added
  Box* m_subFrame = nullptr;      // a submenu beside the menu
  ContextMenuControl* m_subMenu = nullptr;
  float m_subRowY = 0.0F;
  float m_menuFrameX = 0.0F;
  float m_menuFrameY = 0.0F;
  std::vector<std::pair<int, Node*>> m_headings; // reading view: source line -> heading node
  // Sync
  std::string m_syncUrl;
  std::string m_syncUser;
  std::string m_syncPassword;  // from the keyring, kept only in memory
  bool m_syncPasswordDirty = false;
  bool m_syncEnabled = false;
  bool m_syncRunning = false;
  bool m_syncAgain = false;
  bool m_syncForce = false;
  bool m_syncJustFinished = false;
  std::string m_syncStatus;    // "Synced 14:02", "Syncing…", ...
  Timer m_syncTimer;
  Timer m_syncPeriodic;
  std::jthread m_syncWorker;
  Label* m_syncStatusLabel = nullptr; // in Settings, while open
  std::size_t m_backlinkCount = 0;
  // Cards
  Box* m_cardsLayer = nullptr;
  Input* m_cardsFilter = nullptr;
  ScrollView* m_cardsScroll = nullptr;
  std::vector<std::pair<Flex*, InputArea*>> m_cardAreas; // each card and the area that makes it clickable
  int m_cardColumns = 0;
  Timer m_cardsTimer;
  // Graph
  Box* m_graphLayer = nullptr;
  InputArea* m_graphInput = nullptr;
  std::vector<GraphNode> m_graphNodes;
  std::vector<std::pair<int, int>> m_graphEdges;
  std::vector<Box*> m_graphEdgeBoxes;
  Timer m_graphTimer;
  int m_graphSteps = 0;
  float m_graphZoom = 1.0F;
  float m_graphPanX = 0.0F;
  float m_graphPanY = 0.0F;
  int m_graphHover = -1;
  bool m_graphDragging = false;
  bool m_graphMoved = false;
  float m_graphDragX = 0.0F;
  float m_graphDragY = 0.0F;
  float m_graphW = 1.0F;
  float m_graphH = 1.0F;

  // Header
  Box* m_header = nullptr;
  Button* m_sidebarButton = nullptr;
  Button* m_panelButtons[3] = {};
  Flex* m_tabStrip = nullptr;
  Button* m_newTabButton = nullptr;
  // Ribbon
  Flex* m_ribbon = nullptr;
  // Sidebar
  Box* m_sidebar = nullptr;
  Flex* m_fileTools = nullptr;
  ScrollView* m_tree = nullptr;
  Input* m_searchInput = nullptr;
  ScrollView* m_searchResults = nullptr;
  ScrollView* m_bookmarkList = nullptr;
  Button* m_vaultButton = nullptr;
  Button* m_helpButton = nullptr;
  Button* m_settingsButton = nullptr;
  Box* m_divider = nullptr;
  // Main
  Box* m_pane = nullptr;      // the rounded surface the notes sit on
  Box* m_statusBox = nullptr;
  Flex* m_nav = nullptr;
  Button* m_backButton = nullptr;
  Button* m_forwardButton = nullptr;
  Label* m_breadcrumb = nullptr;
  Button* m_modeButton = nullptr;
  Box* m_editorLayer = nullptr;
  Input* m_editor = nullptr;
  ScrollView* m_reader = nullptr;
  Flex* m_welcome = nullptr;
  Label* m_status = nullptr;
  Flex* m_notice = nullptr;
  Label* m_noticeText = nullptr;
  // Menus
  InputArea* m_menuDismiss = nullptr;
  Box* m_menuFrame = nullptr;
  ContextMenuControl* m_menu = nullptr;
  Menu m_menuKind = Menu::None;
  std::string m_menuPath;
  float m_menuX = 0.0F;
  float m_menuY = 0.0F;
  // Dialogs
  Box* m_shade = nullptr;
  Flex* m_dialog = nullptr;
  Label* m_dialogTitle = nullptr;
  Label* m_dialogText = nullptr;
  Input* m_dialogInput = nullptr;
  Flex* m_dialogList = nullptr;
  Flex* m_dialogActions = nullptr;
  Button* m_dialogConfirm = nullptr;
  Dialog m_dialogKind = Dialog::None;
  std::string m_dialogPath;
  std::vector<std::function<void()>> m_choices; // actions of the listed rows
  std::vector<Button*> m_choiceButtons;
  std::vector<Node*> m_choiceRows;   // all rows; only a window of them shows
  std::size_t m_rowOffset = 0;
  std::size_t m_visibleRows = 12;    // as many as fit the window height
  std::size_t m_highlight = 0;
};

} // namespace carnet
