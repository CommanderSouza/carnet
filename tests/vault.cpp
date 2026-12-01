#include "check.h"
#include "vault.h"

#include <cstdlib>
#include <filesystem>
#include <glib.h>

using namespace carnet;
namespace fs = std::filesystem;

int main() {
  gchar* dir = g_dir_make_tmp("carnet-vault-XXXXXX", nullptr);
  const fs::path root(dir);
  g_free(dir);
  Vault vault(root);
  vault.write("Network/WiFi.md", "see [[Address]]");
  vault.write("Address.md", "home");
  vault.write("b note.md", "links [[address]] and [[Missing]]");
  vault.write("Untitled.canvas", "{}");
  vault.write(".obsidian/app.json", "{}");
  vault.scan();
  const auto& entries = vault.entries();
  check(entries.size() == 5, "hidden folders skipped");
  check(entries[0].folder && entries[0].path == "Network", "folders first");
  check(entries[1].path == "Network/WiFi.md" && entries[1].depth == 1 && entries[1].name == "WiFi", "nested note");
  check(entries[2].name == "Address" && entries[3].name == "b note", "files sorted by name");
  check(entries[4].kind == "canvas", "canvas kind");

  check(vault.resolve("Address") == "Address.md", "resolve by name");
  check(vault.resolve("Network/WiFi") == "Network/WiFi.md", "resolve by path");
  check(!vault.resolve("Missing"), "missing link");
  check(vault.backlinks("Address.md").size() == 2, "backlinks, case-insensitive");
  check(vault.search("HOME").size() == 1 && vault.search("HOME")[0].line == 1, "search");
  check(vault.match("wi").front() == "Network/WiFi.md", "quick switcher");

  const auto created = vault.createNote("", "Untitled");
  check(created == "Untitled.md" && vault.createNote("", "Untitled") == "Untitled 1.md", "unique names");
  check(vault.rename("Untitled.md", "Renamed") == "Renamed.md" && vault.exists("Renamed.md"), "rename");
  vault.trash("Renamed.md");
  check(!vault.exists("Renamed.md") && vault.exists(".trash/Renamed.md"), "trash");

  vault.write(".obsidian/bookmarks.json",
              R"({"items":[{"type":"group","title":"G","items":[{"type":"file","path":"Address.md"}]}],"x":1})");
  check(vault.bookmarked("Address.md"), "bookmark inside a group");
  vault.setBookmarked("b note.md", true);
  check(vault.bookmarked("b note.md") && vault.bookmarks().size() == 2, "add bookmark");
  check(vault.read(".obsidian/bookmarks.json").find("\"x\" : 1") != std::string::npos, "unknown fields kept");
  vault.setBookmarked("b note.md", false);
  check(!vault.bookmarked("b note.md") && vault.bookmarked("Address.md"), "remove bookmark only");

  check(formatMoment("YYYY-MM-DD dddd [week]", 2026, 12, 1, 2) == "2026-12-01 Tuesday week", "moment format");
  vault.write(".obsidian/daily-notes.json", R"({"folder":"Daily/","format":"YYYY"})");
  const auto daily = vault.dailyNote();
  check(daily.starts_with("Daily/") && vault.exists(daily), "daily note");

  const auto before = vault.fingerprint();
  vault.write("Address.md", "home, changed");
  check(vault.fingerprint() != before, "fingerprint notices changes");
  fs::remove_all(root);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
