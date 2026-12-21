#include "attachments.h"
#include "check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glib.h>

using namespace carnet;
using namespace std::literals;
namespace fs = std::filesystem;

int main() {
  gchar* dir = g_dir_make_tmp("carnet-attach-XXXXXX", nullptr);
  const fs::path root(dir);
  g_free(dir);
  Vault vault(root);
  vault.write("Daily/Today.md", "x");
  vault.scan();

  // With no app.json, pictures go to Images at the vault's top; links keep Obsidian's defaults.
  auto settings = attach::readSettings(vault);
  check(settings.folder == "Images" && !settings.markdownLinks && settings.linkFormat == "shortest", "defaults");
  const auto pasted = attach::store(vault, settings, "Daily/Today.md", "Pasted image 0.png", "\x89PNG\r\n\x1a\n");
  check(pasted == "Images/Pasted image 0.png" && fs::is_regular_file(root / "Images" / "Pasted image 0.png"),
        "Images made on first use");
  check(attach::embed(vault, settings, "Daily/Today.md", pasted) == "![[Pasted image 0.png]]", "embedded by name");
  check(attach::resolve(vault, "Daily/Today.md", "Pasted image 0.png") == pasted, "wikilink found in Images");
  check(attach::embed(vault, {.markdownLinks = true}, "Daily/Today.md", pasted) == "![](Pasted%20image%200.png)"
            && attach::resolve(vault, "Daily/Today.md", "Pasted%20image%200.png") == pasted,
        "markdown link found in Images");
  check(attach::embed(vault, {.markdownLinks = true, .linkFormat = "relative"}, "Daily/Today.md", pasted)
            == "![](../Images/Pasted%20image%200.png)"
            && attach::resolve(vault, "Daily/Today.md", "../Images/Pasted%20image%200.png") == pasted,
        "relative markdown link to Images");
  vault.write(".obsidian/app.json", R"({"useMarkdownLinks":false})");
  check(attach::readSettings(vault).folder == "Images", "app.json without the key keeps Images");
  vault.write(".obsidian/app.json", R"({"attachmentFolderPath":"/"})");
  check(attach::readSettings(vault).folder == "/", "an explicit top level is kept");
  check(attach::store(vault, attach::readSettings(vault), "Daily/Today.md", "top.png", "x") == "top.png",
        "explicit top level stores at the top");
  vault.write(".obsidian/app.json",
              R"({"attachmentFolderPath":"./assets","useMarkdownLinks":true,"newLinkFormat":"relative"})");
  settings = attach::readSettings(vault);
  check(settings.folder == "./assets" && settings.markdownLinks && settings.linkFormat == "relative", "app.json read");

  check(attach::folderFor({.folder = "/"}, "Daily/Today.md").empty(), "vault folder");
  check(attach::folderFor({.folder = "./"}, "Daily/Today.md") == "Daily", "same folder as the note");
  check(attach::folderFor({.folder = "./"}, "Top.md").empty(), "same folder, top level");
  check(attach::folderFor({.folder = "./assets"}, "Daily/Today.md") == "Daily/assets", "subfolder beside the note");
  check(attach::folderFor({.folder = "Attachments"}, "Daily/Today.md") == "Attachments", "a vault folder");
  check(attach::folderFor({.folder = "../outside"}, "Today.md").empty(), "never outside the vault");

  check(attach::isImage("a/B.PNG") && attach::isImage("x.webp") && !attach::isImage("x.md") && !attach::isImage("png"),
        "image extensions");
  check(attach::sniff("\x89PNG\r\n\x1a\nrest") == "png" && attach::sniff("\xff\xd8\xff\xe0") == "jpg"
            && attach::sniff("GIF89a..") == "gif" && attach::sniff("RIFF\x10\0\0\0WEBPVP8 "sv) == "webp"
            && attach::sniff("  <svg xmlns='x'/>") == "svg" && attach::sniff("hello").empty(), "picture bytes");
  check(attach::pastedName("png").starts_with("Pasted image 20") && attach::pastedName("png").size() == 31,
        "pasted name like Obsidian's");
  const auto size = attach::parseSize("300x200");
  check(size && size->width == 300 && size->height == 200 && attach::parseSize("40")->height == 0
            && !attach::parseSize("a cat") && !attach::parseSize("0") && !attach::parseSize("12x"), "sizes");

  // Stored pictures get free names; the note embeds them in the vault's link style.
  const auto first = attach::store(vault, settings, "Daily/Today.md", "Pasted image 1.png", "\x89PNG\r\n\x1a\n");
  const auto second = attach::store(vault, settings, "Daily/Today.md", "Pasted image 1.png", "\x89PNG\r\n\x1a\n");
  check(first == "Daily/assets/Pasted image 1.png" && second == "Daily/assets/Pasted image 1 1.png", "free names");
  check(attach::embed(vault, settings, "Daily/Today.md", first) == "![](assets/Pasted%20image%201.png)",
        "relative markdown link");
  check(attach::embed(vault, {}, "Daily/Today.md", first) == "![[Pasted image 1.png]]", "shortest wikilink");
  check(attach::embed(vault, {.linkFormat = "absolute"}, "Daily/Today.md", first)
            == "![[Daily/assets/Pasted image 1.png]]", "absolute wikilink");
  vault.write("Other/Pasted image 1.png", "x");
  vault.scan();
  check(attach::embed(vault, {}, "Daily/Today.md", first) == "![[Daily/assets/Pasted image 1.png]]",
        "a shared name needs the path");
  check(attach::store(vault, {}, "Top.md", "a:b?.png", "x") == "Images/a-b-.png", "unsafe characters replaced");

  check(attach::resolve(vault, "Daily/Today.md", "assets/Pasted%20image%201.png") == first, "relative to the note");
  check(attach::resolve(vault, "Daily/Today.md", "<Daily/assets/Pasted image 1.png>") == first, "from the vault top");
  check(attach::resolve(vault, "Top.md", "Pasted image 1 1.png") == second, "by name anywhere");
  check(!attach::resolve(vault, "Daily/Today.md", "../../etc/passwd"), "never outside the vault");
  check(!attach::resolve(vault, "Top.md", "https://example.com/a.png"), "web pictures are not fetched");
  check(attach::encode("a b(1)#.png") == "a%20b%281%29%23.png" && attach::decode("a%20b%281%29.png") == "a b(1).png",
        "percent-encoding");

  // A file from outside is copied in under its own name; one inside the vault is linked where it is.
  const auto outside = root.parent_path() / (root.filename().string() + "-photo.jpg");
  std::ofstream(outside, std::ios::binary) << "\xff\xd8\xff";
  check(attach::bringIn(vault, settings, "Top.md", outside) == "assets/" + outside.filename().string(), "copied in");
  check(attach::bringIn(vault, settings, "Top.md", vault.absolute(second)) == second, "linked in place");
  fs::remove(outside);

  fs::remove_all(root);
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
