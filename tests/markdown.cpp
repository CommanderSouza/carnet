#include "check.h"
#include "markdown.h"

#include <cstdlib>
#include <pango/pango.h>

using namespace carnet::md;

int main() {
  const Colors colors{"#ffffff", "#888888", "#aaaaff", "#ffaa66", "#66ffaa", "#444400"};
  const auto text = "---\ntags:\n  - home\n  - list\nstatus: draft\n---\n# Title\n\nSome **bold** and [[Other Note|alias]].\n"
                    "- [ ] open task\n- [x] done task\n  - nested\n1. first\n\n> [!warning] Careful\n> body\n\n"
                    "```fish\necho hi\n```\n| a | b |\n|---|---|\n| 1 | 2 |\n---\n#tag here\n";
  const auto blocks = parse(text, colors);
  check(blocks.size() >= 11, "block count");
  check(blocks[0].kind == Block::Kind::Properties && blocks[0].properties.size() == 2, "frontmatter keys");
  check(blocks[0].properties[0].second == "home, list", "yaml list value");
  check(blocks[1].kind == Block::Kind::Heading && blocks[1].level == 1, "heading");
  const auto& paragraph = blocks[2];
  check(paragraph.kind == Block::Kind::Paragraph && paragraph.runs.size() == 3, "paragraph runs");
  check(paragraph.runs[0].markup.find("<b>bold</b>") != std::string::npos, "bold markup");
  check(paragraph.runs[1].kind == Run::Kind::WikiLink && paragraph.runs[1].target == "Other Note"
            && paragraph.runs[1].markup == "alias", "wikilink with alias");
  check(blocks[3].task == 0 && blocks[4].task == 1 && blocks[5].level == 1, "tasks and nesting");
  check(blocks[6].marker == "1.", "ordered list");
  check(blocks[7].kind == Block::Kind::Callout && blocks[7].marker == "warning" && blocks[7].title == "Careful",
        "callout");
  check(blocks[8].kind == Block::Kind::Code && blocks[8].title == "fish" && blocks[8].code == "echo hi", "code");
  check(blocks[9].kind == Block::Kind::Table && blocks[9].rows.size() == 2, "table");
  check(blocks[10].kind == Block::Kind::Rule, "rule");
  check(blocks[11].runs[0].kind == Run::Kind::Tag && blocks[11].runs[0].target == "tag", "tag");

  const auto continued = parse("- [ ] buy\n  more text\n- next\n", colors);
  check(continued.size() == 2 && continued[0].code == "buy\nmore text", "list item continuation");
  const auto heading = parseInline("[[Note#Part]]", colors);
  check(heading[0].markup == "Note › Part" && heading[0].target == "Note", "heading link label");
  check(parseInline("a < b & c", colors)[0].markup == "a &lt; b &amp; c", "escaping");

  const auto toggled = toggleTask(text, 9);
  check(toggled.find("- [x] open task") != std::string::npos, "toggle on");
  check(toggleTask(toggled, 9).find("- [ ] open task") != std::string::npos, "toggle off");

  const auto [words, characters] = counts("---\na: b\n---\nhello wide world");
  check(words == 3 && characters == 16, "counts skip frontmatter");

  const auto marked = highlight("# H\ntext [[L]]", colors);
  check(marked.find("<span foreground=\"#aaaaff\"># H</span>") != std::string::npos, "heading colour");
  check(marked.find("[[L]]</span>") != std::string::npos, "link colour");
  // Live preview: same characters, markers hidden away from the caret, raw on its line.
  const auto source = std::string("# Title\nSome **bold** [[Note|alias]]\n- [ ] task\n");
  const auto live = livePreview(source, colors, 99, 99);
  const auto plain = [](const std::string& markup) {
    char* text = nullptr;
    pango_parse_markup(markup.c_str(), -1, 0, nullptr, &text, nullptr, nullptr);
    std::string out = text ? text : "<invalid>";
    g_free(text);
    return out;
  };
  check(plain(live) == source, "live preview keeps every character");
  check(live.find("size=\"170%\"") != std::string::npos, "heading is larger");
  check(live.find("<span size=\"1%\" fgalpha=\"1%\">**</span>") != std::string::npos, "bold markers hidden");
  check(plain(livePreview(source, colors, 1, 1)) == source, "caret line keeps every character");
  check(livePreview(source, colors, 1, 1).find("fgalpha=\"1%\">**") == std::string::npos, "caret line shows markers");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
