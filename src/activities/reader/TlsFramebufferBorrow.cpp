#include "TlsFramebufferBorrow.h"

#include <DevicePolicy.h>
#include <GfxRenderer.h>
#include <Logging.h>
#ifndef SIMULATOR
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <multi_heap.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/memory.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "BookFusionSyncClient.h"

#if CROSSPOINT_FB_SCRATCH_BORROW

namespace {

// One arena at a time (a sync never runs two TLS sessions concurrently). These
// back the global wolfSSL allocator hooks installed on first borrow.
multi_heap_handle_t g_fbHeap = nullptr;
uint8_t* g_fbStart = nullptr;
uint8_t* g_fbEnd = nullptr;
bool g_hooksInstalled = false;
// Route essentially EVERYTHING wolfSSL allocates into the arena — session
// object, record buffers (the input buffer grows to ~17KB on full-size 16KB
// TLS records), and all crypto/cert temporaries down to 128 bytes. This
// threshold has been walked down twice from on-device aborts: at 4KB the
// 1-4KB cert/bignum allocations drained a 27KB heap; at 1KB the *sub-1KB*
// small-stack crypto allocations still did (observed: SecureHttpClient's
// ~1.9KB response-header std::string failing with terminate() while parsing
// GitHub's 302). The heap must stay free for lwIP and the HTTP client's C++
// strings; the 48KB arena carries the whole TLS session. tlsMalloc falls back
// to the heap when the arena is full, so the floor is safety, not a cap.
constexpr size_t FB_MIN_ALLOC = 128;

// --- Caller scratch (TlsFramebufferBorrow::acquireScratch) ---
//
// An arena allocation this large can only be wolfSSL's input record buffer
// grown for a full-size TLS record (16384 bytes of plaintext plus framing).
// The patched ShrinkInputBuffer keeps it until the connection is freed, so
// while one is live the session needs no further large block.
constexpr size_t FULL_RECORD_BYTES = 16384;
// What that buffer needs, contiguous, when it has NOT been grown yet (the
// peer may still switch from small records to full ones mid-stream). Same
// figure as SecureClient's kFullRecordCapacity.
constexpr size_t FULL_RECORD_RESERVE = 16384 + 256 + 64;
// Left free beside the scratch for the session's small allocations.
constexpr size_t SCRATCH_MARGIN = 2048;
// Scratch sizes are whole SD sectors.
constexpr size_t SCRATCH_GRANULE = 512;

void* g_fullRecordBlock = nullptr;  // the live full-size record buffer, if any
uint8_t* g_scratch = nullptr;       // the one caller scratch block, if lent
TlsFramebufferBorrow::ScratchReclaim g_scratchReclaim = nullptr;
void* g_scratchCtx = nullptr;
TaskHandle_t g_scratchOwner = nullptr;

bool inArena(const void* p) {
  return p != nullptr && g_fbStart != nullptr && static_cast<const uint8_t*>(p) >= g_fbStart &&
         static_cast<const uint8_t*>(p) < g_fbEnd;
}

// The arena could not fit a TLS allocation: ask the scratch's owner for its
// block back. One shot — the callback is dropped before it runs. Only on the
// owner's own task: the callback writes to the owner's file, which another
// task must not do behind its back. Returns whether the block came back.
bool surrenderScratch() {
  if (g_scratch == nullptr || g_scratchReclaim == nullptr) return false;
  if (xTaskGetCurrentTaskHandle() != g_scratchOwner) return false;
  const auto reclaim = g_scratchReclaim;
  g_scratchReclaim = nullptr;
  reclaim(g_scratchCtx);
  return g_scratch == nullptr;
}

void* tlsMalloc(size_t size) {
  if (g_fbHeap != nullptr && size >= FB_MIN_ALLOC) {
    void* p = multi_heap_malloc(g_fbHeap, size);
    if (p == nullptr && surrenderScratch()) p = multi_heap_malloc(g_fbHeap, size);
    if (p != nullptr) {
      if (size >= FULL_RECORD_BYTES) g_fullRecordBlock = p;
      return p;
    }
    // Arena couldn't fit it — fall through to the normal heap rather than fail.
  }
  return malloc(size);
}

void tlsFree(void* p) {
  if (inArena(p)) {
    if (p == g_fullRecordBlock) g_fullRecordBlock = nullptr;
    multi_heap_free(g_fbHeap, p);
    return;
  }
  free(p);
}

void* tlsRealloc(void* p, size_t size) {
  if (inArena(p)) {
    void* grown = multi_heap_realloc(g_fbHeap, p, size);
    if (grown == nullptr && size > 0 && surrenderScratch()) grown = multi_heap_realloc(g_fbHeap, p, size);
    if (grown != nullptr || size == 0) {
      // Moved, resized in place, or freed (size 0): p is no longer the block
      // it was either way.
      if (p == g_fullRecordBlock) g_fullRecordBlock = nullptr;
      if (grown != nullptr && size >= FULL_RECORD_BYTES) g_fullRecordBlock = grown;
      return grown;
    }
    // Arena full — migrate the block to the normal heap.
    const size_t oldSize = multi_heap_get_allocated_size(g_fbHeap, p);
    void* moved = malloc(size);
    if (moved != nullptr) {
      memcpy(moved, p, oldSize < size ? oldSize : size);
      if (p == g_fullRecordBlock) g_fullRecordBlock = nullptr;
      multi_heap_free(g_fbHeap, p);
    }
    return moved;
  }
  // Normal-heap pointer (or null): plain realloc. A null p with a large size
  // still prefers the arena via tlsMalloc's routing.
  if (p == nullptr) {
    return tlsMalloc(size);
  }
  return realloc(p, size);
}

}  // namespace

#endif  // CROSSPOINT_FB_SCRATCH_BORROW

TlsFramebufferBorrow::TlsFramebufferBorrow(GfxRenderer& renderer) {
  // Initialize wolfSSL's process-wide state BEFORE any arena exists, so its
  // long-lived globals (RNG state etc.) are allocated on the normal heap for
  // the firmware's lifetime. With the low routing threshold, letting the
  // first-ever TLS session lazily init them INSIDE a borrow would place them
  // in the arena — clobbered by the next paint and freed across the arena
  // boundary later. One-time; wolfSSL_Init is refcounted and never cleaned up.
#ifndef SIMULATOR  // the host build has no wolfSSL; HTTPS goes through the simulator's curl shim
  static bool wolfSslInitDone = false;
  if (!wolfSslInitDone) {
    wolfSSL_Init();
    wolfSslInitDone = true;
  }
#endif

#if !CROSSPOINT_FB_SCRATCH_BORROW
  // PSRAM-equipped board (X4 Pro): wolfSSL's session and record buffers fit the
  // normal heap with room to spare, so leave the framebuffer alone — borrowing
  // it fills the visible image with TLS garbage, which shows up as artefacts on
  // any path that repaints partially. installed_ stays false, so the request
  // runs on plain malloc/free and the dtor skips the arena teardown. The render
  // lock is still held for the borrow's scope: callers pre-paint a static status
  // frame and expect nothing to draw over it mid-request. See
  // DevicePolicy.h.
  (void)renderer;
  return;
#else
  // lock_ (render lock) is already held by the time we reach here (member init),
  // so the render task cannot draw into the framebuffer while we repurpose it.
  uint8_t* fb = renderer.getFrameBuffer();
  const size_t fbSize = renderer.getBufferSize();
  if (fb == nullptr || fbSize < FB_MIN_ALLOC * 2) {
    LOG_ERR("BFB", "framebuffer unavailable (%p / %u) - TLS borrow disabled", fb, (unsigned)fbSize);
    return;
  }

  // multi_heap / tlsf requires a 4-byte-aligned pool. Round the start up and
  // the size down to the alignment so registration always succeeds; we lose at
  // most a few bytes, still ample for the session object and record buffers.
  const uintptr_t raw = reinterpret_cast<uintptr_t>(fb);
  const uintptr_t aligned = (raw + 3u) & ~static_cast<uintptr_t>(3u);
  const size_t skip = static_cast<size_t>(aligned - raw);
  if (skip >= fbSize) {
    LOG_ERR("BFB", "framebuffer too small after alignment - TLS borrow disabled");
    return;
  }
  uint8_t* const alignedFb = reinterpret_cast<uint8_t*>(aligned);
  const size_t alignedSize = (fbSize - skip) & ~static_cast<size_t>(3u);

  g_fbHeap = multi_heap_register(alignedFb, alignedSize);
  if (g_fbHeap == nullptr) {
    LOG_ERR("BFB", "multi_heap_register failed (%u bytes @ %p) - TLS borrow disabled", (unsigned)alignedSize,
            alignedFb);
    return;
  }
  g_fbStart = alignedFb;
  g_fbEnd = alignedFb + alignedSize;

  // Install the hooks once; they stay installed for the firmware's lifetime and
  // degrade to plain malloc/free while no arena is active. (Unhooking would
  // race any wolfSSL memory still alive, and wolfSSL_SetAllocators rejects
  // NULL callbacks anyway.)
  if (!g_hooksInstalled) {
    if (wolfSSL_SetAllocators(tlsMalloc, tlsFree, tlsRealloc) != 0) {
      LOG_ERR("BFB", "wolfSSL_SetAllocators failed - TLS borrow disabled");
      // multi_heap has no unregister; clearing the range disables routing and
      // the pool memory is just the framebuffer, so nothing leaks.
      g_fbHeap = nullptr;
      g_fbStart = nullptr;
      g_fbEnd = nullptr;
      return;
    }
    g_hooksInstalled = true;
  }

  installed_ = true;
  LOG_DBG("BFB", "wolfSSL large allocs routed to %u-byte framebuffer arena", (unsigned)alignedSize);
#endif
}

TlsFramebufferBorrow::~TlsFramebufferBorrow() {
  // Close first so wolfSSL frees the session and record buffers via tlsFree
  // while the arena range is still valid. An arena pointer freed after the
  // range is cleared would hit free() and corrupt the heap.
  //
  // Every module that keeps a SecureHttpClient alive between calls must be
  // closed here. BookFusion is the only one today -- everything else builds a
  // stack-scoped client inside the borrow and destroys it there -- but add any
  // new one, because a kept-alive session outliving the borrow is worse than a
  // stray free: the framebuffer it lives in is repainted the moment rendering
  // resumes, so the WOLFSSL object becomes pixel data, and the next request's
  // stale-socket retry frees it -- a load fault inside wolfSSL_free().
  BookFusionSyncClient::closeConnection();
  // Stack headroom after the TLS session: the lowest free stack this task has
  // seen. Under ~1KB means CROSSPOINT_TLS_TASK_STACK_BYTES is too small for it.
  // ESP-IDF reports this in bytes (StackType_t is uint8_t).
#ifndef SIMULATOR
  LOG_DBG("BFB", "TLS done on %s: stack min free=%u bytes", pcTaskGetName(nullptr),
          (unsigned)uxTaskGetStackHighWaterMark(nullptr));
#endif
#if CROSSPOINT_FB_SCRATCH_BORROW
  if (installed_) {
    if (g_scratch != nullptr) {
      // The owner should have released it before the borrow ended; its block
      // is about to become pixels. Forget it so a late release is a no-op.
      LOG_ERR("BFB", "arena scratch still held at the end of the borrow");
    }
    g_scratch = nullptr;
    g_scratchReclaim = nullptr;
    g_scratchCtx = nullptr;
    g_scratchOwner = nullptr;
    g_fullRecordBlock = nullptr;
    g_fbHeap = nullptr;
    g_fbStart = nullptr;
    g_fbEnd = nullptr;
    installed_ = false;
  }
  // lock_ is released after this; the framebuffer now holds TLS garbage, so
  // the caller's next paint must be a full redraw.
#endif
  // With the borrow compiled out (PSRAM boards) installed_ was never set, the
  // framebuffer still holds the caller's status frame, and only the connection
  // close above applies.
}

uint8_t* TlsFramebufferBorrow::acquireScratch(const size_t minBytes, const size_t maxBytes, size_t& outBytes,
                                              const ScratchReclaim reclaim, void* ctx) {
  outBytes = 0;
#if CROSSPOINT_FB_SCRATCH_BORROW
  if (g_fbHeap == nullptr || g_scratch != nullptr || reclaim == nullptr) return nullptr;

  // Until the session's record buffer has reached full size it may still have
  // to: hold that much aside while the scratch is sized, so a contiguous run
  // for it is still free afterwards. Freed again below; nothing is written to
  // it. No room for the reserve means no room to lend.
  void* reserve = nullptr;
  if (g_fullRecordBlock == nullptr) {
    reserve = multi_heap_malloc(g_fbHeap, FULL_RECORD_RESERVE);
    if (reserve == nullptr) return nullptr;
  }

  multi_heap_info_t info{};
  multi_heap_get_info(g_fbHeap, &info);
  size_t want = info.largest_free_block > SCRATCH_MARGIN ? info.largest_free_block - SCRATCH_MARGIN : 0;
  if (want > maxBytes) want = maxBytes;
  want -= want % SCRATCH_GRANULE;
  void* block = (want > 0 && want >= minBytes) ? multi_heap_malloc(g_fbHeap, want) : nullptr;
  if (reserve != nullptr) multi_heap_free(g_fbHeap, reserve);
  if (block == nullptr) {
    LOG_DBG("BFB", "no arena scratch: largest free block %u", (unsigned)info.largest_free_block);
    return nullptr;
  }

  g_scratch = static_cast<uint8_t*>(block);
  g_scratchReclaim = reclaim;
  g_scratchCtx = ctx;
  g_scratchOwner = xTaskGetCurrentTaskHandle();
  outBytes = want;
  LOG_DBG("BFB", "arena scratch lent: %u bytes (record buffer %s)", (unsigned)want,
          reserve != nullptr ? "reserved" : "already full size");
  return g_scratch;
#else
  (void)minBytes;
  (void)maxBytes;
  (void)reclaim;
  (void)ctx;
  return nullptr;
#endif
}

void TlsFramebufferBorrow::releaseScratch(uint8_t* block) {
#if CROSSPOINT_FB_SCRATCH_BORROW
  // Not the live scratch (never lent, already released, or its borrow ended):
  // nothing to free.
  if (block == nullptr || block != g_scratch) return;
  multi_heap_free(g_fbHeap, block);
  g_scratch = nullptr;
  g_scratchReclaim = nullptr;
  g_scratchCtx = nullptr;
  g_scratchOwner = nullptr;
#else
  (void)block;
#endif
}
