#include "ReaderBootGuard.h"

#include <Arduino.h>

namespace {
constexpr uint32_t GUARD_MAGIC = 0x52424731;  // "RBG1"; RTC_NOINIT is garbage on a cold boot
RTC_NOINIT_ATTR uint32_t guardMagic;
}  // namespace

void ReaderBootGuard::arm() { guardMagic = GUARD_MAGIC; }
void ReaderBootGuard::clear() { guardMagic = 0; }
bool ReaderBootGuard::armed() { return guardMagic == GUARD_MAGIC; }
