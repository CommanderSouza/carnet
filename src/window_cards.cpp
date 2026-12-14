#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"

#include <glib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <linux/input-event-codes.h>

namespace carnet {
namespace {

constexpr float cardMinWidth = 230.0F;
constexpr float cardGap = 12.0F;
constexpr float cardMinHeight = 80.0F;
constexpr float cornerSize = 18.0F;
constexpr std::size_t excerptLines = 10;
constexpr float excerptLineHeight = 18.0F;

std::string folded(std::string_view text) {
  gchar* value = g_utf8_casefold(text.data(), static_cast<gssize>(text.size()));
  std::string out = value ? value : "";
  g_free(value);
  return out;
}

std::string_view trimmed(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

// One excerpt line for a card: Pango markup and whether it reads as a heading.
struct Excerpt {
  std::string markup;
  bool heading = false;
  bool done = false;
  int columns = 0; // a preformatted line (code or a box-drawn table): its width in characters
};

// Characters in a UTF-8 line, for sizing monospace text.
int characters(std::string_view text) {
  int count = 0;
  for (const unsigned char c : text) {
    count += (c & 0xC0) != 0x80;
  }
  return count;
}

// Box-drawing characters (U+2500 to U+257F) mark a hand-drawn table or diagram.
bool boxDrawn(std::string_view line) {
  for (std::size_t i = 0; i + 2 < line.size(); ++i) {
    const auto a = static_cast<unsigned char>(line[i]);
    const auto b = static_cast<unsigned char>(line[i + 1]);
    if (a == 0xE2 && (b == 0x94 || b == 0x95)) {
      return true;
    }
  }
  return false;
}

std::vector<Excerpt> excerpt(std::string_view text, const md::Colors& colors, bool& more, std::size_t limit) {
  std::vector<Excerpt> out;
  const auto body = text.substr(md::frontmatterEnd(text));
  bool code = false;
  more = false;
  for (std::size_t start = 0; start < body.size();) {
    const auto end = std::min(body.find('\n', start), body.size());
    auto raw = body.substr(start, end - start);
    const auto line = trimmed(raw);
    start = end + 1;
    if (line.starts_with("```")) {
      code = !code;
      continue;
    }
    if (line.empty() || line == "---") {
      continue;
    }
    if (out.size() == limit) {
      more = true;
      break;
    }
    Excerpt item;
    auto content = line;
    std::string typeTitle;
    std::string prefix;
    if (code || boxDrawn(line)) {
      // Preformatted: keep the indentation and spacing; drop the backtick of a code span that
      // wraps the whole drawing, which the line-by-line excerpt cannot pair.
      while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r')) {
        raw.remove_suffix(1);
      }
      if (!code && std::ranges::count(raw, '`') == 1) {
        const auto tick = raw.find('`');
        if (raw.find_first_not_of(" \t") == tick || tick + 1 == raw.size()) {
          std::string cleaned(raw);
          cleaned.erase(tick, 1);
          out.push_back({.markup = md::escape(cleaned), .columns = characters(cleaned)});
          continue;
        }
      }
      out.push_back({.markup = md::escape(std::string(raw)), .columns = characters(raw)});
      continue;
    }
    // A heading is one to six #s and a space; "#garden" alone on a line is a tag.
    const auto hashes = content.find_first_not_of('#');
    if (content.starts_with('#') && hashes <= 6 && (hashes == std::string_view::npos || content[hashes] == ' ')) {
      content = hashes == std::string_view::npos ? std::string_view{} : trimmed(content.substr(hashes));
      item.heading = true;
    } else if (content.starts_with('>') && trimmed(content.substr(1)).starts_with("[!")) {
      // A callout's first line shows its title (or its type), like a heading.
      auto rest = trimmed(content.substr(1));
      const auto close = rest.find(']');
      auto type = rest.substr(2, close == std::string_view::npos ? std::string_view::npos : close - 2);
      rest = close == std::string_view::npos ? std::string_view{} : rest.substr(close + 1);
      if (rest.starts_with('-') || rest.starts_with('+')) {
        rest.remove_prefix(1);
      }
      rest = trimmed(rest);
      if (rest.empty() && !type.empty()) {
        // No title: the type, capitalised as Obsidian shows it ("tip" reads "Tip").
        typeTitle = std::string(type);
        typeTitle[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(typeTitle[0])));
        rest = typeTitle;
      }
      content = rest;
      item.heading = true;
    } else if (content.size() >= 5 && (content[0] == '-' || content[0] == '*') && content[1] == ' ' && content[2] == '['
               && content[4] == ']') {
      item.done = content[3] != ' ';
      prefix = item.done ? "☑ " : "☐ ";
      content = trimmed(content.substr(5));
    } else if (content.size() > 1 && (content[0] == '-' || content[0] == '*' || content[0] == '+') && content[1] == ' ') {
      prefix = "• ";
      content = content.substr(2);
    } else if (content.starts_with('>')) {
      content = trimmed(content.substr(1));
    }
    if (item.heading && content.empty()) {
      continue; // "#" or "##" alone
    }
    std::string markup;
    for (const auto& run : md::parseInline(content, colors)) {
      markup += run.markup;
    }
    item.markup = md::escape(prefix) + markup;
    out.push_back(std::move(item));
  }
  return out;
}

// Notes in Cards View order: those not yet placed by hand first, newest first, then the order
// set by dragging.
template <typename T, typename Path, typename Modified>
void sortCards(std::vector<T>& items, const std::vector<std::string>& order, Path path, Modified modified) {
  std::map<std::string_view, std::size_t> rank;
  for (std::size_t i = 0; i < order.size(); ++i) {
    rank.emplace(order[i], i);
  }
  std::ranges::stable_sort(items, [&](const T& a, const T& b) {
    const auto ra = rank.find(path(a));
    const auto rb = rank.find(path(b));
    if ((ra == rank.end()) != (rb == rank.end())) {
      return ra == rank.end();
    }
    if (ra == rank.end()) {
      return modified(a) > modified(b);
    }
    return ra->second < rb->second;
  });
}

// The container and text roles that go with a card's accent colour.
ColorRole containerOf(ColorRole role) {
  switch (role) {
  case ColorRole::Primary: return ColorRole::PrimaryContainer;
  case ColorRole::Secondary: return ColorRole::SecondaryContainer;
  default: return ColorRole::TertiaryContainer;
  }
}

ColorRole onContainerOf(ColorRole role) {
  switch (role) {
  case ColorRole::Primary: return ColorRole::OnPrimaryContainer;
  case ColorRole::Secondary: return ColorRole::OnSecondaryContainer;
  default: return ColorRole::OnTertiaryContainer;
  }
}

} // namespace

std::optional<ColorRole> cardColorFromName(std::string_view name) {
  if (name == "primary") {
    return ColorRole::Primary;
  }
  if (name == "secondary") {
    return ColorRole::Secondary;
  }
  if (name == "tertiary") {
    return ColorRole::Tertiary;
  }
  return std::nullopt;
}

const char* cardColorName(ColorRole role) {
  switch (role) {
  case ColorRole::Primary: return "primary";
  case ColorRole::Secondary: return "secondary";
  default: return "tertiary";
  }
}

void Window::buildCards() {
  auto layer = std::make_unique<ManualBox>();
  m_cardsLayer = layer.get();
  layer->setFill(clearColorSpec());
  layer->setClipChildren(true);
  layer->setVisible(false);
  layer->addChild(ui::button({.out = &m_cardsFolderButton, .text = "All folders", .glyph = "folder",
                              .fontSize = Style::fontSizeBody, .glyphSize = Style::baseGlyphSize - 2.0F,
                              .controlHeight = Style::controlHeightSm, .variant = ButtonVariant::Ghost,
                              .tooltip = "Show the notes of one folder", .onClick = [this] {
                                float x = 0.0F;
                                float y = 0.0F;
                                Node::absolutePosition(m_cardsFolderButton, x, y);
                                openMenu(Menu::Folders, "cards", x, y + m_cardsFolderButton->height());
                              }}));
  layer->addChild(ui::input({.out = &m_cardsFilter, .placeholder = "Filter notes…", .fontSize = Style::fontSizeBody,
                             .controlHeight = Style::controlHeightSm, .clearButtonEnabled = true}));
  m_cardsFilter->setOnChange([this](const std::string&) {
    m_cardsTimer.start(std::chrono::milliseconds(200), [this] { rebuildCards(); });
  });
  auto scroll = std::make_unique<ScrollView>();
  m_cardsScroll = scroll.get();
  scroll->setFill(clearColorSpec());
  scroll->setRadius(0);
  scroll->setViewportPaddingH(Style::spaceLg);
  scroll->setViewportPaddingV(Style::spaceSm);
  scroll->content()->setAlign(FlexAlign::Stretch);
  // The cards are placed by hand on one board; the scroll view sees only its height.
  auto board = std::make_unique<ManualBox>();
  m_cardBoard = board.get();
  board->setFill(clearColorSpec());
  board->addChild(ui::box({.out = &m_cardSlot, .fill = colorSpecFromRole(ColorRole::OnSurface, 0.06F),
                           .styleRadius = Style::radiusLg, .visible = false}));
  m_cardSlot->setBorder(colorSpecFromRole(ColorRole::Primary, 0.5F), 1.0F);
  scroll->content()->addChild(std::move(board));
  layer->addChild(std::move(scroll));
  m_root->addChild(std::move(layer));
}

void Window::openCards() {
  if (selectOpenTab(cardsTab)) {
    return;
  }
  if (tab().path.empty()) {
    open(cardsTab);
  } else {
    newTab(cardsTab);
  }
}

void Window::rebuildCards() {
  for (auto& card : m_cards) {
    m_cardBoard->removeChild(card.box);
  }
  m_cards.clear();
  for (auto*& title : m_cardTitles) {
    if (title) {
      m_cardBoard->removeChild(title);
      title = nullptr;
    }
  }
  if (m_cardsEmpty) {
    m_cardBoard->removeChild(m_cardsEmpty);
    m_cardsEmpty = nullptr;
  }
  m_cardDrag = -1; // a rebuild during a drag ends it
  m_cardSlot->setVisible(false);
  m_cardsPacked = false;
  if (!m_vault || m_cardColumns <= 0) {
    m_surface.requestLayout();
    return;
  }
  checkViewFolders();
  const auto inside = m_cardsFolder.empty() ? std::string{} : m_cardsFolder + "/";
  // Every note in the order set by dragging, filtered by name or text.
  struct Source {
    std::string path;
    std::string text;
    std::int64_t modified = 0;
  };
  const auto needle = folded(m_cardsFilter->value());
  std::vector<Source> sources;
  for (const auto& entry : m_vault->entries()) {
    if (entry.folder || !entry.kind.empty() || !entry.path.starts_with(inside)) {
      continue;
    }
    Source source{entry.path, {}, m_vault->modified(entry.path)};
    try {
      source.text = m_notes.contains(entry.path) ? m_notes[entry.path].text : m_vault->read(entry.path);
    } catch (const std::exception&) {
      continue;
    }
    if (!needle.empty() && folded(entry.name).find(needle) == std::string::npos
        && folded(source.text).find(needle) == std::string::npos) {
      continue;
    }
    sources.push_back(std::move(source));
  }
  sortCards(sources, m_cardOrder, [](const Source& s) -> std::string_view { return s.path; },
            [](const Source& s) { return s.modified; });
  // Bookmarked notes first, in a section of their own.
  const auto bookmarks = m_vault->bookmarks();
  const auto pinned = [&bookmarks](const std::string& path) {
    return std::ranges::any_of(bookmarks, [&path](const Bookmark& b) { return b.type == "file" && b.path == path; });
  };
  std::ranges::stable_partition(sources, [&](const Source& s) { return pinned(s.path); });

  const auto palette = colors();
  const bool both = !sources.empty() && pinned(sources.front().path) && !pinned(sources.back().path);
  if (both) {
    for (int i = 0; i < 2; ++i) {
      m_cardBoard->addChild(ui::label({.out = &m_cardTitles[i], .text = i == 0 ? "Bookmarked" : "Others",
                                       .fontSize = Style::fontSizeCaption, .fontWeight = FontWeight::SemiBold,
                                       .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
    }
  }
  for (const auto& source : sources) {
    const auto saved = m_cardLayouts.find(source.path);
    const auto layout = saved != m_cardLayouts.end() ? saved->second : CardLayout{};
    const bool fixed = layout.height > 0.0F;
    bool more = false;
    // A card made taller shows as many lines as fit; the rest is clipped.
    const auto limit = fixed ? std::max(excerptLines, static_cast<std::size_t>(layout.height / excerptLineHeight))
                             : excerptLines;
    const auto lines = excerpt(source.text, palette, more, limit);

    // A coloured card takes its accent's container fill and text; the others stay neutral.
    const auto colored = m_cardColors.find(source.path);
    const std::optional<ColorRole> accent =
        colored != m_cardColors.end() ? std::optional{colored->second} : std::nullopt;
    const auto fill = accent ? colorSpecFromRole(containerOf(*accent)) : colorSpecFromRole(ColorRole::SurfaceContainer);
    const auto hoverFill = accent ? colorSpecFromRole(containerOf(*accent)) : colorSpecFromRole(ColorRole::SurfaceContainerHigh);
    const auto border = accent ? colorSpecFromRole(*accent, 0.35F) : colorSpecFromRole(ColorRole::OnSurface, 0.08F);
    const auto hoverBorder = accent ? colorSpecFromRole(*accent, 0.9F) : border;
    const auto strong = accent ? onContainerOf(*accent) : ColorRole::OnSurface;
    const auto soft = accent ? onContainerOf(*accent) : ColorRole::OnSurfaceVariant;
    Flex* box = nullptr;
    auto frame = ui::column({.out = &box, .align = FlexAlign::Stretch, .gap = 4.0F, .padding = Style::spaceMd,
                             .fill = fill, .styleRadius = Style::radiusLg});
    box->setBorder(border, 1.0F);
    box->setClipChildren(true);
    frame->addChild(ui::label({.text = noteName(source.path), .fontSize = Style::fontSizeBody + 1.0F,
                               .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(strong),
                               .maxLines = 2, .ellipsize = TextEllipsize::End}));
    // Preformatted lines share one monospace size, small enough for the widest to fit the card
    // (a monospace character is about 0.6 of the font size), but not below a readable minimum.
    int widest = 0;
    for (const auto& line : lines) {
      widest = std::max(widest, line.columns);
    }
    const int span = std::min(layout.span, m_cardColumns);
    const float cardWidth = static_cast<float>(span) * m_cardColumnWidth + static_cast<float>(span - 1) * cardGap
                            - 2 * Style::spaceMd;
    const float preSize = widest == 0 ? 0.0F
                                      : std::clamp(cardWidth / (0.6F * static_cast<float>(widest)), 7.0F,
                                                   Style::fontSizeCaption + 1.0F);
    for (const auto& line : lines) {
      Label* label = nullptr;
      if (line.columns > 0) {
        frame->addChild(ui::label({.out = &label, .fontSize = preSize,
                                   .color = colorSpecFromRole(soft, accent ? 0.85F : 1.0F),
                                   .maxLines = 1, .ellipsize = TextEllipsize::End}));
        label->setUseMarkup(true);
        label->setText("<span font_family=\"monospace\">" + line.markup + "</span>");
        continue;
      }
      frame->addChild(ui::label({.out = &label, .fontSize = Style::fontSizeCaption + 1.0F,
                                 .fontWeight = line.heading ? FontWeight::SemiBold : FontWeight::Normal,
                                 .color = line.heading ? colorSpecFromRole(strong)
                                                       : colorSpecFromRole(soft, accent ? 0.85F : 1.0F),
                                 .maxLines = fixed ? 12 : 3, .ellipsize = TextEllipsize::End}));
      label->setUseMarkup(true);
      label->setText(line.markup);
      if (line.done) {
        label->setOpacity(0.6F);
      }
    }
    if (more && !fixed) {
      frame->addChild(ui::label({.text = "…", .fontSize = Style::fontSizeCaption, .color = colorSpecFromRole(soft)}));
    }
    if (const auto slash = source.path.rfind('/'); slash != std::string::npos && !fixed) {
      frame->addChild(ui::label({.text = source.path.substr(0, slash), .fontSize = Style::fontSizeCaption,
                                 .color = accent ? colorSpecFromRole(strong, 0.75F) : colorSpecFromRole(ColorRole::Primary, 0.8F), .maxLines = 1,
                                 .ellipsize = TextEllipsize::Start}));
    }
    // The whole card answers clicks: open it, the note menu on right-click, or drag it to
    // move it. Its corner resizes it, and shows a grip while the card is hovered.
    const auto path = source.path;
    Glyph* grip = nullptr;
    const auto hover = [this, box, fill, border, hoverFill, hoverBorder, path](bool on) {
      box->setFill(on ? hoverFill : fill);
      box->setBorder(on ? hoverBorder : border, 1.0F);
      peek(on ? path : std::string{});
    };
    InputArea* area = nullptr;
    frame->addChild(ui::inputArea({
        .out = &area, .acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}),
        .onMotion = [this](const InputArea::PointerData&) { cardMotion(); },
        .onPress = [this, path](const InputArea::PointerData& event) {
          if (event.button == BTN_LEFT) {
            if (event.pressed) {
              cardPressed(path, false);
            } else {
              cardReleased();
            }
          } else if (event.pressed && event.button == BTN_RIGHT) {
            const float x = event.sceneX;
            const float y = event.sceneY;
            DeferredCall::callLater([this, path, x, y] { openMenu(Menu::Tree, path, x, y); });
          }
        },
        .onClick = [this, path](const InputArea::PointerData& event) {
          if (event.button == BTN_LEFT && !m_cardMoved) {
            DeferredCall::callLater([this, path] { open(path); });
          }
        },
    }));
    area->setParticipatesInLayout(false);
    InputArea* corner = nullptr;
    frame->addChild(ui::inputArea({
        .out = &corner, .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
        .cursorShape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE, .tooltip = "Drag to resize",
        .onMotion = [this](const InputArea::PointerData&) { cardMotion(); },
        .onPress = [this, path](const InputArea::PointerData& event) {
          if (event.pressed) {
            cardPressed(path, true);
          } else {
            cardReleased();
          }
        },
    }));
    corner->setParticipatesInLayout(false);
    corner->addChild(ui::glyph({.out = &grip, .glyph = "arrow-down-right", .glyphSize = 12.0F,
                                .color = colorSpecFromRole(soft, 0.7F), .visible = false}));
    // The card and its corner are two areas: entering one leaves the other.
    area->setOnEnter([hover, grip](const InputArea::PointerData&) {
      hover(true);
      grip->setVisible(true);
    });
    area->setOnLeave([hover, grip] {
      hover(false);
      grip->setVisible(false);
    });
    corner->setOnEnter([hover, grip](const InputArea::PointerData&) {
      hover(true);
      grip->setVisible(true);
    });
    corner->setOnLeave([hover, grip] {
      hover(false);
      grip->setVisible(false);
    });
    m_cards.push_back({.path = path, .pinned = both && pinned(path), .box = box, .area = area, .corner = corner});
    m_cardBoard->addChild(std::move(frame));
  }
  if (sources.empty()) {
    m_cardBoard->addChild(ui::label({.out = &m_cardsEmpty,
                                     .text = !needle.empty()        ? "No notes match."
                                             : !inside.empty() ? "This folder has no notes."
                                                               : "This vault has no notes yet.",
                                     .fontSize = Style::fontSizeBody,
                                     .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
  }
  m_surface.requestLayout();
}

void Window::layoutCards(Renderer& renderer, float x, float y, float width, float height) {
  m_cardsLayer->arrange(renderer, {x, y, width, height});
  // The folder button and the filter box, centred together.
  const auto folderSize = m_cardsFolderButton->measure(renderer, {});
  const float folderWidth = std::min(folderSize.width, std::max(80.0F, width * 0.3F));
  const float filterWidth = std::max(80.0F, std::min(480.0F, width - 2 * Style::spaceLg - folderWidth - Style::spaceSm));
  const float filterTop = Style::spaceMd;
  const float rowLeft = std::max(Style::spaceLg, (width - folderWidth - Style::spaceSm - filterWidth) / 2);
  m_cardsFolderButton->arrange(renderer, {rowLeft, filterTop, folderWidth, Style::controlHeightSm});
  m_cardsFilter->arrange(renderer, {rowLeft + folderWidth + Style::spaceSm, filterTop, filterWidth,
                                    Style::controlHeightSm});
  // As many columns as fit, sharing the width; a change rebuilds the cards.
  const float inner = std::max(1.0F, width - 2 * Style::spaceLg);
  const int columns = std::max(1, static_cast<int>((inner + cardGap) / (cardMinWidth + cardGap)));
  const float columnWidth = (inner - static_cast<float>(columns - 1) * cardGap) / static_cast<float>(columns);
  if (columns != m_cardColumns) {
    m_cardColumns = columns;
    m_cardColumnWidth = columnWidth;
    DeferredCall::callLater([this] { rebuildCards(); });
  }
  if (std::abs(columnWidth - m_cardColumnWidth) > 0.5F) {
    m_cardColumnWidth = columnWidth;
    m_cardsPacked = false;
  }
  if (!m_cardsPacked) {
    packCards(renderer);
  }
  const float top = filterTop + Style::controlHeightSm + Style::spaceMd;
  m_cardsScroll->arrange(renderer, {0, top, width, std::max(1.0F, height - top)});
  m_cardsScroll->setFrameSize(width, std::max(1.0F, height - top));
  // The dragged card follows the pointer, over the others.
  if (m_cardDrag >= 0 && m_cardMoved && !m_cardResizing) {
    const auto& card = m_cards[static_cast<std::size_t>(m_cardDrag)];
    float bx = 0.0F;
    float by = 0.0F;
    Node::absolutePosition(m_cardBoard, bx, by);
    card.box->arrange(renderer, {m_pointerX - bx - m_cardGrabX, m_pointerY - by - m_cardGrabY, card.w, card.h});
  }
}

void Window::packCards(Renderer& renderer) {
  m_cardsPacked = true;
  const auto columns = static_cast<std::size_t>(std::max(1, m_cardColumns));
  const float width = static_cast<float>(columns) * (m_cardColumnWidth + cardGap) - cardGap;
  float y = 0.0F;
  if (m_cardsEmpty) {
    m_cardsEmpty->arrange(renderer, {0, 0, width, static_cast<Node*>(m_cardsEmpty)->measure(renderer, {}).height});
    y = m_cardsEmpty->height();
  }
  // Each section in turn: a card goes where the columns it spans are lowest, leftmost first,
  // so the cards fill the width and the order reads left to right, top to bottom.
  for (const bool section : {true, false}) {
    Label* title = m_cardTitles[section ? 0 : 1];
    if (title) {
      const float titleHeight = static_cast<Node*>(title)->measure(renderer, {}).height;
      title->arrange(renderer, {0, y, width, titleHeight});
      y += titleHeight + Style::spaceSm;
    }
    std::vector<float> tops(columns, y);
    bool any = false;
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
      auto& card = m_cards[i];
      if (card.pinned != section) {
        continue;
      }
      any = true;
      const auto saved = m_cardLayouts.find(card.path);
      const auto layout = saved != m_cardLayouts.end() ? saved->second : CardLayout{};
      const auto span = static_cast<std::size_t>(std::clamp(layout.span, 1, static_cast<int>(columns)));
      card.w = static_cast<float>(span) * m_cardColumnWidth + static_cast<float>(span - 1) * cardGap;
      if (layout.height > 0.0F) {
        card.h = std::max(cardMinHeight, layout.height);
      } else {
        if (std::abs(card.measuredW - card.w) > 0.5F) {
          LayoutConstraints constraints;
          constraints.setExactWidth(card.w); // only a max width measures the text unwrapped
          card.measuredW = card.w;
          card.measuredH = card.box->measure(renderer, constraints).height;
        }
        card.h = std::max(cardMinHeight, card.measuredH);
      }
      std::size_t best = 0;
      float bestTop = 0.0F;
      for (std::size_t c = 0; c + span <= columns; ++c) {
        const float top = *std::ranges::max_element(tops.begin() + static_cast<std::ptrdiff_t>(c),
                                                    tops.begin() + static_cast<std::ptrdiff_t>(c + span));
        if (c == 0 || top < bestTop - 0.5F) {
          best = c;
          bestTop = top;
        }
      }
      card.x = static_cast<float>(best) * (m_cardColumnWidth + cardGap);
      card.y = bestTop;
      for (std::size_t c = best; c < best + span; ++c) {
        tops[c] = card.y + card.h + cardGap;
      }
      card.box->arrange(renderer, {card.x, card.y, card.w, card.h});
      card.area->arrange(renderer, {0, 0, card.w, card.h});
      card.corner->arrange(renderer, {card.w - cornerSize, card.h - cornerSize, cornerSize, cornerSize});
      for (const auto& child : card.corner->children()) {
        child->arrange(renderer, {2.0F, 2.0F, cornerSize - 6.0F, cornerSize - 6.0F});
      }
      if (static_cast<int>(i) == m_cardDrag && m_cardMoved && !m_cardResizing) {
        m_cardSlot->arrange(renderer, {card.x, card.y, card.w, card.h});
      }
    }
    if (any) {
      y = *std::ranges::max_element(tops) - cardGap + Style::spaceLg;
    }
  }
  m_cardBoard->setSize(width, std::max(1.0F, y));
}

void Window::cardPressed(const std::string& path, bool corner) {
  const auto found = std::ranges::find(m_cards, path, &Card::path);
  if (found == m_cards.end() || m_cardDrag >= 0) {
    return;
  }
  m_cardDrag = static_cast<int>(found - m_cards.begin());
  m_cardResizing = corner;
  m_cardMoved = false;
  m_cardOver.clear();
  m_cardPressX = m_pointerX;
  m_cardPressY = m_pointerY;
  if (corner) {
    m_cardGrabX = found->w;
    m_cardGrabY = found->h;
  } else {
    float bx = 0.0F;
    float by = 0.0F;
    Node::absolutePosition(m_cardBoard, bx, by);
    m_cardGrabX = m_pointerX - bx - found->x;
    m_cardGrabY = m_pointerY - by - found->y;
  }
}

void Window::cardMotion() {
  if (m_cardDrag < 0) {
    return;
  }
  auto* card = &m_cards[static_cast<std::size_t>(m_cardDrag)];
  if (!m_cardMoved) {
    if (std::hypot(m_pointerX - m_cardPressX, m_pointerY - m_cardPressY) < 6.0F) {
      return;
    }
    m_cardMoved = true;
    if (!m_cardResizing) {
      // Lifted: the card floats over the others and a slot marks where it will land.
      card->box->setZIndex(10);
      card->box->setOpacity(0.9F);
      m_cardSlot->setVisible(true);
    }
  }
  if (m_cardResizing) {
    // The width snaps to whole columns; the height follows the pointer.
    const float width = m_cardGrabX + m_pointerX - m_cardPressX;
    const int span = std::clamp(static_cast<int>(std::lround((width + cardGap) / (m_cardColumnWidth + cardGap))), 1,
                                std::max(1, m_cardColumns));
    m_cardLayouts[card->path] = {.span = span,
                                 .height = std::round(std::max(cardMinHeight, m_cardGrabY + m_pointerY - m_cardPressY))};
  } else {
    // Over another card of the same section: the dragged card takes its place.
    float bx = 0.0F;
    float by = 0.0F;
    Node::absolutePosition(m_cardBoard, bx, by);
    const float px = m_pointerX - bx;
    const float py = m_pointerY - by;
    int over = -1;
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
      const auto& other = m_cards[i];
      if (static_cast<int>(i) != m_cardDrag && other.pinned == card->pinned && px >= other.x && px < other.x + other.w
          && py >= other.y && py < other.y + other.h) {
        over = static_cast<int>(i);
        break;
      }
    }
    if (over < 0) {
      m_cardOver.clear();
    } else if (m_cards[static_cast<std::size_t>(over)].path != m_cardOver) {
      // Remembered, so the card does not swap back while the pointer is still over it.
      m_cardOver = m_cards[static_cast<std::size_t>(over)].path;
      const auto from = m_cards.begin() + m_cardDrag;
      const auto to = m_cards.begin() + over;
      if (m_cardDrag < over) {
        std::rotate(from, from + 1, to + 1);
      } else {
        std::rotate(to, from, from + 1);
      }
      m_cardDrag = over;
    }
    // Near the top or bottom edge, the view scrolls.
    float sx = 0.0F;
    float sy = 0.0F;
    Node::absolutePosition(m_cardsScroll, sx, sy);
    const float edge = 48.0F;
    if (m_pointerY < sy + edge) {
      m_cardsScroll->setScrollOffset(std::max(0.0F, m_cardsScroll->scrollOffset() - 24.0F));
    } else if (m_pointerY > sy + m_cardsScroll->height() - edge) {
      m_cardsScroll->setScrollOffset(m_cardsScroll->scrollOffset() + 24.0F);
    }
  }
  m_cardsPacked = false;
  m_surface.requestLayout();
}

void Window::cardReleased() {
  if (m_cardDrag < 0) {
    return;
  }
  auto& card = m_cards[static_cast<std::size_t>(m_cardDrag)];
  card.box->setZIndex(0);
  card.box->setOpacity(1.0F);
  m_cardSlot->setVisible(false);
  m_cardDrag = -1;
  m_cardOver.clear();
  m_cardsPacked = false;
  m_surface.requestLayout();
  if (!m_cardMoved) {
    return;
  }
  if (m_cardResizing) {
    // More or fewer lines fit now.
    saveSettings();
    DeferredCall::callLater([this] { rebuildCards(); });
  } else {
    saveCardOrder();
  }
}

void Window::saveCardOrder() {
  // Every note of the vault in its current order; the shown cards fill the places the shown
  // notes held, in their new order, so the hidden ones (another folder, filtered out) keep theirs.
  std::vector<std::string> all;
  for (const auto& entry : m_vault->entries()) {
    if (!entry.folder && entry.kind.empty()) {
      all.push_back(entry.path);
    }
  }
  sortCards(all, m_cardOrder, [](const std::string& path) -> std::string_view { return path; },
            [this](const std::string& path) { return m_vault->modified(path); });
  std::set<std::string_view> shown;
  for (const auto& card : m_cards) {
    shown.insert(card.path);
  }
  std::vector<std::string> order;
  order.reserve(all.size());
  std::size_t next = 0;
  for (const auto& path : all) {
    order.push_back(shown.contains(path) && next < m_cards.size() ? m_cards[next++].path : path);
  }
  m_cardOrder = std::move(order);
  saveSettings();
}

} // namespace carnet
