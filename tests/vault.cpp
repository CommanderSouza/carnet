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
  check(vault.move("Renamed.md", "Network") == "Network/Renamed.md" && vault.exists("Network/Renamed.md")
            && !vault.exists("Renamed.md"), "move into a folder");
  check(vault.move("Network/Renamed.md", "") == "Renamed.md" && vault.exists("Renamed.md"), "move to the top level");
  vault.write("Network/Inner/x.md", "x");
  bool refused = false;
  try {
    vault.move("Network", "Network/Inner");
  } catch (const std::exception&) {
    refused = true;
  }
  check(refused && vault.exists("Network/Inner/x.md"), "a folder cannot go inside itself");
  vault.write("Network/Renamed.md", "clash");
  refused = false;
  try {
    vault.move("Renamed.md", "Network");
  } catch (const std::exception&) {
    refused = true;
  }
  check(refused && vault.read("Network/Renamed.md") == "clash", "move refuses a taken name");
  vault.trash("Network/Renamed.md");
  vault.trash("Network/Inner");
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


  const auto before = vault.fingerprint();
  vault.write("Address.md", "home, changed");
  check(vault.fingerprint() != before, "fingerprint notices changes");
  // Files other than notes link by their full name from anywhere, like Obsidian's attachments.
  vault.write("Lists/games.tsv", "title\tstore\n");
  vault.write("Play.md", "see [[GAMES.tsv]]");
  vault.scan();
  check(vault.resolve("games.tsv") == "Lists/games.tsv", "file resolved by its full name");
  check(!vault.resolve("games"), "a file is not found without its extension");
  check(vault.backlinks("Lists/games.tsv") == std::vector<std::string>{"Play.md"}, "backlink to a table");
  fs::remove_all(root);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
