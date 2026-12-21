#pragma once

#include "vault.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// Pictures in notes, kept the way Obsidian keeps them, so a vault stays the same in Obsidian,
// Carnet and Carnet for Android: the file goes in the vault's attachment folder and the note
// embeds it with Obsidian's link style. Settings come from the vault's .obsidian/app.json.
namespace carnet::attach {

// The folder new pictures go to when the vault's app.json does not say: "Images" at the vault's
// top, made on first use. (Obsidian's own default is the top level; set it explicitly as "/".)
inline constexpr std::string_view defaultFolder = "Images";

struct Settings {
  // Obsidian's "Default location for new attachments": "/" the vault's top level, "./" the note's
  // folder, "./name" a folder beside the note, "name" a vault folder. Unset in app.json: Images.
  std::string folder{defaultFolder};
  bool markdownLinks = false;          // "Use [[Wikilinks]]" turned off
  std::string linkFormat = "shortest"; // "New link format": shortest, relative or absolute
};

// A width and optional height in pixels, from "300" or "300x200".
struct Size {
  int width = 0;
  int height = 0;
};

Settings readSettings(const Vault& vault);
// png, jpg, jpeg, gif, webp, bmp, svg and avif, as Obsidian lists its image formats.
bool isImage(std::string_view path);
// "png" for PNG bytes, ... decided by the bytes, never a name; "" if they are no picture.
std::string sniff(std::string_view bytes);
std::optional<Size> parseSize(std::string_view text);

// The vault folder ("" for the top level) where a picture added to `note` goes.
std::string folderFor(const Settings& settings, std::string_view note);
// "Pasted image 20261221093015.png", the name Obsidian gives a pasted picture.
std::string pastedName(std::string_view extension);
// A free path for `fileName` in `folder`: "a.png", or "a 1.png", "a 2.png", ... if taken.
std::string freePath(const Vault& vault, std::string_view folder, std::string_view fileName);

// Saves `bytes` as a new picture for `note` and returns its vault path. The vault is rescanned.
std::string store(Vault& vault, const Settings& settings, std::string_view note, std::string_view fileName,
                  std::string_view bytes);
// Brings a picture file into the vault for `note`: a file already inside the vault is used where it
// is, like Obsidian; others are copied to the attachment folder under their own name. Throws.
std::string bringIn(Vault& vault, const Settings& settings, std::string_view note, const std::filesystem::path& file);

// The embed to type for `file` in `note`: "![[name.png]]" or "![](name.png)", by the settings.
std::string embed(const Vault& vault, const Settings& settings, std::string_view note, std::string_view file);
// Percent-encoding for a Markdown link destination (spaces become %20), and back.
std::string encode(std::string_view path);
std::string decode(std::string_view path);
// Finds the file an image embed points at, relative to the note first, then from the vault's top,
// then by file name anywhere. Never outside the vault; web addresses give nothing.
std::optional<std::string> resolve(const Vault& vault, std::string_view note, std::string_view target);

} // namespace carnet::attach
