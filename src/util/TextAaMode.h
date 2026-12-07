#pragma once

#include <HalDisplay.h>

#include <cstdint>

#include "platform/Gray16Support.h"

// Presents the reader's two text-rendering preferences (textAntiAliasing +
// textGray16) as one Settings choice: None / Default (4 tones) / 16-Level. The
// persisted pair is untouched, as with ImageDisplayMode: settings.json keeps
// both keys, so per-book overrides (textAntiAliasing), the compat tables and
// older firmware all read the same file.
namespace TextAaMode {
enum Mode : uint8_t { None = 0, Default = 1, Gray16 = 2, Count };

constexpr uint8_t selected(const uint8_t antiAliasing, const uint8_t gray16) {
  return !antiAliasing ? None : gray16 ? Gray16 : Default;
}

// Every mode writes both fields, so cycling None -> Default -> 16-Level never
// skips a step because of a stale textGray16 left behind by an earlier choice.
inline void apply(const uint8_t mode, uint8_t& antiAliasing, uint8_t& gray16) {
  switch (mode) {
    case None:
      antiAliasing = 0;
      gray16 = 0;
      break;
    case Default:
      antiAliasing = 1;
      gray16 = 0;
      break;
    case Gray16:
      antiAliasing = 1;
      gray16 = 1;
      break;
    default:
      break;
  }
}

// Whether this build and the panel the boot probe found can draw 16-level
// text: the X3's two-pass planes (the C3 image also serves the X4, hence the
// runtime check) and the Picco's text turn. The X4 Pro draws 16-level
// pictures only, so the choice stays two-way there.
inline bool gray16Available() {
#if CROSSPOINT_GRAY16_PLANES || FREEINK_DEVICE_PICCO
  return display.supportsGray16Planes() || display.gray16DeepLevels() != 0;
#else
  return false;
#endif
}

// Options offered on this board: the first two always, 16-Level when available.
inline uint8_t optionCount() { return gray16Available() ? Count : Gray16; }
}  // namespace TextAaMode
