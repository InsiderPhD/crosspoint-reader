#pragma once

#include <cstdint>

#include "CrossPointSettings.h"

// Presents the reader's two image preferences (imageRendering + imageGrayscale)
// as one Settings choice (CrossInk f1891a2ea0). The persisted pair is untouched:
// settings.json keeps both keys and their values, so per-book overrides, the
// import tables and older firmware all read the same file.
namespace ImageDisplayMode {
enum Mode : uint8_t { Grayscale = 0, BlackAndWhite = 1, Placeholder = 2, Hidden = 3, Count };

constexpr uint8_t selected(const uint8_t rendering, const uint8_t grayscale) {
  return rendering == CrossPointSettings::IMAGES_PLACEHOLDER ? Placeholder
         : rendering == CrossPointSettings::IMAGES_SUPPRESS  ? Hidden
         : grayscale                                         ? Grayscale
                                                             : BlackAndWhite;
}

inline void apply(const uint8_t mode, uint8_t& rendering, uint8_t& grayscale) {
  switch (mode) {
    case Grayscale:
    case BlackAndWhite:
      rendering = CrossPointSettings::IMAGES_DISPLAY;
      grayscale = mode == Grayscale ? 1 : 0;
      break;
    case Placeholder:
      rendering = CrossPointSettings::IMAGES_PLACEHOLDER;
      break;
    case Hidden:
      rendering = CrossPointSettings::IMAGES_SUPPRESS;
      break;
    default:
      break;
  }
}
}  // namespace ImageDisplayMode
