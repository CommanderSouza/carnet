#pragma once

#include "render/core/image_decoder.h"

namespace carnet {

// Decodes the pictures in notes with gdk-pixbuf: PNG, JPEG, GIF and BMP always, and WebP, SVG
// and AVIF where their gdk-pixbuf loaders are installed. Installed once at startup.
class PictureDecoder final : public ImageDecoder {
public:
  std::expected<DecodedRasterImage, std::string> decode(const std::uint8_t* data, std::size_t size,
                                                        std::size_t maxPixels) override;
  std::expected<LoadedImageFile, std::string> loadFile(const std::string& path, int targetSize,
                                                       bool centerSquareCrop) override;
};

} // namespace carnet
