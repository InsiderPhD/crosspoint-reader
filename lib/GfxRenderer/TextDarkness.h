#pragma once

#include <cstdint>

// Text Darkness (CrossInk 93af79472f): a render-time remap of a 2-bit glyph's
// anti-aliased coverage, applied once per glyph to the level masks the gray
// passes paint with. Layout is untouched -- no glyph grows, only its edge
// pixels darken -- so no cache or section format depends on it.
namespace textDarkness {

// Settings values. 0 is the font as converted.
constexpr uint8_t NORMAL = 0;
constexpr uint8_t DARK = 1;    // light-gray edge pixels become dark gray
constexpr uint8_t DARKER = 2;  // every gray edge pixel one step darker
constexpr uint8_t COUNT = 3;

// Coverage is 0 = transparent, 1 = light gray, 2 = dark gray, 3 = solid ink.
// Both stronger settings keep a gray edge and never turn white into ink.
constexpr uint8_t coverage(const uint8_t ink, const uint8_t level) {
  if (level == DARK && ink == 1) return 2;
  if (level == DARKER && ink != 0 && ink != 3) return ink + 1;
  return ink;
}

}  // namespace textDarkness
