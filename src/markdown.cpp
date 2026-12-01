#include "markdown.h"

#include <glib.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <sstream>

namespace carnet::md {
namespace {

std::vector<std::string_view> splitLines(std::string_view text) {
  std::vector<std::string_view> lines;
  std::size_t start = 0;
  while (start <= text.size()) {
    const auto end = text.find('\n', start);
    if (end == std::string_view::npos) {
      lines.push_back(text.substr(start));
      break;
    }
    lines.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return lines;
}

std::string_view trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r");
  return text.substr(first, last - first + 1);
}

int indentOf(std::string_view line) {
  int columns = 0;
  for (const char c : line) {
    if (c == ' ') {
      ++columns;
    } else if (c == '\t') {
      columns += 4;
    } else {
      break;
    }
  }
  return columns;
}

bool isTagChar(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '-' || c == '/' || c >= 0x80;
}

std::string span(std::string_view color, std::string_view inner) {
  return std::format("<span foreground=\"{}\">{}</span>", color, inner);
}

// Inline styles: open delimiters only when a closing one follows on the same text.
struct InlineParser {
  std::string_view text;
  const Colors& colors;
  std::vector<Run> runs;
  std::string pending; // markup of the current text run

  void flush() {
    if (!pending.empty()) {
      runs.push_back({Run::Kind::Text, std::move(pending), {}});
      pending.clear();
    }
  }

  void parse() {
    std::size_t i = 0;
    while (i < text.size()) {
      const auto rest = text.substr(i);
      const auto wrapped = [&](std::string_view open, std::string_view close, auto&& emit) {
        if (!rest.starts_with(open)) {
          return false;
        }
        const auto end = rest.find(close, open.size());
        if (end == std::string_view::npos || end == open.size()) {
          return false;
        }
        emit(rest.substr(open.size(), end - open.size()));
        i += end + close.size();
        return true;
      };
      const auto styled = [&](const char* tag) {
        return [this, tag](std::string_view inner) {
          InlineParser nested{inner, colors, {}, {}};
          nested.parse();
          for (auto& run : nested.runs) {
            if (run.kind == Run::Kind::Text) {
              pending += std::format("<{}>{}</{}>", tag, run.markup, tag);
            } else {
              flush();
              run.markup = std::format("<{}>{}</{}>", tag, run.markup, tag);
              runs.push_back(std::move(run));
            }
          }
        };
      };
      if (wrapped("`", "`", [this](std::string_view inner) {
            pending += std::format("<span font_family=\"monospace\" foreground=\"{}\">{}</span>", colors.code,
                                   escape(inner));
          })) {
        continue;
      }
      if (rest.starts_with("![[") || rest.starts_with("[[")) {
        const bool embed = rest.front() == '!';
        const auto open = embed ? 3U : 2U;
        const auto end = rest.find("]]", open);
        if (end != std::string_view::npos && rest.substr(open, end - open).find('\n') == std::string_view::npos) {
          const auto inside = rest.substr(open, end - open);
          const auto bar = inside.find('|');
          auto target = std::string(inside.substr(0, std::min(bar, inside.find('#'))));
          auto label = bar == std::string_view::npos ? std::string(inside) : std::string(inside.substr(bar + 1));
          if (bar == std::string_view::npos) {
            // [[Note#Heading]] shows as "Note > Heading", like Obsidian.
            if (const auto hash = label.find('#'); hash != std::string::npos) {
              label = label.substr(0, hash) + (hash ? " › " : "") + label.substr(hash + 1);
            }
          }
          flush();
          runs.push_back({Run::Kind::WikiLink, escape(label), target});
          i += end + 2;
          continue;
        }
      }
      if (rest.starts_with("[")) {
        const auto close = rest.find("](");
        const auto end = close == std::string_view::npos ? close : rest.find(')', close + 2);
        if (end != std::string_view::npos && rest.substr(0, close).find('\n') == std::string_view::npos) {
          flush();
          runs.push_back({Run::Kind::Url, escape(rest.substr(1, close - 1)),
                          std::string(rest.substr(close + 2, end - close - 2))});
          i += end + 1;
          continue;
        }
      }
      if (rest.starts_with("http://") || rest.starts_with("https://")) {
        auto end = rest.find_first_of(" \t)>");
        if (end == std::string_view::npos) {
          end = rest.size();
        }
        flush();
        runs.push_back({Run::Kind::Url, escape(rest.substr(0, end)), std::string(rest.substr(0, end))});
        i += end;
        continue;
      }
      if (rest.front() == '#' && rest.size() > 1 && isTagChar(static_cast<unsigned char>(rest[1]))
          && !std::isdigit(static_cast<unsigned char>(rest[1]))
          && (i == 0 || text[i - 1] == ' ' || text[i - 1] == '\t' || text[i - 1] == '(')) {
        std::size_t end = 1;
        while (end < rest.size() && isTagChar(static_cast<unsigned char>(rest[end]))) {
          ++end;
        }
        flush();
        runs.push_back({Run::Kind::Tag, escape(rest.substr(0, end)), std::string(rest.substr(1, end - 1))});
        i += end;
        continue;
      }
      if (wrapped("**", "**", styled("b")) || wrapped("__", "__", styled("b")) || wrapped("~~", "~~", styled("s"))
          || wrapped("*", "*", styled("i")) || wrapped("_", "_", styled("i"))) {
        continue;
      }
      if (wrapped("==", "==", [this](std::string_view inner) {
            pending += std::format("<span background=\"{}\">{}</span>", colors.highlight, escape(inner));
          })) {
        continue;
      }
      // Plain text up to the next character that may start markup.
      auto next = rest.find_first_of("`[!*_~=h#", 1);
      if (next == std::string_view::npos) {
        next = rest.size();
      }
      pending += escape(rest.substr(0, next));
      i += next;
    }
    flush();
  }
};

bool fence(std::string_view line, std::string& language) {
  const auto t = trim(line);
  if (t.starts_with("```") || t.starts_with("~~~")) {
    language = std::string(trim(t.substr(3)));
    return true;
  }
  return false;
}

bool tableRow(std::string_view line) {
  const auto t = trim(line);
  return t.size() > 1 && t.front() == '|';
}

std::vector<std::string_view> cells(std::string_view line) {
  auto t = trim(line);
  if (t.starts_with('|')) {
    t.remove_prefix(1);
  }
  if (t.ends_with('|')) {
    t.remove_suffix(1);
  }
  std::vector<std::string_view> out;
  std::size_t start = 0;
  while (true) {
    const auto bar = t.find('|', start);
    out.push_back(trim(t.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start)));
    if (bar == std::string_view::npos) {
      break;
    }
    start = bar + 1;
  }
  return out;
}

bool separatorRow(std::string_view line) {
  const auto t = trim(line);
  return !t.empty() && t.find_first_not_of("|:- \t") == std::string_view::npos && t.find('-') != std::string_view::npos;
}

} // namespace

std::string escape(std::string_view text) {
  gchar* escaped = g_markup_escape_text(text.data(), static_cast<gssize>(text.size()));
  std::string out = escaped ? escaped : "";
  g_free(escaped);
  return out;
}

std::size_t frontmatterEnd(std::string_view text) {
  if (!text.starts_with("---\n") && !text.starts_with("---\r\n")) {
    return 0;
  }
  std::size_t at = text.find('\n') + 1;
  while (at < text.size()) {
    const auto end = text.find('\n', at);
    const auto line = trim(text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at));
    if (line == "---") {
      return end == std::string_view::npos ? text.size() : end + 1;
    }
    if (end == std::string_view::npos) {
      break;
    }
    at = end + 1;
  }
  return 0;
}

std::vector<Run> parseInline(std::string_view text, const Colors& colors) {
  InlineParser parser{text, colors, {}, {}};
  parser.parse();
  return parser.runs;
}

std::vector<Block> parse(std::string_view text, const Colors& colors) {
  std::vector<Block> blocks;
  const auto bodyStart = frontmatterEnd(text);
  const auto lines = splitLines(text);
  std::size_t index = 0;
  if (bodyStart > 0) {
    Block properties{.kind = Block::Kind::Properties};
    for (index = 1; index < lines.size() && trim(lines[index]) != "---"; ++index) {
      const auto line = lines[index];
      const auto colon = line.find(':');
      if (colon != std::string_view::npos && indentOf(line) == 0) {
        properties.properties.emplace_back(std::string(trim(line.substr(0, colon))),
                                           std::string(trim(line.substr(colon + 1))));
      } else if (!properties.properties.empty() && !trim(line).empty()) {
        // "  - item" under a key: a YAML list value.
        auto item = trim(line);
        if (item.starts_with("- ")) {
          item.remove_prefix(2);
        }
        auto& value = properties.properties.back().second;
        value += value.empty() ? std::string(item) : ", " + std::string(item);
      }
    }
    ++index;
    if (!properties.properties.empty()) {
      blocks.push_back(std::move(properties));
    }
  }

  std::string paragraph;
  int paragraphLine = 0;
  const auto endParagraph = [&] {
    if (!paragraph.empty()) {
      blocks.push_back({.kind = Block::Kind::Paragraph, .line = paragraphLine, .runs = parseInline(paragraph, colors)});
      paragraph.clear();
    }
  };

  while (index < lines.size()) {
    const auto line = lines[index];
    const auto t = trim(line);
    const int lineNumber = static_cast<int>(index);
    std::string language;
    if (fence(line, language)) {
      endParagraph();
      Block code{.kind = Block::Kind::Code, .line = lineNumber, .title = language};
      std::string fenceLanguage;
      for (++index; index < lines.size() && !fence(lines[index], fenceLanguage); ++index) {
        code.code += std::string(lines[index]) + "\n";
      }
      if (!code.code.empty()) {
        code.code.pop_back();
      }
      blocks.push_back(std::move(code));
      ++index;
      continue;
    }
    if (t.empty()) {
      endParagraph();
      ++index;
      continue;
    }
    if (t.starts_with('#')) {
      std::size_t level = 0;
      while (level < t.size() && t[level] == '#') {
        ++level;
      }
      if (level <= 6 && (level == t.size() || t[level] == ' ')) {
        endParagraph();
        blocks.push_back({.kind = Block::Kind::Heading, .level = static_cast<int>(level), .line = lineNumber,
                          .runs = parseInline(trim(t.substr(level)), colors)});
        ++index;
        continue;
      }
    }
    if ((t == "---" || t == "***" || t == "___") && paragraph.empty()) {
      blocks.push_back({.kind = Block::Kind::Rule, .line = lineNumber});
      ++index;
      continue;
    }
    if (t.starts_with("![[") && t.ends_with("]]")) {
      endParagraph();
      blocks.push_back({.kind = Block::Kind::Embed, .line = lineNumber, .runs = parseInline(t, colors)});
      ++index;
      continue;
    }
    if (t.starts_with('>')) {
      endParagraph();
      // > [!note] Title  → a callout; other quotes keep their lines.
      auto first = trim(t.substr(1));
      if (first.starts_with("[!")) {
        const auto close = first.find(']');
        Block callout{.kind = Block::Kind::Callout, .line = lineNumber};
        if (close != std::string_view::npos) {
          auto type = std::string(first.substr(2, close - 2));
          if (!type.empty() && (type.back() == '+' || type.back() == '-')) {
            type.pop_back();
          }
          std::ranges::transform(type, type.begin(), [](unsigned char c) { return std::tolower(c); });
          callout.marker = type;
          auto title = std::string(trim(first.substr(close + 1)));
          if (title.empty() && !type.empty()) {
            title = type;
            title[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(title[0])));
          }
          callout.title = title;
        }
        std::string body;
        for (++index; index < lines.size() && trim(lines[index]).starts_with('>'); ++index) {
          const auto inner = trim(trim(lines[index]).substr(1));
          body += (body.empty() ? "" : "\n") + std::string(inner);
        }
        callout.runs = parseInline(body, colors);
        blocks.push_back(std::move(callout));
        continue;
      }
      std::string body;
      for (; index < lines.size() && trim(lines[index]).starts_with('>'); ++index) {
        const auto inner = trim(trim(lines[index]).substr(1));
        body += (body.empty() ? "" : "\n") + std::string(inner);
      }
      blocks.push_back({.kind = Block::Kind::Quote, .line = lineNumber, .runs = parseInline(body, colors)});
      continue;
    }
    if (tableRow(line) && index + 1 < lines.size() && separatorRow(lines[index + 1])) {
      endParagraph();
      Block table{.kind = Block::Kind::Table, .line = lineNumber};
      std::vector<std::vector<Run>> header;
      for (const auto cell : cells(line)) {
        header.push_back(parseInline(cell, colors));
      }
      table.rows.push_back(std::move(header));
      for (index += 2; index < lines.size() && tableRow(lines[index]); ++index) {
        std::vector<std::vector<Run>> row;
        for (const auto cell : cells(lines[index])) {
          row.push_back(parseInline(cell, colors));
        }
        table.rows.push_back(std::move(row));
      }
      blocks.push_back(std::move(table));
      continue;
    }
    // List items: "- ", "* ", "+ ", "1. ", "1) ", optionally "[ ] " / "[x] ".
    {
      std::size_t marker = 0;
      std::string bullet;
      if (t.size() > 1 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
        marker = 2;
        bullet = "•";
      } else {
        std::size_t digits = 0;
        while (digits < t.size() && std::isdigit(static_cast<unsigned char>(t[digits]))) {
          ++digits;
        }
        if (digits > 0 && digits + 1 < t.size() && (t[digits] == '.' || t[digits] == ')') && t[digits + 1] == ' ') {
          marker = digits + 2;
          bullet = std::string(t.substr(0, digits + 1));
        }
      }
      if (marker > 0) {
        endParagraph();
        auto content = t.substr(marker);
        int task = -1;
        if (content.size() >= 3 && content[0] == '[' && content[2] == ']'
            && (content.size() == 3 || content[3] == ' ')) {
          task = content[1] == ' ' ? 0 : 1;
          content = trim(content.substr(3));
        }
        blocks.push_back({.kind = Block::Kind::ListItem, .level = indentOf(line) / 2, .line = lineNumber,
                          .task = task, .marker = bullet, .code = std::string(content),
                          .runs = parseInline(content, colors)});
        ++index;
        // Lines that follow without a blank line and are not new items continue this item.
        while (index < lines.size() && !trim(lines[index]).empty()) {
          const auto next = trim(lines[index]);
          const bool item = (next.size() > 1 && (next[0] == '-' || next[0] == '*' || next[0] == '+') && next[1] == ' ')
                            || (!next.empty() && std::isdigit(static_cast<unsigned char>(next[0]))
                                && next.find_first_not_of("0123456789") != std::string_view::npos
                                && (next[next.find_first_not_of("0123456789")] == '.'
                                    || next[next.find_first_not_of("0123456789")] == ')'));
          if (item || next.starts_with('>') || next.starts_with("```") || next.starts_with('#')
              || next.starts_with('|') || next == "---" || next == "***") {
            break;
          }
          auto& last = blocks.back();
          last.code += "\n" + std::string(next);
          last.runs = parseInline(last.code, colors);
          ++index;
        }
        continue;
      }
    }
    if (paragraph.empty()) {
      paragraphLine = lineNumber;
    }
    // A single newline is a line break in Obsidian's default ("strict line breaks" off).
    paragraph += (paragraph.empty() ? "" : "\n") + std::string(t);
    ++index;
  }
  endParagraph();
  return blocks;
}

std::string highlight(std::string_view text, const Colors& colors) {
  std::string out;
  const auto lines = splitLines(text);
  const auto bodyStart = frontmatterEnd(text);
  std::size_t offset = 0;
  bool code = false;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto line = lines[i];
    const auto t = trim(line);
    std::string language;
    if (offset < bodyStart) {
      out += span(colors.muted, escape(line));
    } else if (fence(line, language)) {
      code = !code;
      out += span(colors.muted, escape(line));
    } else if (code) {
      out += span(colors.code, escape(line));
    } else if (t.starts_with('#') && t.find_first_not_of('#') != std::string_view::npos
               && t[t.find_first_not_of('#')] == ' ') {
      out += span(colors.accent, escape(line));
    } else if (t.starts_with('>')) {
      out += span(colors.muted, escape(line));
    } else {
      // Inline: links, tags and code in colour; markers dimmed.
      std::string row;
      std::size_t k = 0;
      while (k < line.size()) {
        const auto rest = line.substr(k);
        std::size_t end = std::string_view::npos;
        std::string color;
        if (rest.starts_with("[[") || rest.starts_with("![[")) {
          end = rest.find("]]");
          end = end == std::string_view::npos ? end : end + 2;
          color = colors.accent;
        } else if (rest.front() == '`') {
          end = rest.find('`', 1);
          end = end == std::string_view::npos ? end : end + 1;
          color = colors.code;
        } else if (rest.front() == '#' && rest.size() > 1 && isTagChar(static_cast<unsigned char>(rest[1]))
                   && (k == 0 || line[k - 1] == ' ')) {
          end = 1;
          while (end < rest.size() && isTagChar(static_cast<unsigned char>(rest[end]))) {
            ++end;
          }
          color = colors.tag;
        } else if (rest.starts_with("http://") || rest.starts_with("https://")) {
          end = rest.find_first_of(" \t)>");
          end = end == std::string_view::npos ? rest.size() : end;
          color = colors.accent;
        } else if (rest.starts_with("**") || rest.starts_with("==") || rest.starts_with("~~")) {
          end = 2;
          color = colors.muted;
        }
        if (end != std::string_view::npos && !color.empty()) {
          row += span(color, escape(rest.substr(0, end)));
          k += end;
        } else {
          auto next = rest.find_first_of("[!`#h*=~", 1);
          next = next == std::string_view::npos ? rest.size() : next;
          row += escape(rest.substr(0, next));
          k += next;
        }
      }
      out += row;
    }
    if (i + 1 < lines.size()) {
      out += '\n';
    }
    offset += line.size() + 1;
  }
  return out;
}

namespace {

// Kept in the text but out of sight: tiny and transparent.
std::string hidden(std::string_view text) {
  return text.empty() ? std::string{} : "<span size=\"1%\" fgalpha=\"1%\">" + escape(text) + "</span>";
}

std::string marker(std::string_view text, bool reveal, const Colors& colors) {
  return reveal ? span(colors.muted, escape(text)) : hidden(text);
}

std::string liveInline(std::string_view line, const Colors& colors, bool reveal) {
  std::string out;
  std::size_t k = 0;
  const auto closing = [&](std::string_view open, std::string_view close) -> std::size_t {
    const auto rest = line.substr(k);
    if (!rest.starts_with(open)) {
      return std::string_view::npos;
    }
    const auto end = rest.find(close, open.size());
    return end == std::string_view::npos || end == open.size() ? std::string_view::npos : end;
  };
  while (k < line.size()) {
    const auto rest = line.substr(k);
    std::size_t end = std::string_view::npos;
    const auto wrap = [&](std::string_view open, std::string_view close, std::string_view before,
                          std::string_view after, bool nested) {
      const auto inner = rest.substr(open.size(), end - open.size());
      out += marker(open, reveal, colors);
      out += before;
      out += nested ? liveInline(inner, colors, reveal) : escape(inner);
      out += after;
      out += marker(close, reveal, colors);
      k += end + close.size();
    };
    if ((end = closing("`", "`")) != std::string_view::npos) {
      wrap("`", "`", std::format("<span font_family=\"monospace\" foreground=\"{}\">", colors.code), "</span>", false);
    } else if ((end = closing("**", "**")) != std::string_view::npos) {
      wrap("**", "**", "<b>", "</b>", true);
    } else if ((end = closing("~~", "~~")) != std::string_view::npos) {
      wrap("~~", "~~", "<s>", "</s>", true);
    } else if ((end = closing("==", "==")) != std::string_view::npos) {
      wrap("==", "==", std::format("<span background=\"{}\">", colors.highlight), "</span>", true);
    } else if ((end = closing("%%", "%%")) != std::string_view::npos) {
      wrap("%%", "%%", std::format("<span foreground=\"{}\">", colors.muted), "</span>", false);
    } else if (!rest.starts_with("**") && (end = closing("*", "*")) != std::string_view::npos) {
      wrap("*", "*", "<i>", "</i>", true);
    } else if (rest.starts_with("[[") || rest.starts_with("![[")) {
      const std::size_t open = rest.front() == '!' ? 3 : 2;
      const auto close = rest.find("]]", open);
      if (close == std::string_view::npos) {
        out += escape(rest.substr(0, open));
        k += open;
        continue;
      }
      const auto inside = rest.substr(open, close - open);
      const auto bar = inside.find('|');
      const auto shown = bar == std::string_view::npos ? inside : inside.substr(bar + 1);
      out += marker(rest.substr(0, open), reveal, colors);
      if (bar != std::string_view::npos) {
        out += marker(inside.substr(0, bar + 1), reveal, colors);
      }
      out += std::format("<span foreground=\"{}\" underline=\"single\">{}</span>", colors.accent, escape(shown));
      out += marker("]]", reveal, colors);
      k += close + 2;
    } else if (rest.front() == '[' && rest.find("](") != std::string_view::npos
               && rest.find("](") < rest.find('\n') && rest.find(')', rest.find("](")) != std::string_view::npos) {
      const auto middle = rest.find("](");
      const auto close = rest.find(')', middle);
      out += marker("[", reveal, colors);
      out += std::format("<span foreground=\"{}\" underline=\"single\">{}</span>", colors.accent,
                         escape(rest.substr(1, middle - 1)));
      out += marker(rest.substr(middle, close - middle + 1), reveal, colors);
      k += close + 1;
    } else if (rest.starts_with("http://") || rest.starts_with("https://")) {
      end = rest.find_first_of(" \t)>");
      end = end == std::string_view::npos ? rest.size() : end;
      out += std::format("<span foreground=\"{}\" underline=\"single\">{}</span>", colors.accent,
                         escape(rest.substr(0, end)));
      k += end;
    } else if (rest.front() == '#' && rest.size() > 1 && isTagChar(static_cast<unsigned char>(rest[1]))
               && (k == 0 || line[k - 1] == ' ')) {
      end = 1;
      while (end < rest.size() && isTagChar(static_cast<unsigned char>(rest[end]))) {
        ++end;
      }
      out += span(colors.tag, escape(rest.substr(0, end)));
      k += end;
    } else {
      auto next = rest.find_first_of("`*~=%[!h#", 1);
      next = next == std::string_view::npos ? rest.size() : next;
      out += escape(rest.substr(0, next));
      k += next;
    }
  }
  return out;
}

} // namespace

std::string livePreview(std::string_view text, const Colors& colors, int first, int last, float fontSize) {
  static constexpr const char* headingSizes[] = {"170%", "145%", "125%", "112%", "105%", "100%"};
  // Pango measures spacing in 1024ths of a point; one pixel is three quarters of a point.
  const auto points = [fontSize](float em) { return static_cast<int>(em * fontSize * 0.75F * 1024.0F); };
  // A task box: the character between the brackets, small, raised and widened into a square.
  const auto box = [&](char c, bool done) {
    return std::format("<span font_family=\"monospace\" size=\"70%\" rise=\"{}\" letter_spacing=\"{}\" "
                       "background=\"{}\" bgalpha=\"{}\" fgalpha=\"1%\">{}</span>",
                       points(0.12F), points(0.38F), done ? colors.accent : colors.muted, done ? "100%" : "45%",
                       escape(std::string_view(&c, 1)));
  };
  // A quote bar: the '>' squeezed to a few pixels by negative spacing, with only its background showing.
  const auto bar = [&] {
    return std::format("<span letter_spacing=\"{}\" background=\"{}\" fgalpha=\"1%\">&gt;</span>",
                       -points(0.42F), colors.accent);
  };
  std::string out;
  const auto lines = splitLines(text);
  const auto bodyStart = frontmatterEnd(text);
  std::size_t offset = 0;
  bool code = false;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto line = lines[i];
    const bool reveal = static_cast<int>(i) >= first && static_cast<int>(i) <= last;
    const auto indentEnd = std::min(line.find_first_not_of(" \t"), line.size());
    const auto indent = line.substr(0, indentEnd);
    const auto t = line.substr(indentEnd);
    std::string language;
    if (offset < bodyStart) {
      out += std::format("<span foreground=\"{}\" size=\"90%\">{}</span>", colors.muted, escape(line));
    } else if (fence(line, language)) {
      code = !code;
      out += std::format("<span font_family=\"monospace\" foreground=\"{}\">{}</span>", colors.muted, escape(line));
    } else if (code) {
      out += std::format("<span font_family=\"monospace\" foreground=\"{}\">{}</span>", colors.code, escape(line));
    } else if (t.starts_with('#') && t.find_first_not_of('#') != std::string_view::npos
               && t.find_first_not_of('#') <= 6 && t[t.find_first_not_of('#')] == ' ') {
      const auto level = t.find_first_not_of('#');
      out += escape(indent);
      out += std::format("<span size=\"{}\" weight=\"bold\">", headingSizes[level - 1]);
      out += marker(t.substr(0, level + 1), reveal, colors);
      out += liveInline(t.substr(level + 1), colors, reveal);
      out += "</span>";
    } else if (t.size() >= 5 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ' && t[2] == '['
               && t[4] == ']' && (t.size() == 5 || t[5] == ' ')) {
      // A task: the box is the space or x between the brackets, drawn as a small square.
      const bool done = t[3] != ' ';
      out += escape(indent);
      if (reveal) {
        out += span(colors.muted, escape(t.substr(0, 5)));
      } else {
        out += hidden(t.substr(0, 3));
        out += box(t[3], done);
        out += hidden(t.substr(4, 1));
      }
      const auto content = liveInline(t.substr(5), colors, reveal);
      out += done && !reveal ? std::format("<span foreground=\"{}\"><s>{}</s></span>", colors.muted, content) : content;
    } else if (t.size() > 1 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
      out += escape(indent) + std::format("<span foreground=\"{}\" weight=\"bold\">{}</span>", colors.accent,
                                          escape(t.substr(0, 1)));
      out += escape(t.substr(1, 1)) + liveInline(t.substr(2), colors, reveal);
    } else if (!t.empty() && std::isdigit(static_cast<unsigned char>(t[0])) && t.find(". ") != std::string_view::npos
               && t.find(". ") <= 3 && t.substr(0, t.find(". ")).find_first_not_of("0123456789") == std::string_view::npos) {
      const auto dot = t.find(". ");
      out += escape(indent) + span(colors.accent, escape(t.substr(0, dot + 1)));
      out += escape(t.substr(dot + 1, 1)) + liveInline(t.substr(dot + 2), colors, reveal);
    } else if (t.starts_with('>')) {
      const auto callout = t.find("[!");
      out += escape(indent);
      if (!reveal && callout != std::string_view::npos && callout <= 2 && t.find(']') != std::string_view::npos) {
        const auto close = t.find(']');
        out += hidden(t.substr(0, close + 1));
        out += std::format("<span foreground=\"{}\" weight=\"bold\">{}</span>", colors.accent,
                           escape(t.substr(close + 1)));
      } else if (reveal) {
        out += span(colors.accent, escape(t.substr(0, 1)));
        out += std::format("<span foreground=\"{}\">{}</span>", colors.muted, liveInline(t.substr(1), colors, reveal));
      } else {
        out += bar();
        out += std::format("<span foreground=\"{}\">{}</span>", colors.muted, liveInline(t.substr(1), colors, reveal));
      }
    } else if (t == "---" || t == "***" || t == "___") {
      out += escape(indent) + std::format("<span foreground=\"{}\" strikethrough=\"true\">{}</span>", colors.muted,
                                          escape(t));
    } else {
      out += escape(indent) + liveInline(t, colors, reveal);
    }
    if (i + 1 < lines.size()) {
      out += '\n';
    }
    offset += line.size() + 1;
  }
  return out;
}

std::pair<int, int> counts(std::string_view text) {
  const auto body = text.substr(frontmatterEnd(text));
  int words = 0;
  int characters = 0;
  bool inWord = false;
  for (const char* p = body.data(); p < body.data() + body.size(); p = g_utf8_next_char(p)) {
    const gunichar c = g_utf8_get_char(p);
    ++characters;
    const bool space = g_unichar_isspace(c);
    if (!space && !inWord) {
      ++words;
    }
    inWord = !space;
  }
  return {words, characters};
}

std::string toggleTask(std::string_view text, int line) {
  std::string out(text);
  std::size_t start = 0;
  for (int i = 0; i < line; ++i) {
    start = out.find('\n', start);
    if (start == std::string::npos) {
      return out;
    }
    ++start;
  }
  const auto end = std::min(out.find('\n', start), out.size());
  const auto open = out.find("[ ]", start);
  const auto done = out.find_first_of("xX", start);
  if (open != std::string::npos && open < end) {
    out[open + 1] = 'x';
  } else if (done != std::string::npos && done < end && done > start && out[done - 1] == '[' && out[done + 1] == ']') {
    out[done] = ' ';
  }
  return out;
}

} // namespace carnet::md
