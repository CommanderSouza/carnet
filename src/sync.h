#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Two-way sync of a vault with a WebDAV folder (Nextcloud and others), on the same model as
// the Obsidian Nextcloud Sync plugin: each file is compared by its SHA-256 hash on this side
// and its ETag on the server against the last sync, so both stay in step through the server.
namespace carnet::sync {

struct RemoteFile {
  std::string path; // relative to the synced folder, '/' separators
  std::string etag;
  std::int64_t size = 0;
};

// The server side. Methods throw std::runtime_error on failure.
class Remote {
public:
  virtual ~Remote() = default;
  // Every file below the folder; hidden folders are skipped.
  virtual std::vector<RemoteFile> list() = 0;
  virtual std::string get(const std::string& path, std::string& etag) = 0;
  // Creates or replaces a file and returns its new ETag. `ifMatch` guards a replace against a
  // change made meanwhile; empty means create only if absent.
  virtual std::string put(const std::string& path, std::string_view data, const std::string& ifMatch) = 0;
  virtual void remove(const std::string& path, const std::string& ifMatch) = 0;
};

// WebDAV over libcurl. `url` is the folder, for Nextcloud like
// https://cloud.example/remote.php/dav/files/USER/Notes
class WebDav final : public Remote {
public:
  WebDav(std::string url, std::string user, std::string password);
  std::vector<RemoteFile> list() override;
  std::string get(const std::string& path, std::string& etag) override;
  std::string put(const std::string& path, std::string_view data, const std::string& ifMatch) override;
  void remove(const std::string& path, const std::string& ifMatch) override;

private:
  struct Response {
    long status = 0;
    std::string body;
    std::string etag;
  };
  Response request(const std::string& method, const std::string& path, std::string_view body,
                   const std::vector<std::string>& headers);
  std::string urlFor(const std::string& path) const;
  void makeFolders(const std::string& path);
  std::string m_url;     // ends with '/'
  std::string m_prefix;  // the URL's path part, decoded, to make hrefs relative
  std::string m_user;
  std::string m_password;
};

struct Report {
  int uploaded = 0;
  int downloaded = 0;
  int deletedHere = 0;
  int deletedThere = 0;
  int merged = 0;
  int conflicts = 0; // remote copies kept beside the local file
  std::string error; // empty on success
};

// Files Carnet syncs: not inside hidden folders (.obsidian, .trash, ...), not hidden themselves.
bool syncable(std::string_view path);
std::string sha256(std::string_view data);
// Three-way merge of text by lines. nullopt when both sides changed the same lines differently.
std::optional<std::string> merge3(std::string_view base, std::string_view local, std::string_view remote);
// "Note (conflict 2026-12-01 1530).md" beside "Note.md".
std::string conflictName(std::string_view path);

// One sync run. `state` is a folder Carnet keeps for this vault and server (hashes, ETags and
// the last synced text of each note, for merging). Deletes more than a quarter of the files
// (and more than 5) only when `allowMassDelete` is set; otherwise it stops with an error.
Report run(const std::filesystem::path& vault, const std::filesystem::path& state, Remote& remote,
           bool allowMassDelete = false);

} // namespace carnet::sync
