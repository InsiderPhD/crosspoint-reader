#pragma once

#include <cstdint>

// Random 32-byte per-device secret, created on first use and kept in NVS
// (namespace "devid", the same as upstream CrossPoint 2.0's lib/DeviceSecret,
// so a reader moved between the two firmwares keeps its plugin device IDs). It
// survives SD swaps and reformats (only a full flash erase replaces it) and
// never leaves the device: each use derives its own value from it, so none
// reveals another. False when NVS is unavailable: an unstable secret is worse
// than none.
//
// One NVS write in the device's lifetime (the first call), none afterwards.
bool deviceSecret(uint8_t (&out)[32]);
