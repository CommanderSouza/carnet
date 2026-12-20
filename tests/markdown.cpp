#include "check.h"
#include "markdown.h"

#include <cstdlib>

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

  const std::string_view note = "# H\ntext [[L]]";
  const auto marked = highlight(note, colors, 0, note.size());
  check(marked.find("<span foreground=\"#aaaaff\"># H</span>") != std::string::npos, "heading colour");
  check(marked.find("[[L]]</span>") != std::string::npos, "link colour");
  // The editor asks only for the rows on screen, which may start and end mid-line.
  const std::string_view line = "see [[Link]] & more";
  check(highlight(line, colors, 6, 19) == "<span foreground=\"#aaaaff\">Link]]</span> &amp; more", "range cuts a run");
  check(highlight(line, colors, 0, 3) == "see", "range before any run");
  const std::string_view fenced = "```\n# not a heading\n```\n# H";
  const auto inside = highlight(fenced, colors, 4, 19);
  check(inside.find("<span foreground=\"" + colors.code + "\"># not a heading</span>") == 0, "fence state before range");
  check(highlight(fenced, colors, 24, 27).find("#aaaaff") != std::string::npos, "heading after fence");
  check(highlight("---\na: b\n---\nx", colors, 4, 8).find(colors.muted) != std::string::npos, "frontmatter in range");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
