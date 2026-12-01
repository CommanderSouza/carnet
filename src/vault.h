#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// A vault is a folder of Markdown notes, laid out exactly as Obsidian keeps it, so the
// same folder works in both. Paths are relative to the vault root, with '/' separators.
namespace carnet {

struct Entry {
  std::string path; // "ToDo Lists/Tasks.md"
  std::string name; // "Tasks" (notes lose .md; other files keep their extension)
  bool folder = false;
  int depth = 0;
  std::string kind; // "", "canvas", "base", "pdf", ... for non-Markdown files
};

struct SearchHit {
  std::string path;
  int line = 0;          // 1-based
  std::string text;      // the matching line, trimmed
};

struct Bookmark {
  std::string type;  // "file", "folder", "search", ... (Obsidian's types)
  std::string path;  // for files and folders
  std::string title; // optional custom title
  std::string query; // for searches
};

// "Notes" for "/home/me/Notes".
std::string vaultName(const std::filesystem::path& root);
// "Tasks" for "ToDo Lists/Tasks.md".
std::string noteName(std::string_view path);
// Vaults Obsidian knows about, from ~/.config/obsidian/obsidian.json.
std::vector<std::filesystem::path> obsidianVaults();

class Vault {
public:
  explicit Vault(std::filesystem::path root);

  const std::filesystem::path& root() const noexcept { return m_root; }
  std::string name() const { return vaultName(m_root); }

  // Rescans the folder. Hidden entries (.obsidian, .trash, ...) are skipped. Folders come
  // first, then files, each sorted by name the way Obsidian sorts them (case-insensitive).
  void scan();
  const std::vector<Entry>& entries() const noexcept { return m_entries; }
  // A cheap fingerprint of names, sizes and times, to notice changes made by other apps.
  std::uint64_t fingerprint() const;

  std::filesystem::path absolute(std::string_view path) const;
  bool exists(std::string_view path) const;
  std::string read(std::string_view path) const; // throws std::runtime_error
  void write(std::string_view path, std::string_view text) const; // atomic; throws
  std::int64_t modified(std::string_view path) const; // ns since epoch, 0 if missing

  // Creates "Untitled.md", "Untitled 1.md", ... in `folder` and returns its path.
  std::string createNote(std::string_view folder, std::string_view base = "Untitled",
                         std::string_view text = "") const;
  std::string createFolder(std::string_view parent, std::string_view base = "Untitled") const;
  // Renames a note or folder in place; returns the new path. Throws if the name is taken.
  std::string rename(std::string_view path, std::string_view newName) const;
  // Moves to the vault's .trash folder, like Obsidian's "Move to Obsidian trash".
  void trash(std::string_view path) const;

  // Resolves a [[wikilink]] target ("Tasks", "ToDo Lists/Tasks", "Tasks.md") to a path,
  // the way Obsidian does: exact path first, then the note with that name anywhere.
  std::optional<std::string> resolve(std::string_view target) const;
  // Notes that link to `path`.
  std::vector<std::string> backlinks(std::string_view path) const;
  // Case-insensitive search over note names and contents.
  std::vector<SearchHit> search(std::string_view query, std::size_t limit = 200) const;
  // Note paths ranked for the quick switcher: name matches first, then path matches.
  std::vector<std::string> match(std::string_view query, std::size_t limit = 50) const;

  // Obsidian's bookmarks file (.obsidian/bookmarks.json), kept in Obsidian's format.
  std::vector<Bookmark> bookmarks() const;
  bool bookmarked(std::string_view path) const;
  void setBookmarked(std::string_view path, bool on) const;

  // Today's daily note path per .obsidian/daily-notes.json (folder and format), creating
  // it from the configured template when missing.
  std::string dailyNote() const;

private:
  std::filesystem::path m_root;
  std::vector<Entry> m_entries;
};

// Formats a date with Moment.js tokens (YYYY, MM, DD, ddd, dddd, MMM, MMMM, ...), which is
// what Obsidian's daily note format uses.
std::string formatMoment(std::string_view format, int year, int month, int day, int weekday);

} // namespace carnet
