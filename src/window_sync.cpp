#include "window.h"

#include "core/deferred_call.h"
#include "sync.h"
#include "ui/builders.h"

#include <glib.h>
#include <json-glib/json-glib.h>
#include <libsecret/secret.h>

#include <chrono>
#include <ctime>
#include <format>

namespace fs = std::filesystem;

namespace carnet {
namespace {

const SecretSchema* passwordSchema() {
  static const SecretSchema schema = {
      "local.carnet.Sync", SECRET_SCHEMA_NONE,
      {{"url", SECRET_SCHEMA_ATTRIBUTE_STRING}, {"user", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
      0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
  return &schema;
}

fs::path syncSettingsFile() {
  return fs::path(g_get_user_state_dir()) / "carnet/sync.json";
}

std::string clock() {
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
  localtime_r(&now, &local);
  return std::format("{:02}:{:02}", local.tm_hour, local.tm_min);
}

} // namespace

void Window::loadSyncSettings() {
  m_syncUrl.clear();
  m_syncUser.clear();
  m_syncPassword.clear();
  m_syncEnabled = false;
  m_syncStatus.clear();
  // Per vault: the folder it syncs with, the user, and whether sync is on.
  JsonParser* parser = json_parser_new();
  if (json_parser_load_from_file(parser, syncSettingsFile().c_str(), nullptr)) {
    JsonNode* root = json_parser_get_root(parser);
    JsonObject* object = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : nullptr;
    const auto key = m_vault->root().string();
    if (object && json_object_has_member(object, key.c_str())) {
      JsonObject* entry = json_object_get_object_member(object, key.c_str());
      m_syncUrl = json_object_get_string_member_with_default(entry, "url", "");
      m_syncUser = json_object_get_string_member_with_default(entry, "user", "");
      m_syncEnabled = json_object_get_boolean_member_with_default(entry, "enabled", false);
    }
  }
  g_object_unref(parser);
  if (!m_syncUrl.empty() && !m_syncUser.empty()) {
    gchar* password = secret_password_lookup_sync(passwordSchema(), nullptr, nullptr, "url", m_syncUrl.c_str(),
                                                  "user", m_syncUser.c_str(), nullptr);
    if (password) {
      m_syncPassword = password;
      secret_password_free(password);
    }
  }
}

void Window::storePassword() {
  // Settings: the address, user and switch in a small file; the password only in the keyring.
  JsonObject* object = json_object_new();
  JsonParser* parser = json_parser_new();
  if (json_parser_load_from_file(parser, syncSettingsFile().c_str(), nullptr)) {
    JsonNode* root = json_parser_get_root(parser);
    if (root && JSON_NODE_HOLDS_OBJECT(root)) {
      JsonObject* old = json_node_get_object(root);
      GList* members = json_object_get_members(old);
      for (GList* it = members; it; it = it->next) {
        const char* name = static_cast<const char*>(it->data);
        json_object_set_member(object, name, json_node_copy(json_object_get_member(old, name)));
      }
      g_list_free(members);
    }
  }
  g_object_unref(parser);
  JsonObject* entry = json_object_new();
  json_object_set_string_member(entry, "url", m_syncUrl.c_str());
  json_object_set_string_member(entry, "user", m_syncUser.c_str());
  json_object_set_boolean_member(entry, "enabled", m_syncEnabled);
  json_object_set_object_member(object, m_vault->root().c_str(), entry);
  JsonNode* root = json_node_new(JSON_NODE_OBJECT);
  json_node_take_object(root, object);
  JsonGenerator* generator = json_generator_new();
  json_generator_set_pretty(generator, TRUE);
  json_generator_set_root(generator, root);
  gsize length = 0;
  gchar* text = json_generator_to_data(generator, &length);
  g_mkdir_with_parents(syncSettingsFile().parent_path().c_str(), 0700);
  g_file_set_contents_full(syncSettingsFile().c_str(), text, static_cast<gssize>(length), G_FILE_SET_CONTENTS_CONSISTENT,
                           0600, nullptr);
  g_free(text);
  g_object_unref(generator);
  json_node_unref(root);
  if (m_syncPasswordDirty && !m_syncUrl.empty() && !m_syncUser.empty()) {
    GError* error = nullptr;
    secret_password_store_sync(passwordSchema(), SECRET_COLLECTION_DEFAULT,
                               std::format("Carnet sync ({})", m_syncUser).c_str(), m_syncPassword.c_str(), nullptr,
                               &error, "url", m_syncUrl.c_str(), "user", m_syncUser.c_str(), nullptr);
    if (error) {
      showNotice(std::format("The password could not be saved in the keyring: {}", error->message), true);
      g_clear_error(&error);
    }
    m_syncPasswordDirty = false;
  }
}

void Window::scheduleSync(int seconds) {
  if (m_syncEnabled && !m_syncUrl.empty()) {
    m_syncTimer.start(std::chrono::seconds(seconds), [this] { startSync(); });
  }
}

void Window::startSync(bool force) {
  if (!m_vault || m_syncUrl.empty() || (!m_syncEnabled && !force)) {
    return;
  }
  if (m_syncRunning) {
    m_syncAgain = true;
    return;
  }
  saveNow();
  m_syncRunning = true;
  m_syncStatus = "Syncing…";
  if (m_syncStatusLabel) {
    m_syncStatusLabel->setText(m_syncStatus);
  }
  updateStatus();
  const auto vault = m_vault->root();
  const auto state = fs::path(g_get_user_state_dir()) / "carnet/sync"
                     / sync::sha256(vault.string() + "\n" + m_syncUrl).substr(0, 16);
  if (m_syncWorker.joinable()) {
    m_syncWorker.join();
  }
  const bool allowMassDelete = std::exchange(m_syncForce, false) || force;
  m_syncWorker = std::jthread([this, lifetime = std::weak_ptr<int>(m_lifetime), vault, state, url = m_syncUrl,
                               user = m_syncUser, password = m_syncPassword, allowMassDelete] {
    sync::WebDav remote(url, user, password);
    const auto report = sync::run(vault, state, remote, allowMassDelete);
    std::string summary;
    const int changes = report.uploaded + report.downloaded + report.deletedHere + report.deletedThere;
    summary = report.error.empty() ? std::format("Synced {}", clock()) : std::string("Sync failed");
    if (report.conflicts > 0) {
      summary += std::format(" · {} conflict cop{}", report.conflicts, report.conflicts == 1 ? "y" : "ies");
    }
    (void)changes;
    auto* deliver = new std::function<void()>([this, lifetime, summary, error = report.error] {
      if (!lifetime.expired()) {
        finishSync(summary, error);
      }
    });
    g_idle_add_full(G_PRIORITY_DEFAULT, +[](gpointer data) -> gboolean {
      (*static_cast<std::function<void()>*>(data))();
      return G_SOURCE_REMOVE;
    }, deliver, +[](gpointer data) { delete static_cast<std::function<void()>*>(data); });
  });
}

void Window::finishSync(std::string status, std::string error) {
  m_syncRunning = false;
  m_syncStatus = std::move(status);
  if (!error.empty()) {
    showNotice(error, true);
  }
  if (m_syncStatusLabel) {
    m_syncStatusLabel->setText(error.empty() ? m_syncStatus : m_syncStatus + ": " + error);
  }
  // Downloads show up as outside changes: reload what came in, without syncing again for it.
  m_syncJustFinished = true;
  pollChanges();
  m_syncJustFinished = false;
  updateStatus();
  if (std::exchange(m_syncAgain, false)) {
    scheduleSync(2);
  }
}

std::string Window::statusText(const std::string& counts) const {
  if (m_syncStatus.empty()) {
    return counts;
  }
  return counts.empty() ? m_syncStatus : m_syncStatus + "    " + counts;
}

} // namespace carnet
