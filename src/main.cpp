#include "app/main_loop.h"
#include "noctalia_corners.h"
#include "picture_decoder.h"
#include "app/palette_watcher.h"
#include "carnet_config.h"
#include "clipboard.h"
#include "cli.h"
#include "core/application_identity.h"
#include "core/files/resource_paths.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "event_loop/deferred_call_poll_source.h"
#include "event_loop/glib_poll_source.h"
#include "event_loop/timer_poll_source.h"
#include "render/gl_shared_context.h"
#include "render/core/async_texture_cache.h"
#include "render/render_context.h"
#include "render/text/system_font.h"
#include "ui/controls/input.h"
#include "ui/palette_file.h"
#include "ui/style.h"
#include "wayland/key_repeat_poll_source.h"
#include "wayland/text_input_service.h"
#include "wayland/wayland_connection.h"
#include "window.h"

#include <clocale>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
  if (argc > 1 && (std::string_view(argv[1]) == "capture" || std::string_view(argv[1]) == "search"
                   || std::string_view(argv[1]) == "backlinks" || std::string_view(argv[1]) == "check-links")) {
    return carnet::runCli(argc, argv);
  }
  // --vault FOLDER opens that folder instead of the last vault.
  std::string vault;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--help") {
      std::println("Usage: carnet [--vault FOLDER]\n"
                   "       carnet {{capture|search|backlinks|check-links}} [options]\n"
                   "Obsidian-compatible Markdown notes on Wayland.");
      return EXIT_SUCCESS;
    }
    if (arg == "--version") {
      std::println("Carnet {}", CARNET_VERSION);
      return EXIT_SUCCESS;
    }
    if (arg == "--vault" && i + 1 < argc) {
      vault = argv[++i];
      continue;
    }
    std::println(stderr, "Usage: carnet [--vault FOLDER]");
    return EXIT_FAILURE;
  }
  try {
    std::setlocale(LC_ALL, "");
    std::setlocale(LC_NUMERIC, "C");
    std::signal(SIGPIPE, SIG_IGN);
    g_set_prgname(CARNET_APP_ID);
    g_set_application_name("Notes");
    setApplicationIdentity({.name = "carnet", .envPrefix = "CARNET"});
    initLogLevelFromEnvironment();

    const auto bin = fs::read_symlink("/proc/self/exe").parent_path();
    auto assets = fs::path(CARNET_INSTALL_ASSETS_DIR);
    for (const auto& candidate : {bin / "assets", bin.parent_path() / "share/carnet/assets"}) {
      if (fs::is_regular_file(candidate / "fonts/noctalia-tabler.ttf")
          && fs::is_regular_file(candidate / "fonts/tabler.json")) {
        assets = candidate;
        break;
      }
    }
    paths::setAssetRoots({.application = assets, .library = assets});
    KeybindMatcher::setMatcher(KeybindAction::Validate, [](std::uint32_t sym, std::uint32_t modifiers) {
      return modifiers == 0 && KeySymbol::isEnterOrSpace(sym);
    });
    KeybindMatcher::setMatcher(KeybindAction::Cancel, [](std::uint32_t sym, std::uint32_t modifiers) {
      return modifiers == 0 && sym == XKB_KEY_Escape;
    });
    Input::setValidateKeyMatcher([](std::uint32_t sym, std::uint32_t modifiers) {
      return modifiers == 0 && KeySymbol::isEnter(sym);
    });

    GlibPollSource glib;
    noctalia::CornerWatcher corners;
    setPalette(luciole::defaultPalette(luciole::ColorScheme::Dark));
    luciole::PaletteWatcher palette(luciole::ColorScheme::Auto);
    TextInputService textInput;
    WaylandConnection connection;
    auto& clipboard = connection.extension<carnet::Clipboard>();
    if (!connection.connect()) {
      throw std::runtime_error("could not connect to Wayland: " + connection.describeDisplayError());
    }
    connection.setTextInputService(&textInput);
    clipboard.start();
    Input::setTextClipboard(&clipboard);
    struct ClipboardBinding {
      ~ClipboardBinding() { Input::setTextClipboard(nullptr); }
    } clipboardBinding;

    GlSharedContext graphics;
    graphics.initialize(connection.display());
    RenderContext renderer;
    renderer.initialize(graphics);
    text::refreshSystemFont();
    renderer.setTextFontFamily(text::resolveFontFamily(""));
    renderer.setTextScale(text::currentSystemFont().textScale(Style::fontSizeBody));

    // Pictures in notes decode on worker threads and upload in the shared GL context.
    setImageDecoder(std::make_unique<carnet::PictureDecoder>());
    AsyncTextureCache textures;
    textures.initialize(&graphics);
    renderer.setAsyncTextureCache(&textures);
    struct TextureBinding {
      RenderContext& renderer;
      ~TextureBinding() { renderer.setAsyncTextureCache(nullptr); }
    } textureBinding{renderer};

    carnet::Window window(connection, renderer, textInput, vault);
    TimerPollSource timers;
    DeferredCallPollSource deferred;
    KeyRepeatPollSource repeat(connection);
    MainLoop loop(connection, {&glib, &timers, &deferred, &repeat, &textures}, [&window] { return window.running(); });
    loop.run();
  } catch (const std::exception& error) {
    std::println(stderr, "carnet: {}", error.what());
    return EXIT_FAILURE;
  }
}
