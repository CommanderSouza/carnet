#include "window.h"

#include "core/deferred_call.h"
#include "manual_layout.h"
#include "ui/builders.h"
#include "ui/controls/input.h"

#include <glib.h>

#include <algorithm>
#include <cctype>
#include <linux/input-event-codes.h>

namespace carnet {
namespace {

constexpr float cardMinWidth = 230.0F;
constexpr float cardGap = 12.0F;
constexpr std::size_t excerptLines = 10;
constexpr std::size_t tallExcerptLines = 30;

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

std::optional<CardSize> cardSizeFromName(std::string_view name) {
  if (name == "tall") return CardSize::Tall;
  if (name == "wide") return CardSize::Wide;
  if (name == "large") return CardSize::Large;
  return std::nullopt;
}

const char* cardSizeName(CardSize size) {
  switch (size) {
  case CardSize::Tall: return "tall";
  case CardSize::Wide: return "wide";
  case CardSize::Large: return "large";
  default: return "normal";
  }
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
  scroll->content()->setGap(Style::spaceSm);
  layer->addChild(std::move(scroll));
  m_root->addChild(std::move(layer));
}

void Window::openCards() {
  for (std::size_t i = 0; i < m_tabs.size(); ++i) {
    if (m_tabs[i].path == cardsTab) {
      selectTab(i);
      return;
    }
  }
  if (tab().path.empty()) {
    open(cardsTab);
  } else {
    newTab(cardsTab);
  }
}

void Window::rebuildCards() {
  auto& content = *m_cardsScroll->content();
  while (!content.children().empty()) {
    content.removeChild(content.children().back().get());
  }
  m_cardAreas.clear();
  if (!m_vault || m_cardColumns <= 0) {
    m_surface.requestLayout();
    return;
  }
  checkViewFolders();
  const auto inside = m_cardsFolder.empty() ? std::string{} : m_cardsFolder + "/";
  // Every note, most recently changed first, filtered by name or text.
  struct Card {
    std::string path;
    std::string text;
    std::int64_t modified = 0;
  };
  const auto needle = folded(m_cardsFilter->value());
  std::vector<Card> cards;
  for (const auto& entry : m_vault->entries()) {
    if (entry.folder || !entry.kind.empty() || !entry.path.starts_with(inside)) {
      continue;
    }
    Card card{entry.path, {}, m_vault->modified(entry.path)};
    try {
      card.text = m_notes.contains(entry.path) ? m_notes[entry.path].text : m_vault->read(entry.path);
    } catch (const std::exception&) {
      continue;
    }
    if (!needle.empty() && folded(entry.name).find(needle) == std::string::npos
        && folded(card.text).find(needle) == std::string::npos) {
      continue;
    }
    cards.push_back(std::move(card));
  }
  std::ranges::sort(cards, [](const Card& a, const Card& b) { return a.modified > b.modified; });
  std::vector<const Card*> pinned;
  std::vector<const Card*> others;
  const auto bookmarks = m_vault->bookmarks();
  for (const auto& card : cards) {
    const bool bookmarked = std::ranges::any_of(bookmarks, [&card](const Bookmark& b) {
      return b.type == "file" && b.path == card.path;
    });
    (bookmarked ? pinned : others).push_back(&card);
  }

  const auto palette = colors();
  const auto section = [&](const char* title, const std::vector<const Card*>& list, bool showTitle) {
    if (list.empty()) {
      return;
    }
    if (showTitle) {
      content.addChild(ui::label({.text = title, .fontSize = Style::fontSizeCaption, .fontWeight = FontWeight::SemiBold,
                                  .color = colorSpecFromRole(ColorRole::OnSurfaceVariant)}));
    }
    // Masonry in bands: columns side by side, each card going to the shortest column so far. A
    // wide card starts a band where it spans two columns; under it, two columns of their own join
    // the band's others, so normal cards keep packing around it.
    const float columnWidth = (std::max(1.0F, m_cardsScroll->width()) - 2 * Style::spaceLg
                               - static_cast<float>(m_cardColumns - 1) * cardGap) / static_cast<float>(m_cardColumns);
    std::vector<Flex*> slots;
    std::vector<float> heights;
    Flex* wideSlot = nullptr;
    bool band = false;
    const auto newBand = [&](bool wide) {
      Flex* row = nullptr;
      auto made = ui::row({.out = &row, .align = FlexAlign::Start, .gap = cardGap});
      slots.clear();
      heights.clear();
      wideSlot = nullptr;
      if (wide) {
        row->addChild(ui::column({.out = &wideSlot, .align = FlexAlign::Stretch, .gap = cardGap, .flexGrow = 2.0F}));
      }
      for (int c = 0; c < m_cardColumns - (wide ? 2 : 0); ++c) {
        Flex* column = nullptr;
        row->addChild(ui::column({.out = &column, .align = FlexAlign::Stretch, .gap = cardGap, .flexGrow = 1.0F}));
        slots.push_back(column);
        heights.push_back(0.0F);
      }
      content.addChild(std::move(made));
      band = true;
    };
    for (const auto* card : list) {
      const auto sized = m_cardSizes.find(card->path);
      const auto size = sized != m_cardSizes.end() ? sized->second : CardSize::Normal;
      const bool wide = m_cardColumns >= 2 && (size == CardSize::Wide || size == CardSize::Large);
      const bool tall = size == CardSize::Tall || size == CardSize::Large;
      bool more = false;
      const auto lines = excerpt(card->text, palette, more, tall ? tallExcerptLines : excerptLines);
      const float estimate = 56.0F + static_cast<float>(lines.size()) * 21.0F;
      Flex* target = nullptr;
      if (wide) {
        newBand(true);
        target = wideSlot;
      } else {
        if (!band) {
          newBand(false);
        }
        const auto shortest = static_cast<std::size_t>(std::ranges::min_element(heights) - heights.begin());
        heights[shortest] += estimate;
        target = slots[shortest];
      }

      // A coloured card takes its accent's container fill and text; the others stay neutral.
      const auto colored = m_cardColors.find(card->path);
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
      frame->addChild(ui::label({.text = noteName(card->path), .fontSize = Style::fontSizeBody + 1.0F,
                                 .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(strong),
                                 .maxLines = 2, .ellipsize = TextEllipsize::End}));
      // Preformatted lines share one monospace size, small enough for the widest to fit the card
      // (a monospace character is about 0.6 of the font size), but not below a readable minimum.
      int widest = 0;
      for (const auto& line : lines) {
        widest = std::max(widest, line.columns);
      }
      const float cardWidth = (wide ? 2 * columnWidth + cardGap : columnWidth) - 2 * Style::spaceMd;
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
                                   .maxLines = tall ? 12 : 3, .ellipsize = TextEllipsize::End}));
        label->setUseMarkup(true);
        label->setText(line.markup);
        if (line.done) {
          label->setOpacity(0.6F);
        }
      }
      if (more) {
        frame->addChild(ui::label({.text = "…", .fontSize = Style::fontSizeCaption,
                                   .color = colorSpecFromRole(soft)}));
      }
      if (const auto slash = card->path.rfind('/'); slash != std::string::npos) {
        frame->addChild(ui::label({.text = card->path.substr(0, slash), .fontSize = Style::fontSizeCaption,
                                   .color = accent ? colorSpecFromRole(strong, 0.75F) : colorSpecFromRole(ColorRole::Primary, 0.8F), .maxLines = 1,
                                   .ellipsize = TextEllipsize::Start}));
      }
      // The whole card answers clicks: open it, or the usual note menu on right-click.
      const auto path = card->path;
      InputArea* area = nullptr;
      frame->addChild(ui::inputArea({
          .out = &area, .acceptedButtons = InputArea::buttonMask(BTN_LEFT) | InputArea::buttonMask(BTN_RIGHT),
          .onEnter = [this, box, hoverFill, hoverBorder, path](const InputArea::PointerData&) {
            box->setFill(hoverFill);
            box->setBorder(hoverBorder, 1.0F);
            peek(path);
          },
          .onLeave = [this, box, fill, border] {
            box->setFill(fill);
            box->setBorder(border, 1.0F);
            peek({});
          },
          .onPress = [this, path](const InputArea::PointerData& event) {
            if (event.pressed && event.button == BTN_RIGHT) {
              const float x = event.sceneX;
              const float y = event.sceneY;
              DeferredCall::callLater([this, path, x, y] { openMenu(Menu::Tree, path, x, y); });
            }
          },
          .onClick = [this, path](const InputArea::PointerData& event) {
            if (event.button == BTN_LEFT) {
              DeferredCall::callLater([this, path] { open(path); });
            }
          },
      }));
      area->setParticipatesInLayout(false);
      m_cardAreas.emplace_back(box, area);
      target->addChild(std::move(frame));
      if (wide) {
        // Two columns under the wide card, starting at its (estimated) height.
        Flex* under = nullptr;
        wideSlot->addChild(ui::row({.out = &under, .align = FlexAlign::Start, .gap = cardGap}));
        for (int c = 0; c < 2; ++c) {
          Flex* column = nullptr;
          under->addChild(ui::column({.out = &column, .align = FlexAlign::Stretch, .gap = cardGap, .flexGrow = 1.0F}));
          slots.push_back(column);
          heights.push_back(estimate + cardGap);
        }
      }
    }
  };
  section("Bookmarked", pinned, true);
  section("Others", others, !pinned.empty());
  if (cards.empty()) {
    content.addChild(ui::label({.text = !needle.empty()        ? "No notes match."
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
  const float top = filterTop + Style::controlHeightSm + Style::spaceMd;
  m_cardsScroll->arrange(renderer, {0, top, width, std::max(1.0F, height - top)});
  m_cardsScroll->setFrameSize(width, std::max(1.0F, height - top));
  // As many columns as fit; a change rebuilds the masonry.
  const int columns = std::max(1, static_cast<int>((width - 2 * Style::spaceLg + cardGap) / (cardMinWidth + cardGap)));
  if (columns != m_cardColumns) {
    m_cardColumns = columns;
    DeferredCall::callLater([this] { rebuildCards(); });
  }
  // Click areas cover their cards, now that the cards have their sizes.
  for (const auto& [box, area] : m_cardAreas) {
    area->arrange(renderer, {0, 0, box->width(), box->height()});
  }
}

} // namespace carnet
