#include "picture_decoder.h"

#include <gdk-pixbuf/gdk-pixbuf.h>

#include <algorithm>
#include <cstring>

namespace carnet {
namespace {

constexpr std::size_t maxPixelsAllowed = 16384U * 16384U;

std::string takeError(GError* error, const char* fallback) {
  std::string message = error ? error->message : fallback;
  g_clear_error(&error);
  return message;
}

// Straight RGBA rows without padding, turned upright by the picture's own orientation.
DecodedRasterImage pixelsOf(GdkPixbuf* source) {
  GdkPixbuf* upright = gdk_pixbuf_apply_embedded_orientation(source);
  GdkPixbuf* rgba = gdk_pixbuf_get_has_alpha(upright) ? g_object_ref(upright)
                                                       : gdk_pixbuf_add_alpha(upright, false, 0, 0, 0);
  g_object_unref(upright);
  DecodedRasterImage image;
  image.width = gdk_pixbuf_get_width(rgba);
  image.height = gdk_pixbuf_get_height(rgba);
  const int stride = gdk_pixbuf_get_rowstride(rgba);
  const auto* data = gdk_pixbuf_read_pixels(rgba);
  const auto row = static_cast<std::size_t>(image.width) * 4;
  image.pixels.resize(row * static_cast<std::size_t>(image.height));
  for (int y = 0; y < image.height; ++y) {
    std::memcpy(image.pixels.data() + row * static_cast<std::size_t>(y), data + static_cast<std::ptrdiff_t>(stride) * y, row);
  }
  g_object_unref(rgba);
  return image;
}

void cropSquare(DecodedRasterImage& image) {
  const int side = std::min(image.width, image.height);
  const int left = (image.width - side) / 2;
  const int top = (image.height - side) / 2;
  std::vector<std::uint8_t> out(static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * 4);
  for (int y = 0; y < side; ++y) {
    std::memcpy(out.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(side) * 4,
                image.pixels.data() + (static_cast<std::size_t>(top + y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(left)) * 4,
                static_cast<std::size_t>(side) * 4);
  }
  image.pixels = std::move(out);
  image.width = side;
  image.height = side;
}

} // namespace

std::expected<DecodedRasterImage, std::string> PictureDecoder::decode(const std::uint8_t* data, std::size_t size,
                                                                      std::size_t maxPixels) {
  GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
  GError* error = nullptr;
  if (!gdk_pixbuf_loader_write(loader, data, size, &error) || !gdk_pixbuf_loader_close(loader, &error)) {
    g_object_unref(loader);
    return std::unexpected(takeError(error, "not a picture"));
  }
  GdkPixbuf* pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
  if (!pixbuf) {
    g_object_unref(loader);
    return std::unexpected("not a picture");
  }
  const auto pixels = static_cast<std::size_t>(gdk_pixbuf_get_width(pixbuf)) * static_cast<std::size_t>(gdk_pixbuf_get_height(pixbuf));
  if ((maxPixels > 0 && pixels > maxPixels) || pixels > maxPixelsAllowed) {
    g_object_unref(loader);
    return std::unexpected("the picture is too large");
  }
  auto image = pixelsOf(pixbuf);
  g_object_unref(loader);
  return image;
}

std::expected<LoadedImageFile, std::string> PictureDecoder::loadFile(const std::string& path, int targetSize,
                                                                     bool centerSquareCrop) {
  int width = 0;
  int height = 0;
  if (!gdk_pixbuf_get_file_info(path.c_str(), &width, &height) || width <= 0 || height <= 0) {
    return std::unexpected("not a picture gdk-pixbuf can read");
  }
  if (static_cast<std::size_t>(width) * static_cast<std::size_t>(height) > maxPixelsAllowed) {
    return std::unexpected("the picture is too large");
  }
  GError* error = nullptr;
  // Decoded no larger than shown; small pictures keep their own size.
  const bool shrink = targetSize > 0 && std::max(width, height) > targetSize;
  GdkPixbuf* pixbuf = shrink ? gdk_pixbuf_new_from_file_at_scale(path.c_str(), targetSize, targetSize, true, &error)
                             : gdk_pixbuf_new_from_file(path.c_str(), &error);
  if (!pixbuf) {
    return std::unexpected(takeError(error, "could not read the picture"));
  }
  auto image = pixelsOf(pixbuf);
  g_object_unref(pixbuf);
  if (centerSquareCrop) {
    cropSquare(image);
  }
  return LoadedImageFile{.rgba = std::move(image.pixels), .width = image.width, .height = image.height,
                         .sourceWidth = width, .sourceHeight = height};
}

} // namespace carnet
