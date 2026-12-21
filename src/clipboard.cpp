#include "clipboard.h"

#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <utility>
#include <chrono>
#include <fcntl.h>
#include <gio/gio.h>
#include <memory>
#include <poll.h>
#include <unistd.h>

namespace carnet {
namespace {

constexpr std::size_t maxClipboardBytes = 64U * 1024 * 1024; // plenty for pasted text
constexpr std::size_t maxPictureBytes = 100U * 1024 * 1024;
constexpr std::array mimeTypes{"text/plain", "UTF8_STRING", "text/plain;charset=utf-8"};
using Clock = std::chrono::steady_clock;
using PasteCallback = std::function<void(std::optional<std::string>)>;

struct Transfer {
  int fd;
  std::string text;
  bool binary = false; // a picture: any bytes, a larger limit
  ~Transfer() { close(fd); }
};

// Image types, best first: PNG keeps a copied picture exactly.
constexpr std::array imageTypes{"image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp", "image/svg+xml",
                                "image/avif"};

// Local files from a text/uri-list ("file:///home/me/a%20b.png" lines; # starts a comment).
std::vector<std::string> filesOf(std::string_view list) {
  std::vector<std::string> files;
  while (!list.empty()) {
    const auto end = std::min(list.find('\n'), list.size());
    auto line = list.substr(0, end);
    list.remove_prefix(std::min(end + 1, list.size()));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
      line.remove_suffix(1);
    }
    if (line.empty() || line.front() == '#') {
      continue;
    }
    if (char* path = g_filename_from_uri(std::string(line).c_str(), nullptr, nullptr)) {
      files.emplace_back(path);
      g_free(path);
    }
  }
  return files;
}

bool waitFor(int fd, short event, Clock::time_point deadline) {
  while (Clock::now() < deadline) {
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    pollfd pollEvent{fd, event, 0};
    const int ready = poll(&pollEvent, 1, static_cast<int>(remaining.count()));
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    return ready > 0 && (pollEvent.revents & (event | POLLHUP));
  }
  return false;
}

void readSelection(GTask* task, gpointer, gpointer data, GCancellable*) {
  auto& transfer = *static_cast<Transfer*>(data);
  const auto deadline = Clock::now() + std::chrono::seconds(3);
  std::array<char, 4096> buffer;
  while (waitFor(transfer.fd, POLLIN, deadline)) {
    const auto count = read(transfer.fd, buffer.data(), buffer.size());
    if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
      continue;
    }
    if (count < 0 || transfer.text.size() + static_cast<std::size_t>(count) > (transfer.binary ? maxPictureBytes : maxClipboardBytes)) {
      break;
    }
    if (count == 0) {
      g_task_return_boolean(task, transfer.binary || g_utf8_validate(transfer.text.data(), transfer.text.size(), nullptr));
      return;
    }
    transfer.text.append(buffer.data(), static_cast<std::size_t>(count));
  }
  g_task_return_boolean(task, false);
}

void writeSelection(GTask* task, gpointer, gpointer data, GCancellable*) {
  auto& transfer = *static_cast<Transfer*>(data);
  std::string_view bytes = transfer.text;
  const auto deadline = Clock::now() + std::chrono::seconds(3);
  while (!bytes.empty() && waitFor(transfer.fd, POLLOUT, deadline)) {
    const auto count = write(transfer.fd, bytes.data(), bytes.size());
    if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    bytes.remove_prefix(static_cast<std::size_t>(count));
  }
  g_task_return_boolean(task, bytes.empty());
}
} // namespace

void Clipboard::onGlobal(wl_registry* registry, std::uint32_t name, std::string_view interface, std::uint32_t version) {
  if (interface == wl_data_device_manager_interface.name && !m_manager) {
    // Version 3 for drops: the window says it takes a copy, and finishes the drop.
    m_version = std::min<std::uint32_t>(version, 3);
    m_manager = static_cast<wl_data_device_manager*>(wl_registry_bind(registry, name, &wl_data_device_manager_interface, m_version));
  }
}

void Clipboard::start() {
  if (!m_manager || !m_connection.seat()) {
    return;
  }
  static constexpr wl_data_offer_listener offerListener{
    .offer = +[](void* data, wl_data_offer* offer, const char* mime) {
      auto& types = static_cast<Clipboard*>(data)->m_offers.at(offer);
      const std::string_view type(mime);
      for (std::size_t i = 0; i < mimeTypes.size(); ++i) {
        if (type == mimeTypes[i]) {
          types.text = std::max(types.text, static_cast<int>(i));
        }
      }
      for (const char* image : imageTypes) {
        // The first in our order wins, whatever order the source lists them in.
        if (type == image && (types.image.empty()
                              || std::ranges::find(imageTypes, type) < std::ranges::find(imageTypes, types.image))) {
          types.image = image;
        }
      }
      types.uris = types.uris || type == "text/uri-list";
    },
    .source_actions = +[](void*, wl_data_offer*, std::uint32_t) {},
    .action = +[](void*, wl_data_offer*, std::uint32_t) {},
  };
  static constexpr wl_data_device_listener deviceListener{
    .data_offer = +[](void* data, wl_data_device*, wl_data_offer* offer) {
      auto* self = static_cast<Clipboard*>(data);
      self->m_offers.emplace(offer, Offer{});
      wl_data_offer_add_listener(offer, &offerListener, self);
    },
    .enter = +[](void* data, wl_data_device*, std::uint32_t serial, wl_surface*, wl_fixed_t x, wl_fixed_t y,
                 wl_data_offer* offer) {
      auto* self = static_cast<Clipboard*>(data);
      self->forgetOffer(self->m_drag);
      self->m_drag = offer;
      self->m_dragX = static_cast<float>(wl_fixed_to_double(x));
      self->m_dragY = static_cast<float>(wl_fixed_to_double(y));
      const auto types = offer ? self->m_offers.find(offer) : self->m_offers.end();
      // Files and pictures are taken as a copy; anything else is refused.
      const bool wanted = types != self->m_offers.end() && (types->second.uris || !types->second.image.empty())
                          && self->m_onDrop;
      if (offer) {
        wl_data_offer_accept(offer, serial, wanted ? (types->second.uris ? "text/uri-list" : types->second.image.c_str()) : nullptr);
        if (self->m_version >= 3) {
          const auto action = wanted ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
          wl_data_offer_set_actions(offer, action, action);
        }
      }
    },
    .leave = +[](void* data, wl_data_device*) {
      auto* self = static_cast<Clipboard*>(data);
      self->forgetOffer(self->m_drag);
      self->m_drag = nullptr;
    },
    .motion = +[](void* data, wl_data_device*, std::uint32_t, wl_fixed_t x, wl_fixed_t y) {
      auto* self = static_cast<Clipboard*>(data);
      self->m_dragX = static_cast<float>(wl_fixed_to_double(x));
      self->m_dragY = static_cast<float>(wl_fixed_to_double(y));
    },
    .drop = +[](void* data, wl_data_device*) {
      auto* self = static_cast<Clipboard*>(data);
      auto* offer = std::exchange(self->m_drag, nullptr);
      const auto types = self->m_offers.find(offer);
      if (types == self->m_offers.end() || !self->m_onDrop || (!types->second.uris && types->second.image.empty())) {
        self->forgetOffer(offer);
        return;
      }
      const float x = self->m_dragX;
      const float y = self->m_dragY;
      self->receive(offer, types->second, [self, offer, x, y](std::optional<Picture> picture) {
        if (self->m_version >= 3 && self->m_offers.contains(offer)) {
          wl_data_offer_finish(offer);
        }
        self->forgetOffer(offer);
        if (picture && self->m_onDrop) {
          self->m_onDrop(std::move(*picture), x, y);
        }
      });
    },
    .selection = +[](void* data, wl_data_device*, wl_data_offer* offer) {
      auto* self = static_cast<Clipboard*>(data);
      self->forgetOffer(self->m_selection);
      self->m_selection = offer;
    },
  };
  m_device = wl_data_device_manager_get_data_device(m_manager, m_connection.seat());
  wl_data_device_add_listener(m_device, &deviceListener, this);
}

void Clipboard::forgetOffer(wl_data_offer* offer) {
  if (offer && m_offers.erase(offer)) {
    wl_data_offer_destroy(offer);
  }
}

void Clipboard::releaseGlobals() {
  while (!m_offers.empty()) {
    forgetOffer(m_offers.begin()->first);
  }
  m_selection = nullptr;
  m_drag = nullptr;
  if (m_source) {
    wl_data_source_destroy(m_source);
    m_source = nullptr;
  }
  if (m_device) {
    wl_data_device_destroy(m_device);
    m_device = nullptr;
  }
  if (m_manager) {
    wl_data_device_manager_destroy(m_manager);
    m_manager = nullptr;
  }
}

std::optional<std::string> Clipboard::clipboardText() {
  return m_source ? std::optional(m_text) : std::nullopt;
}

void Clipboard::setClipboardText(std::string text) {
  const auto serial = m_connection.lastInputSerial();
  if (!m_device || !serial || !m_connection.lastKeyboardSurface()) {
    return;
  }
  static constexpr wl_data_source_listener listener{
    .target = +[](void*, wl_data_source*, const char*) {},
    .send = +[](void* data, wl_data_source*, const char*, int fd) {
      if (const int flags = fcntl(fd, F_GETFL); flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return;
      }
      auto* task = g_task_new(nullptr, nullptr, nullptr, nullptr);
      g_task_set_task_data(task, new Transfer{fd, static_cast<Clipboard*>(data)->m_text},
                           +[](gpointer ptr) { delete static_cast<Transfer*>(ptr); });
      g_task_run_in_thread(task, writeSelection);
      g_object_unref(task);
    },
    .cancelled = +[](void* data, wl_data_source* source) {
      auto* self = static_cast<Clipboard*>(data);
      if (self->m_source == source) {
        self->m_source = nullptr;
        self->m_text.clear();
      }
      wl_data_source_destroy(source);
    },
    .dnd_drop_performed = nullptr,
    .dnd_finished = nullptr,
    .action = nullptr,
  };
  if (m_source) {
    wl_data_source_destroy(m_source);
  }
  m_source = wl_data_device_manager_create_data_source(m_manager);
  m_text = std::move(text);
  wl_data_source_add_listener(m_source, &listener, this);
  for (const char* mime : mimeTypes) {
    wl_data_source_offer(m_source, mime);
  }
  wl_data_device_set_selection(m_device, m_source, serial);
}

void Clipboard::requestClipboardText(PasteCallback callback) {
  if (m_source) {
    callback(m_text);
    return;
  }
  const auto offer = m_offers.find(m_selection);
  int pipeFds[2];
  if (offer == m_offers.end() || offer->second.text < 0 || pipe2(pipeFds, O_CLOEXEC) < 0) {
    callback(std::nullopt);
    return;
  }
  const int flags = fcntl(pipeFds[0], F_GETFL);
  if (flags < 0 || fcntl(pipeFds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
    close(pipeFds[0]);
    close(pipeFds[1]);
    callback(std::nullopt);
    return;
  }
  wl_data_offer_receive(m_selection, mimeTypes[static_cast<std::size_t>(offer->second.text)], pipeFds[1]);
  close(pipeFds[1]);
  auto* task = g_task_new(nullptr, nullptr, +[](GObject*, GAsyncResult* result, gpointer data) {
    const std::unique_ptr<PasteCallback> callback(static_cast<PasteCallback*>(data));
    auto* task = G_TASK(result);
    auto& transfer = *static_cast<Transfer*>(g_task_get_task_data(task));
    (*callback)(g_task_propagate_boolean(task, nullptr) ? std::optional(std::move(transfer.text)) : std::nullopt);
  }, new PasteCallback(std::move(callback)));
  g_task_set_task_data(task, new Transfer{pipeFds[0], {}},
                       +[](gpointer ptr) { delete static_cast<Transfer*>(ptr); });
  g_task_run_in_thread(task, readSelection);
  g_object_unref(task);
}

bool Clipboard::hasPicture() const {
  const auto offer = m_offers.find(m_selection);
  return !m_source && offer != m_offers.end() && (!offer->second.image.empty() || offer->second.uris);
}

void Clipboard::requestPicture(std::function<void(std::optional<Picture>)> callback) {
  const auto offer = m_offers.find(m_selection);
  if (m_source || offer == m_offers.end()) {
    callback(std::nullopt);
    return;
  }
  receive(m_selection, offer->second, std::move(callback));
}

// Reads the picture itself when one is offered, else the list of files.
void Clipboard::receive(wl_data_offer* offer, const Offer& types, std::function<void(std::optional<Picture>)> callback) {
  using PictureCallback = std::function<void(std::optional<Picture>)>;
  const bool image = !types.image.empty();
  int pipeFds[2];
  if ((!image && !types.uris) || pipe2(pipeFds, O_CLOEXEC) < 0) {
    callback(std::nullopt);
    return;
  }
  const int flags = fcntl(pipeFds[0], F_GETFL);
  if (flags < 0 || fcntl(pipeFds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
    close(pipeFds[0]);
    close(pipeFds[1]);
    callback(std::nullopt);
    return;
  }
  wl_data_offer_receive(offer, image ? types.image.c_str() : "text/uri-list", pipeFds[1]);
  close(pipeFds[1]);
  wl_display_flush(m_connection.display());
  struct Request {
    PictureCallback callback;
    bool image;
  };
  auto* task = g_task_new(nullptr, nullptr, +[](GObject*, GAsyncResult* result, gpointer data) {
    const std::unique_ptr<Request> request(static_cast<Request*>(data));
    auto* task = G_TASK(result);
    auto& transfer = *static_cast<Transfer*>(g_task_get_task_data(task));
    if (!g_task_propagate_boolean(task, nullptr) || transfer.text.empty()) {
      request->callback(std::nullopt);
      return;
    }
    Picture picture;
    if (request->image) {
      picture.bytes = std::move(transfer.text);
    } else {
      picture.files = filesOf(transfer.text);
    }
    request->callback(std::move(picture));
  }, new Request{std::move(callback), image});
  g_task_set_task_data(task, new Transfer{pipeFds[0], {}, image}, +[](gpointer ptr) { delete static_cast<Transfer*>(ptr); });
  g_task_run_in_thread(task, readSelection);
  g_object_unref(task);
}

} // namespace carnet
