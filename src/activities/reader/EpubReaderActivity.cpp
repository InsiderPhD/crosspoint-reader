#include "EpubReaderActivity.h"

#include <BluetoothHIDManager.h>
#include <DevicePolicy.h>
#include <Epub/Page.h>
#include <Epub/SpinePageIndex.h>
#include <Epub/SpineSizeLookup.h>
#include <Epub/blocks/TextBlock.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#if CROSSPOINT_GRAY16_IMAGE
#include <GrayLevelQuantizer.h>
#include <TtfEpdFont.h>
#include <esp_heap_caps.h>

#include "Epub/converters/ImageToFramebufferDecoder.h"
#include "platform/Gray16Levels.h"
#endif
#if CROSSPOINT_GRAY16_PLANES
#include <Gray16Planes.h>
#endif
#include <HardcoverSyncClient.h>
#include <I18n.h>
#include <InflateReader.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

#include "BookFusionBookIdStore.h"
#include "BookFusionBookmarkPush.h"
#include "BookFusionSyncActivity.h"
#include "BookFusionSyncClient.h"
#include "BookFusionTokenStore.h"
#include "BookSettings.h"
#include "BookmarkEntry.h"
#include "ClipSelectionActivity.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DeepSleep.h"
#include "DictionaryDefinitionActivity.h"
#include "EpubImageViewerActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderChapterSelectionActivity.h"
#include "EpubReaderClippingListActivity.h"
#include "EpubReaderPageSelectionActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "EpubReaderUtils.h"
#include "FootnoteMarkers.h"
#include "HardcoverBookStore.h"
#include "HardcoverTokenStore.h"
#include "JsonSettingsIO.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderDocumentId.h"
#include "KOReaderSyncActivity.h"
#include "KOReaderSyncClient.h"
#include "KOReaderSyncStateStore.h"
#include "MappedInputManager.h"
#include "NearbyBookPositionSyncActivity.h"
#include "ProgressComparison.h"
#include "ProgressMapper.h"
#include "QrDisplayActivity.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SdCardFont.h"
#include "SdCardFontGlobals.h"
#include "TlsFramebufferBorrow.h"
#include "WifiCredentialStore.h"
#include "activities/home/ReadingStatsDetailActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/settings/FontLayoutPreviewActivity.h"
#include "activities/settings/ReaderControlsActivity.h"  // for ReaderControlsActivity::actionName()
#include "activities/settings/ReaderMenuSettingsActivity.h"
#include "activities/settings/StatusBarSettingsActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "activities/util/FrontlightPanelActivity.h"
#include "clippings/ClippingsManager.h"
#include "clippings/HighlightOffsetFinder.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookmarkUtil.h"
#include "util/FinishedBookMover.h"
#include "util/FrontlightToggle.h"
#include "util/HardcoverRatingPicker.h"
#include "util/HardcoverSync.h"
#include "util/HeapReport.h"
#include "util/PowerHistory.h"
#include "util/ReaderBootGuard.h"
#include "util/ScreenshotUtil.h"
#include "util/TimeUtils.h"
#include "util/WifiTimeSync.h"

// NOTE: This file used to wrap its helpers in an anonymous namespace.
// BookFusionSyncActivity needs to call makeBookFusionPosition,
// resolveBookFusionPosition, storedPositionFromBookFusion, and
// formatLocalSyncTimestamp; those four (and the helpers they depend on) are
// now externally linked so the activity can share them rather than
// duplicating the position math.

// pagesPerRefresh now comes from SETTINGS.getRefreshFrequency()
constexpr unsigned long skipChapterMs = 700;
constexpr unsigned long bookmarkMessageDurationMs = 1500;
// pages per minute, first item is 1 to prevent division by zero if accessed
// Index 0 = Off, 1 = Auto (uses readingSpeedSecondsPerPage), 2+ = fixed durations
const std::vector<unsigned long> PAGE_TURN_DURATIONS_MS = {0,       0,       60000UL, 50000UL, 40000UL,
                                                           35000UL, 30000UL, 25000UL, 20000UL};

// A page render's single largest contiguous need is the ~3KB glyph-group temp
// buffer (page buffers are ~1.5KB per style, grayscale scratch degrades to 2KB).
// Below this largest-free-block floor the render degrades glyph-by-glyph and
// unchecked allocations abort, so the BLE stack is paused instead (see
// renderContents). Deliberately snug: the steady BT-up largest block sits ~8KB
// on the X4, and an 8KB threshold made every render pause the stack, ping-
// ponging against auto-restore. Trip only when the ~3KB temp genuinely won't fit.
constexpr uint32_t BT_RENDER_MIN_LARGEST_BLOCK = 4096;
// After a guard pause, hold auto-restore off this long (its normal retry is ~5s,
// which re-created the tight heap and ping-ponged). A page turn's chapter-build
// pause is NOT deferred — only the guard sets this.
constexpr unsigned long BT_GUARD_RESTORE_DEFER_MS = 60000;

void enterDeepSleepFromReaderAction() {
  // Delegates to main.cpp's sequence rather than keeping a copy. The copy that
  // lived here had drifted: it never called halFrontlight.off() or
  // halTiltSensor.deepSleep(), so holding Power in a book slept an X4 Pro with
  // its frontlight PWM never driven to zero, and never honoured the seamless
  // sleep-screen setting. lastSleepFromReader is still set: the caller is a
  // reader activity, which is what enterDeepSleep() checks.
  LOG_DBG("READER", "Entering deep sleep from reader action");
  enterDeepSleep();
}

int clampPercent(int percent) {
  if (percent < 0) {
    return 0;
  }
  if (percent > 100) {
    return 100;
  }
  return percent;
}

float clampUnit(const float value) {
  if (value < 0.0f) {
    return 0.0f;
  }
  if (value > 1.0f) {
    return 1.0f;
  }
  return value;
}

// BookFusion's page_position_in_book uses the "start-of-page" convention:
//   page N of M chapter pages -> intra = N / M  (0-based N, so page 0 -> 0)
// The previous N / (M-1) endpoint convention caused the web reader to land
// one page ahead because its decoder does floor/round(intra * M). Match the
// convention so floor(intra * M) recovers the original page exactly.
float pageToIntraSpineProgress(const int pageNumber, const int totalPages) {
  if (totalPages <= 0) {
    return 0.0f;
  }
  const int clampedPage = std::max(0, std::min(pageNumber, totalPages - 1));
  return static_cast<float>(clampedPage) / static_cast<float>(totalPages);
}

bool makeBookFusionPosition(const std::shared_ptr<Epub>& epub, const int spineIndex, const int pageNumber,
                            const int totalPages, BookFusionPosition& out) {
  if (!epub) {
    return false;
  }

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount <= 0 || spineIndex < 0 || spineIndex > spineCount) {
    return false;
  }

  // The "End of book" screen sits one past the last spine item (currentSpineIndex
  // == spineCount). Report it as the last item read to its end, so a finished
  // book syncs as 100% instead of the sync refusing the position.
  const bool pastEnd = spineIndex >= spineCount;
  const int syncSpineIndex = pastEnd ? spineCount - 1 : spineIndex;
  const float intra = pastEnd ? 1.0f : pageToIntraSpineProgress(pageNumber, totalPages);
  out.percentage = epub->calculateProgress(syncSpineIndex, intra) * 100.0f;
  out.chapterIndex = syncSpineIndex;
  out.pagePositionInBook = (static_cast<float>(syncSpineIndex) + intra) / static_cast<float>(spineCount);
  return true;
}

bool resolveBookFusionPosition(const std::shared_ptr<Epub>& epub, const BookFusionPosition& pos, int& outSpineIndex,
                               float& outIntraSpineProgress) {
  if (!epub) {
    return false;
  }

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount <= 0) {
    return false;
  }

  int spineIndex = pos.chapterIndex;
  if (spineIndex < 0 || spineIndex >= spineCount) {
    const float bookPos = clampUnit(pos.pagePositionInBook);
    spineIndex = static_cast<int>(bookPos * static_cast<float>(spineCount));
    if (spineIndex >= spineCount) {
      spineIndex = spineCount - 1;
    }
  }

  outSpineIndex = spineIndex;
  outIntraSpineProgress =
      clampUnit(pos.pagePositionInBook * static_cast<float>(spineCount) - static_cast<float>(spineIndex));
  return true;
}

BookFusionStoredPosition storedPositionFromBookFusion(const BookFusionPosition& pos) {
  BookFusionStoredPosition stored;
  stored.percentage = pos.percentage;
  stored.chapterIndex = pos.chapterIndex;
  stored.pagePositionInBook = pos.pagePositionInBook;
  // pageNumber/totalPages stay at sentinel; callers that know the local
  // chapter-relative page should overwrite them before persisting.
  return stored;
}

// Returns true if the current local reading position matches the stored
// last-synced position. When the stored sidecar has integer page coordinates
// (post-upgrade sync after a local upload), compare those exactly — that
// catches a 2-page advance that the float epsilon would otherwise swallow in
// books with many chapters. Falls back to the float epsilon for legacy
// sidecars and for stored positions written after an apply-remote (where the
// local page number isn't known at save time).
bool sameBookFusionPosition(const BookFusionStoredPosition& stored, const BookFusionPosition& pos, int localPageNumber,
                            int localTotalPages) {
  if (stored.chapterIndex != pos.chapterIndex) return false;
  if (stored.pageNumber >= 0 && stored.totalPages > 0 && localPageNumber >= 0 && localTotalPages > 0) {
    // Integer-exact comparison. totalPages can drift if the layout changed
    // (font/orientation change repaginated the chapter); when that happens
    // fall back to the float check rather than spuriously reporting "changed".
    if (stored.totalPages == localTotalPages) {
      return stored.pageNumber == localPageNumber;
    }
  }
  static constexpr float PAGE_POSITION_EPSILON = 0.0005f;
  static constexpr float PERCENTAGE_EPSILON = 0.05f;
  return std::fabs(stored.pagePositionInBook - pos.pagePositionInBook) <= PAGE_POSITION_EPSILON &&
         std::fabs(stored.percentage - pos.percentage) <= PERCENTAGE_EPSILON;
}

bool sameKOReaderPosition(const KOReaderStoredPosition& stored, const KOReaderPosition& pos, int localSpineIndex,
                          int localPageNumber, int localTotalPages) {
  if (stored.spineIndex != localSpineIndex) return false;
  if (stored.pageNumber >= 0 && stored.totalPages > 0 && localPageNumber >= 0 && localTotalPages > 0) {
    if (stored.totalPages == localTotalPages) {
      return stored.pageNumber == localPageNumber;
    }
  }
  static constexpr float KO_PERCENT_EPSILON = 0.0005f;
  return std::fabs(stored.percentage - pos.percentage) <= KO_PERCENT_EPSILON;
}

bool localEpochSeconds(int64_t& outEpoch) {
  outEpoch = 0;
  time_t now = time(nullptr);
  struct tm tm_utc;
  if (!gmtime_r(&now, &tm_utc)) return false;
  if (tm_utc.tm_year + 1900 < 2024) return false;
  outEpoch = static_cast<int64_t>(now);
  return true;
}

// Format the current device clock as an ISO 8601 UTC timestamp matching the
// shape BookFusion uses for `updated_at` (e.g. "2026-05-29T17:56:12.000Z").
// Caller must have NTP-synced the clock first — without that the formatted
// string is meaningless. Returns true on success, false if the clock looks
// uninitialised (year < 2024).
bool formatLocalSyncTimestamp(char* out, size_t outLen) {
  if (!out || outLen < 25) return false;
  time_t now = time(nullptr);
  struct tm tm_utc;
  if (!gmtime_r(&now, &tm_utc)) return false;
  if (tm_utc.tm_year + 1900 < 2024) return false;  // clock not synced
  // strftime can't emit ".000Z"; build it by hand to match server format
  // so string comparisons against remote updated_at sort correctly.
  snprintf(out, outLen, "%04d-%02d-%02dT%02d:%02d:%02d.000Z", tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
           tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
  return true;
}

// A clip goes (back) to BookFusion when it has never been pushed, or when it
// was pushed without an anchor and one has since been found — BookFusion keeps
// an anchorless highlight but can't show it in the book.
bool clipNeedsBookFusionPush(const Clipping& clip) {
  if (clip.text.empty()) return false;
  if (clip.bookFusionId == 0) return true;
  return (clip.bookFusionFlags & BF_OFFSETS_FOUND) && !(clip.bookFusionFlags & BF_PUSHED_WITH_OFFSETS);
}

// Resolve BookFusion offsets for clips that don't have a verdict yet. Reads the
// chapter XHTML, so it must run BEFORE a sync opens its TLS session: the
// inflate dictionary is leased from the framebuffer, which TlsFramebufferBorrow
// also claims. Caller holds the render lock. Returns true when the framebuffer
// was used as scratch — its contents are then garbage and the caller must
// repaint the whole screen before any partial draw.
bool resolveBookFusionHighlightOffsets(GfxRenderer& renderer, const std::shared_ptr<Epub>& epub) {
  if (!epub || CLIPPINGS.getBookFilePath() != epub->getPath()) return false;
  const auto& clips = CLIPPINGS.getClippings();
  const bool anyPending = std::any_of(clips.begin(), clips.end(), [](const Clipping& clip) {
    return !clip.text.empty() && !(clip.bookFusionFlags & BF_OFFSETS_RESOLVED);
  });
  if (!anyPending) return false;

  InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
  bool changed = false;
  for (size_t i = 0; i < clips.size(); ++i) {
    const Clipping& clip = clips[i];
    if (clip.text.empty() || (clip.bookFusionFlags & BF_OFFSETS_RESOLVED)) continue;
    const float fraction =
        clip.pageCount > 0 ? (static_cast<float>(clip.startPage) + 0.5f) / static_cast<float>(clip.pageCount) : 0.0f;
    uint32_t start = 0;
    uint32_t end = 0;
    const auto result = HighlightOffsetFinder::find(*epub, clip.spineIndex, clip.text, fraction, start, end);
    if (result == HighlightOffsetFinder::Result::Error) continue;  // retried next sync
    CLIPPINGS.setBookFusionOffsets(i, result == HighlightOffsetFinder::Result::Found, start, end);
    changed = true;
  }
  if (changed && !CLIPPINGS.saveToFile()) {
    LOG_ERR("BFS", "Failed to persist BookFusion highlight offsets");
  }
  return scratch.active();
}

// Push every clipping of the open book that BookFusion hasn't got (see
// clipNeedsBookFusionPush), recording each returned id so a clip is only sent
// once. A clip re-sent to add its anchor replaces its old anchorless copy,
// which is then deleted. Runs on the caller's open connection (inside its TLS
// window). Relies on the reader having CLIPPINGS loaded for this book. Stops at
// the first auth or transport failure — the rest would fail the same way — and
// leaves those clips pending for the next sync. Returns the number pushed.
// onProgress (optional) runs before each request with (1-based index, total).
int countBookFusionHighlightsToPush(const std::shared_ptr<Epub>& epub) {
  if (!epub || CLIPPINGS.getBookFilePath() != epub->getPath()) return 0;
  const auto& clips = CLIPPINGS.getClippings();
  return static_cast<int>(std::count_if(clips.begin(), clips.end(), clipNeedsBookFusionPush));
}

// All clippings saved for the open book, pushed or not.
int countBookClippings(const std::shared_ptr<Epub>& epub) {
  if (!epub || CLIPPINGS.getBookFilePath() != epub->getPath()) return 0;
  return static_cast<int>(CLIPPINGS.getClippings().size());
}

// Where the open book stands with Hardcover, as plain ints so the sync screen
// can share it without a header:
//   0 = Hardcover not set up (no token)
//   1 = no stats record for this book (stats off, or never read with them on)
//   2 = Hardcover already has this progress (or the book has none yet)
//   3 = a push is due
//   4 = Hardcover could not match this book (by ISBN, then title + author) and
//       the client is in its cool-off before looking again
//   5 = Hardcover has the book as Read, so a partial position is not sent
//   6 = the stats record has no progress to send yet
// Reads the SD card, so call it before a TLS window.
int hardcoverPushState(const std::shared_ptr<Epub>& epub) {
  if (!epub || !HC_TOKEN_STORE.hasToken()) return 0;
  const ReadingBookStats* book = READING_STATS.findBook(epub->getPath());
  if (book == nullptr) return 1;
  if (!HardcoverSync::isEligible(*book)) return 6;
  if (!HardcoverSync::isUpToDate(*book)) return 3;
  // isUpToDate answers true for three different reasons; tell them apart so the
  // sync can say which one applies instead of a blanket "up to date".
  HardcoverBookLink link;
  if (!HardcoverBookStore::load(book->path.c_str(), link)) return 2;
  LOG_INF("HCS", "Nothing to push: device %u%%%s, Hardcover has %.0f%% (%d/%d pages)%s%s",
          static_cast<unsigned>(book->lastProgressPercent), book->completed ? " completed" : "", link.syncedPercent,
          static_cast<int>(link.syncedPages), static_cast<int>(link.pages), link.finished ? ", marked Read" : "",
          link.bookId == 0 ? ", unmatched" : "");
  if (link.bookId == 0 && link.lastMissEpoch != 0) return 4;
  if (link.finished && !book->completed) return 5;
  return 2;
}

// Blocking push of the open book's stats progress to Hardcover. WiFi must be
// up, no other TLS session may be open, and on tight-heap boards the caller
// holds a TlsFramebufferBorrow. Best effort: a failure is only reported.
// Returns 1 = updated, 2 = Hardcover has no such book, 0 = failed.
int pushOpenBookToHardcover(const std::shared_ptr<Epub>& epub) {
  const ReadingBookStats* book = epub ? READING_STATS.findBook(epub->getPath()) : nullptr;
  if (book == nullptr) return 0;
  const auto result = HardcoverSync::pushBook(*book);
  if (result == HardcoverSyncClient::OK) return 1;
  LOG_ERR("HCS", "Hardcover push failed: %s", HardcoverSyncClient::errorString(result));
  return result == HardcoverSyncClient::NOT_FOUND ? 2 : 0;
}

// The line a sync reports about Hardcover, or nullptr when it is not set up.
// pushResult is pushOpenBookToHardcover()'s return for state 3, or -1 when no
// push was attempted.
const char* hardcoverStatusText(const int state, const int pushResult) {
  switch (state) {
    case 1:
      return tr(STR_HARDCOVER_NO_STATS);
    case 2:
      return tr(STR_HARDCOVER_SAME_PROGRESS);
    case 5:
      return tr(STR_HARDCOVER_MARKED_READ);
    case 6:
      return tr(STR_HARDCOVER_NO_PROGRESS);
    case 3:
      if (pushResult == 1) return tr(STR_HARDCOVER_DONE);
      return pushResult == 2 ? tr(STR_HARDCOVER_BOOK_NOT_FOUND) : tr(STR_HARDCOVER_NOT_UPDATED);
    case 4:
      return tr(STR_HARDCOVER_BOOK_NOT_FOUND);
    default:
      return nullptr;
  }
}

// Clippings of the open book that BookFusion already holds as highlights.
int countBookFusionHighlightsSynced(const std::shared_ptr<Epub>& epub) {
  if (!epub || CLIPPINGS.getBookFilePath() != epub->getPath()) return 0;
  const auto& clips = CLIPPINGS.getClippings();
  return static_cast<int>(
      std::count_if(clips.begin(), clips.end(), [](const Clipping& clip) { return clip.bookFusionId != 0; }));
}

int pushBookFusionHighlights(const std::shared_ptr<Epub>& epub, const uint32_t bookId,
                             void (*onProgress)(void* ctx, int current, int total), void* progressCtx) {
  if (!epub || bookId == 0 || CLIPPINGS.getBookFilePath() != epub->getPath()) return 0;

  const auto& clips = CLIPPINGS.getClippings();
  const int total = countBookFusionHighlightsToPush(epub);
  int attempted = 0;
  int pushed = 0;
  bool changed = false;
  for (size_t i = 0; i < clips.size(); ++i) {
    const Clipping& clip = clips[i];
    if (!clipNeedsBookFusionPush(clip)) continue;
    if (onProgress) onProgress(progressCtx, ++attempted, total);

    BookFusionHighlight highlight;
    highlight.bookId = bookId;
    highlight.chapterIndex = clip.spineIndex;
    highlight.quoteText = clip.text.c_str();
    highlight.chapterTitle = clip.chapterTitle;
    const float intra = clip.pageCount > 0 ? static_cast<float>(clip.startPage) / clip.pageCount : 0.0f;
    highlight.positionPercentage = epub->calculateProgress(clip.spineIndex, intra) * 100.0f;
    highlight.hasOffsets = (clip.bookFusionFlags & BF_OFFSETS_FOUND) != 0;
    highlight.startOffset = clip.bookFusionStart;
    highlight.endOffset = clip.bookFusionEnd;

    const uint32_t oldId = clip.bookFusionId;
    uint32_t remoteId = 0;
    auto result = BookFusionSyncClient::createHighlight(highlight, &remoteId);
    if (result == BookFusionSyncClient::OK) {
      CLIPPINGS.setBookFusionPushed(i, remoteId, highlight.hasOffsets);
      changed = true;
      ++pushed;
      if (oldId != 0) {
        // Best effort: a failure only leaves an anchorless duplicate behind.
        result = BookFusionSyncClient::deleteHighlight(oldId);
        if (result != BookFusionSyncClient::OK) {
          LOG_ERR("BFS", "Failed to delete superseded highlight %lu: %s", static_cast<unsigned long>(oldId),
                  BookFusionSyncClient::errorString(result));
        }
      }
      if (result == BookFusionSyncClient::OK) continue;
    } else {
      LOG_ERR("BFS", "Highlight push failed for clip %u: %s", static_cast<unsigned>(i),
              BookFusionSyncClient::errorString(result));
    }
    if (result == BookFusionSyncClient::AUTH_FAILED || result == BookFusionSyncClient::NETWORK_ERROR ||
        result == BookFusionSyncClient::NO_TOKEN) {
      break;
    }
  }
  if (changed && !CLIPPINGS.saveToFile()) {
    // The ids stay in RAM and are retried on unload(); if that also fails the
    // next session re-pushes these clips as duplicates.
    LOG_ERR("BFS", "Failed to persist %d BookFusion highlight ids", pushed);
  }
  return pushed;
}

namespace {
static_assert(CLIPPING_MAX_PER_BOOK <= 64, "HighlightPullContext::seenMask covers 64 clips");

struct HighlightPullContext {
  const Epub* epub;
  uint64_t seenMask;  // local clips (by index) whose highlight BookFusion still lists
  int added;
  int skipped;
};

// One highlight off the list: tick it off when a clip here already is it,
// otherwise add it as a clipping anchored by its BookFusion offsets. The
// page/word anchor is unknown (foreignAnchor), so the reader places it by its
// content offsets once anchorPulledBookFusionHighlights() has mapped them.
void onPulledHighlight(void* ctxPtr, const BookFusionRemoteHighlight& h) {
  auto* ctx = static_cast<HighlightPullContext*>(ctxPtr);
  const auto& clips = CLIPPINGS.getClippings();
  for (size_t i = 0; i < clips.size() && i < 64; ++i) {
    if (clips[i].bookFusionId == h.id) {
      ctx->seenMask |= 1ull << i;
      return;
    }
  }
  if (h.quoteText[0] == '\0' || h.chapterIndex < 0 || h.chapterIndex >= ctx->epub->getSpineItemsCount()) {
    LOG_INF("BFS", "Highlight %lu skipped: no text or chapter %d out of range", static_cast<unsigned long>(h.id),
            h.chapterIndex);
    ++ctx->skipped;
    return;
  }
  Clipping clip;
  clip.spineIndex = static_cast<uint16_t>(h.chapterIndex);
  clip.bookFusionId = h.id;
  // Already on BookFusion exactly as it is: never pushed again.
  clip.bookFusionFlags = BF_OFFSETS_RESOLVED;
  if (h.hasOffsets) {
    clip.bookFusionFlags |= BF_OFFSETS_FOUND | BF_PUSHED_WITH_OFFSETS;
    clip.bookFusionStart = h.startOffset;
    clip.bookFusionEnd = h.endOffset;
  }
  clip.foreignAnchor = true;
  clip.offsetsResolved = false;  // content offsets follow, after the TLS window
  uint32_t addedAt = 0;
  if (h.addedAt[0] != '\0' && TimeUtils::parseIsoUtc(h.addedAt, addedAt)) clip.timestamp = addedAt;
  snprintf(clip.chapterTitle, sizeof(clip.chapterTitle), "%s", h.chapterTitle);
  clip.text = h.quoteText;
  if (CLIPPINGS.addBookFusionHighlight(std::move(clip))) {
    ++ctx->added;
  } else {
    ++ctx->skipped;
  }
}
}  // namespace

// Mirror BookFusion's highlights for the open book into its clippings: first the
// highlights of clips deleted here are deleted there, then highlights made
// elsewhere (web reader, phone) come down as clippings, and a clip whose
// highlight was deleted on BookFusion is deleted here — only when the whole
// list arrived and it was not empty, so a bad reply never wipes a book's clips.
// Runs on the caller's open connection (inside its TLS window); relies on the
// reader having CLIPPINGS loaded for this book. Returns the number of clippings
// added; *outRemoved the number deleted; *outRemoteCount BookFusion's total for
// the book, or -1 when it could not be listed; *outError the first BookFusion
// call that failed (OK when every call went through).
int pullBookFusionHighlights(const std::shared_ptr<Epub>& epub, const uint32_t bookId, int* outRemoved,
                             int* outRemoteCount, BookFusionSyncClient::Error* outError) {
  if (outRemoved) *outRemoved = 0;
  if (outRemoteCount) *outRemoteCount = -1;
  if (outError) *outError = BookFusionSyncClient::OK;
  if (!epub || bookId == 0 || CLIPPINGS.getBookFilePath() != epub->getPath()) return 0;

  // Local deletions first: a highlight still listed would otherwise be pulled
  // straight back. Any failure leaves the journal for the next sync and skips
  // the pull, for the same reason.
  uint32_t journalOffset = 0;
  uint32_t deletedId = 0;
  while (CLIPPINGS.nextBookFusionDeletion(journalOffset, deletedId) && deletedId != 0) {
    const auto result = BookFusionSyncClient::deleteHighlight(deletedId);
    if (result != BookFusionSyncClient::OK) {
      LOG_ERR("BFS", "Failed to delete highlight %lu on BookFusion: %s", static_cast<unsigned long>(deletedId),
              BookFusionSyncClient::errorString(result));
      if (outError) *outError = result;
      return 0;
    }
    LOG_INF("BFS", "Deleted highlight %lu on BookFusion (clip deleted here)", static_cast<unsigned long>(deletedId));
  }
  if (deletedId != 0) return 0;  // journal unreadable
  CLIPPINGS.finishBookFusionDeletions();

  const size_t before = CLIPPINGS.getClippings().size();
  HighlightPullContext ctx{epub.get(), 0, 0, 0};
  bool complete = false;
  int remoteCount = 0;
  const auto result = BookFusionSyncClient::listHighlights(bookId, onPulledHighlight, &ctx, &complete, &remoteCount);
  if (ctx.added > 0 && !CLIPPINGS.saveToFile()) {
    LOG_ERR("BFS", "Failed to persist %d pulled highlights", ctx.added);
  }
  if (result != BookFusionSyncClient::OK) {
    LOG_ERR("BFS", "Highlight pull failed: %s", BookFusionSyncClient::errorString(result));
    if (outError) *outError = result;
    return ctx.added;
  }
  if (outRemoteCount) *outRemoteCount = remoteCount;

  int removed = 0;
  if (complete && remoteCount > 0) {
    for (size_t i = before; i-- > 0;) {
      const auto& clips = CLIPPINGS.getClippings();
      if (i >= clips.size() || clips[i].bookFusionId == 0 || (ctx.seenMask & (1ull << i))) continue;
      LOG_INF("BFS", "Highlight %lu is gone from BookFusion: removing its clipping",
              static_cast<unsigned long>(clips[i].bookFusionId));
      if (CLIPPINGS.removeClippingAt(i, /*queueBookFusionDelete=*/false)) ++removed;
    }
  }
  if (outRemoved) *outRemoved = removed;
  LOG_INF("BFS", "Highlight pull: %d added, %d removed, %d skipped; BookFusion lists %d%s", ctx.added, removed,
          ctx.skipped, remoteCount, complete ? "" : " (partial list, nothing removed)");
  return ctx.added;
}

// Anchor the clippings pulled from BookFusion in this book's text: their UTF-16
// anchors become CrossPoint's visible-codepoint offsets, which is what places a
// foreign-anchored clip on a page. A highlight without an anchor, or one whose
// anchor lies past this edition's chapter, is searched for by its text instead.
// Same contract as resolveBookFusionHighlightOffsets(): reads chapter XHTML
// with the framebuffer as inflate scratch, so run it AFTER the TLS window
// closes, holding the render lock; returns true when the framebuffer was used.
bool anchorPulledBookFusionHighlights(GfxRenderer& renderer, const std::shared_ptr<Epub>& epub) {
  if (!epub || CLIPPINGS.getBookFilePath() != epub->getPath()) return false;
  const auto pending = [](const Clipping& clip) {
    return clip.bookFusionId != 0 && clip.foreignAnchor && !clip.offsetsResolved && !clip.text.empty();
  };
  const auto& clips = CLIPPINGS.getClippings();
  if (!std::any_of(clips.begin(), clips.end(), pending)) return false;

  InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
  bool changed = false;
  for (size_t i = 0; i < clips.size(); ++i) {
    const Clipping& clip = clips[i];
    if (!pending(clip)) continue;
    uint32_t start = 0;
    uint32_t end = 0;
    auto result = HighlightOffsetFinder::Result::NotFound;
    if (clip.bookFusionFlags & BF_OFFSETS_FOUND) {
      result = HighlightOffsetFinder::convertUtf16ToCodepoint(*epub, clip.spineIndex, clip.bookFusionStart,
                                                              clip.bookFusionEnd, start, end);
    }
    if (result == HighlightOffsetFinder::Result::NotFound) {
      result = HighlightOffsetFinder::find(*epub, clip.spineIndex, clip.text, 0.5f, start, end,
                                           HighlightOffsetFinder::Unit::Codepoint);
    }
    if (result == HighlightOffsetFinder::Result::Error) continue;  // retried next sync
    CLIPPINGS.setContentOffsets(i, result == HighlightOffsetFinder::Result::Found, start, end);
    changed = true;
  }
  if (changed && !CLIPPINGS.saveToFile()) {
    LOG_ERR("BFS", "Failed to persist pulled highlight anchors");
  }
  return scratch.active();
}

void EpubReaderActivity::buildBookPageCache() {
  const unsigned long startMs = millis();
  const int spineCount = epub->getSpineItemsCount();
  spinePageCountCache.clear();
  spinePageCountCache.reserve(spineCount);
  cachedTotalBookPages = 0;

  // First pass: the per-spine table for the current render settings (one small read). Only
  // when the book has no table yet -- caches from before it existed -- are the section file
  // headers read one by one, and the result is written back so the next open is cheap.
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  computeOrientedMargins(orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
  const uint32_t layoutKey =
      Section::layoutKey(SETTINGS.getReaderFontId(), SETTINGS.getReaderLineCompression(),
                         SETTINGS.extraParagraphSpacing, SETTINGS.paragraphAlignment,
                         static_cast<uint16_t>(renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight),
                         static_cast<uint16_t>(renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom),
                         SETTINGS.hyphenationEnabled, SETTINGS.embeddedStyle, SETTINGS.imageRendering,
                         ReaderUtils::effectiveFootnoteDisplay(), SETTINGS.bionicReading, SETTINGS.readerTextLayout());
  const bool fromTable =
      SpinePageIndex::read(epub->getCachePath(), layoutKey, static_cast<uint16_t>(spineCount), spinePageCountCache);
  if (!fromTable) {
    spinePageCountCache.clear();
    spinePageCountCache.reserve(spineCount);
    for (int i = 0; i < spineCount; i++) {
      spinePageCountCache.push_back(Section::readCachedPageCount(Section::cacheFilePath(epub->getCachePath(), i)));
    }
    SpinePageIndex::writeAll(epub->getCachePath(), layoutKey, spinePageCountCache);
  }
  int totalKnownPages = 0;
  int cachedSpines = 0;
  size_t totalKnownBytes = 0;
  for (int i = 0; i < spineCount; i++) {
    if (spinePageCountCache[i] > 0) {
      const size_t prevSize = (i > 0) ? epub->getCumulativeSpineItemSize(i - 1) : 0;
      totalKnownPages += spinePageCountCache[i];
      totalKnownBytes += epub->getCumulativeSpineItemSize(i) - prevSize;
      cachedSpines++;
    }
  }

  if (totalKnownBytes == 0) {
    // No rendered chapters yet; time-left will fall back to old method.
    LOG_INF("ERS", "Book page cache: %lu ms for %d spines (none cached, %s)", millis() - startMs, spineCount,
            fromTable ? "table" : "scan");
    return;
  }

  // Second pass: estimate uncached spines using pages-per-byte from known spines, sum total
  const float pagesPerByte = static_cast<float>(totalKnownPages) / static_cast<float>(totalKnownBytes);
  for (int i = 0; i < spineCount; i++) {
    if (spinePageCountCache[i] == 0) {
      const size_t prevSize = (i > 0) ? epub->getCumulativeSpineItemSize(i - 1) : 0;
      const size_t itemSize = epub->getCumulativeSpineItemSize(i) - prevSize;
      spinePageCountCache[i] =
          std::max<uint16_t>(1, static_cast<uint16_t>(pagesPerByte * static_cast<float>(itemSize)));
    }
    cachedTotalBookPages += spinePageCountCache[i];
  }
  // One SD open + header read per spine item, on the path between the boot
  // screen and the first page of a resumed book. LOG_INF because a book with
  // hundreds of spine items is a candidate answer to "why was boot so slow",
  // and that answer has to be visible without a debug build.
  LOG_INF("ERS", "Book page cache: %lu ms for %d spines (%d cached, %d total pages, %s)", millis() - startMs,
          spineCount, cachedSpines, cachedTotalBookPages, fromTable ? "table" : "scan");
}

uint32_t EpubReaderActivity::computeBookTimeLeftSeconds() const {
  if (!epub || !section || section->pageCount <= 0 || SETTINGS.readingSpeedSecondsPerPage == 0) {
    return 0;
  }
  const int pageNow = section->currentPage;
  const int chapterPages = section->pageCount;
  int pagesLeft = 0;
  if (!spinePageCountCache.empty() && cachedTotalBookPages > 0) {
    // Per-spine page cache available: exact pages before this chapter + within it.
    int pagesBeforeChapter = 0;
    for (int i = 0; i < currentSpineIndex && i < static_cast<int>(spinePageCountCache.size()); i++) {
      pagesBeforeChapter += spinePageCountCache[i];
    }
    pagesLeft = cachedTotalBookPages - pagesBeforeChapter - pageNow;
  } else {
    // Fallback: scale this chapter's page density by the remaining byte fraction.
    const float chapterProgress = static_cast<float>(pageNow) / static_cast<float>(chapterPages);
    const float bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress);  // 0-1
    const float sectionStart = epub->calculateProgress(currentSpineIndex, 0.0f);
    const float sectionEnd = epub->calculateProgress(currentSpineIndex, 1.0f);
    const float sectionFraction = sectionEnd - sectionStart;
    pagesLeft = (sectionFraction > 0.001f)
                    ? static_cast<int>((1.0f - bookProgress) / sectionFraction * static_cast<float>(chapterPages))
                    : chapterPages - pageNow;
  }
  return (pagesLeft > 0) ? static_cast<uint32_t>(pagesLeft) * SETTINGS.readingSpeedSecondsPerPage : 0;
}

void EpubReaderActivity::onEnter() {
  Activity::onEnter();
  readingSpeedAtEnter = SETTINGS.readingSpeedSecondsPerPage;

  if (!epub) {
    return;
  }
  // Heap attribution ladder (see HeapReport::logBrief). Transitions only, never
  // a hot path: the deltas between these tags say which subsystem owns the heap.
  HeapReport::logBrief("reader.enter");

  // Configure screen orientation based on settings
  // NOTE: This affects layout math and must be applied before any render calls.
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);

  epub->setupCacheDir();
  reloadBookmarkCache();
  publisherPageCount = PageList::count(epub->getCachePath());

  bool progressLoaded = false;
  // The newest of the two progress slots (EpubReaderUtils; legacy 4/6-byte files included).
  // The UINT16_MAX "open previous chapter on its last page" sentinel is mapped to page 0 there.
  EpubReaderUtils::Progress savedProgress;
  if (EpubReaderUtils::loadProgress(*epub, savedProgress)) {
    progressLoaded = true;
    currentSpineIndex = savedProgress.spineIndex;
    nextPageNumber = savedProgress.pageNumber;
    cachedSpineIndex = currentSpineIndex;
    LOG_DBG("ERS", "Loaded cache: %d, %d", currentSpineIndex, nextPageNumber);
    if (savedProgress.hasPageCount) {
      cachedChapterTotalPageCount = savedProgress.pageCount;
    }
    // Seed the debounce with what is already on disk so the first render of the
    // resumed page doesn't rewrite the identical position.
    pendingProgressSpine = currentSpineIndex;
    pendingProgressPage = nextPageNumber;
    pendingProgressCount = cachedChapterTotalPageCount;
    lastSavedProgressSpine = currentSpineIndex;
    lastProgressFlushMs = millis();
  }
  // Only a first open follows the text-reference guide; a saved position in
  // spine 0 (a long preface, a one-chapter book) is intentional (CrossPoint #4472).
  if (!progressLoaded && currentSpineIndex == 0) {
    int textSpineIndex = epub->getSpineIndexForTextReference();
    if (textSpineIndex != 0) {
      currentSpineIndex = textSpineIndex;
      LOG_DBG("ERS", "Opened for first time, navigating to text reference at index %d", textSpineIndex);
    }
  }

  // Opened from a clipping outside the reader: start at the clipping instead of the saved
  // position. Seeding cachedSpineIndex/cachedChapterTotalPageCount reuses the progress-restore
  // rescale, so a clipping saved under a different layout still lands proportionally close.
  auto& pendingOpen = APP_STATE.pendingOpen;
  const bool openedAtClipping = !pendingOpen.path.empty() && pendingOpen.path == epub->getPath();
  if (!pendingOpen.path.empty()) {
    if (pendingOpen.path == epub->getPath() && pendingOpen.spineIndex < epub->getSpineItemsCount()) {
      currentSpineIndex = pendingOpen.spineIndex;
      nextPageNumber = pendingOpen.page;
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = pendingOpen.pageCount;
      LOG_DBG("ERS", "Opening at clipping: spine %d page %d", currentSpineIndex, nextPageNumber);
    }
    pendingOpen = {};
  }

  // Opened by "Sync Book" from a context menu: run the Sync action once the
  // first page is up (loop()). Consumed here whichever book opened, so a stale
  // request can never fire on a later open.
  syncOnFirstPage = !APP_STATE.pendingSyncPath.empty() && APP_STATE.pendingSyncPath == epub->getPath();
  APP_STATE.pendingSyncPath.clear();

  // Sync on Open, for any open of the book (a wake into it included): the saved
  // page renders first, loop() pulls the server's position after (runOpenPull).
  // Not for a Sync Book open (it runs the full sync), an open at a clipping
  // (that place was asked for), or the reopen after a sync's silent restart.
  openPullPending = (KOREADER_STORE.getSyncOnOpen() || SETTINGS.bookfusionSyncOnOpen) && !syncOnFirstPage &&
                    !openedAtClipping && !APP_STATE.skipOpenPull;
  APP_STATE.skipOpenPull = false;

  // APP_STATE.openEpubPath and the recents entry are NOT written here: see
  // rememberBookOnceRendered(), which waits for the first rendered page.
  // The stats session starts from loop() once the first page is up: on a wake into the
  // book the store is not loaded yet (main.cpp keeps it off the boot path), and its load
  // plus the session bookkeeping would otherwise sit in front of the first render.
  statsSessionPending = true;
  CLIPPINGS.loadForBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), "epub");
  openingFeedback.showIfDue(renderer);

  readingSessionStartMs = millis();
  sessionPageTurns = 0;
  // New book: forget the previous book's autosync baseline and provider.
  ProgressAutoSync::resetSessionBaseline();

  buildBookPageCache();  // the per-spine scan: the slowest part of a cached open
  openingFeedback.showIfDue(renderer);

  // A button held to wake from sleep mustn't fire a spurious action.
  armHeldButtons();

  HeapReport::logBrief("reader.entered");

  // Trigger first update
  requestUpdate();
}

// Child screens (Font & Layout, Reader Controls, ...) close on the Back *press*;
// without this the reader sees that press's release and runs the short-press
// Back action (e.g. Home).
void EpubReaderActivity::onResume() { armHeldButtons(); }

// "Rate this book on Hardcover": 5 stars down to 1, then Not now. The choice
// goes into the book's Hardcover sidecar and the next push sends it, so it
// works offline; Back or Not now records that we asked and never asks again.
void EpubReaderActivity::maybeAskHardcoverRating() {
  if (hardcoverRatingAsked || !epub) return;
  hardcoverRatingAsked = true;
  const std::string path = epub->getPath();
  if (!HardcoverSyncClient::shouldAskForRating(path.c_str())) return;
  startActivityForResult(
      HardcoverRatingPicker::make(renderer, mappedInput), [this, path](const ActivityResult& result) {
        HardcoverSyncClient::queueRating(path.c_str(), HardcoverRatingPicker::ratingFromResult(result));
        requestUpdate();  // back to the end-of-book screen
      });
}

// Marks any button already held as consumed, so its release (or continued hold)
// doesn't dispatch a reader action for a press that began elsewhere.
void EpubReaderActivity::armHeldButtons() {
  longPressFeedbackShown = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  longPressBackFired = mappedInput.isPressed(MappedInputManager::Button::Back);
#if FREEINK_CAP_TOUCH
  // The Left/Right action slots dispatch on logical Up/Down (swipes) here.
  longPressLeftFired = mappedInput.isPressed(MappedInputManager::Button::Up);
  longPressRightFired = mappedInput.isPressed(MappedInputManager::Button::Down);
#else
  longPressLeftFired = mappedInput.isPressed(MappedInputManager::Button::Left);
  longPressRightFired = mappedInput.isPressed(MappedInputManager::Button::Right);
#endif
  longPressPageBackFired = mappedInput.isPressed(MappedInputManager::Button::PageBack);
  longPressPageForwardFired = mappedInput.isPressed(MappedInputManager::Button::PageForward);
}

void EpubReaderActivity::rememberBookOnceRendered(const bool renderLockHeld) {
  if (!epub || !openGate.takeFirstRender()) return;
  // The render task also touches RECENT_BOOKS (progress saves walk the list
  // this is about to insert into); keep it out for the duration.
  std::optional<RenderLock> lock;
  if (!renderLockHeld) lock.emplace();
  RenderedBookGate::rememberOpenBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
}

void EpubReaderActivity::onExit() {
  unsigned long tmT0 = millis(), tmLast = tmT0;  // GOHOME-TIMING
  auto tm = [&](const char* step) {              // GOHOME-TIMING
    const unsigned long now = millis();
    LOG_INF("TIMING", "exit %-14s %4lu ms (total %lu)", step, now - tmLast, now - tmT0);
    tmLast = now;
  };
  Activity::onExit();
  clearQueuedPageTurns();
#if CROSSPOINT_GRAY16_IMAGE
  // Leave the rest of the UI on its usual paths: 2-bit TrueType glyphs, no
  // fast 16-level turns. The next screen's redraw gives a 16-level page its
  // drive back and clears it (Ssd2677Driver::exitGray16).
#if CROSSPOINT_VECTOR_FONTS
  TtfEpdFont::setGray16Glyphs(false);
#endif
  display.setGray16Turn(0);
  heap_caps_free(gray16Buffer);
  gray16Buffer = nullptr;
#endif

  // A page rendered but loop() has not run since (sleep or Home in that gap):
  // remember the book now, ahead of the APP_STATE save below.
  rememberBookOnceRendered(true);

  // Land any debounced position while epub is still alive. onExit() runs under
  // the ActivityManager's RenderLock, so the render task can't race this.
  flushProgress();
  tm("flushProgress");

  // Reset orientation back to portrait for the rest of the UI
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  ReaderBootGuard::clear();  // a clean exit: the next boot may resume this book
  // Stash the pages-based book time-left for the sleep screen while the
  // section is still alive. Must be set BEFORE saveToFile() so it persists:
  // the sleep screen can repaint in a later boot where the reader never ran
  // (wake to home -> timeout, silent reboot, crash reboot) and would otherwise
  // lose this stat while the other (stats-store-backed) cards keep showing.
  APP_STATE.readerTimeLeftBookPath = epub ? epub->getPath() : "";
  APP_STATE.readerTimeLeftSeconds = computeBookTimeLeftSeconds();
  tm("timeLeft");
  APP_STATE.saveToFile();
  tm("appState");
  ReaderUtils::saveReadingSpeedIfChanged(readingSpeedAtEnter);
  tm("settings");

  recordStatsProgress();
  tm("statsProgress");
  READING_STATS.endSession();
  tm("endSession");
  CLIPPINGS.unload();

  // On Exit mode: snapshot the position while the book is still loaded, but
  // don't push until after the teardown below — the TLS handshake needs the
  // heap the section and Epub are holding (see ProgressAutoSync.h).
  // Sync on Sleep (a Sync Server setting, so on its own it covers the
  // KOReader / CrossPoint Sync provider) is the same push, run after the sleep
  // screen instead of here (ProgressAutoSync::deferForSleep).
  const bool sleepExit = activityManager.isSleepInProgress();
  const bool onExitMode = SETTINGS.autosyncMode == CrossPointSettings::AUTOSYNC_ON_EXIT;
  const bool syncOnSleep = sleepExit && KOREADER_STORE.getSyncOnSleep();
  std::unique_ptr<ProgressAutoSync::Payload> exitPayload;
  if ((onExitMode || syncOnSleep) && epub && TimeUtils::wasTimeSyncedThisBoot()) {
    const auto trigger = ProgressAutoSync::providerFor(epub->getPath());
    const bool providerWanted = onExitMode ? trigger.provider != ProgressAutoSync::Provider::None
                                           : trigger.provider == ProgressAutoSync::Provider::KOReader;
    if (providerWanted) {
      exitPayload = buildAutosyncPayload(trigger);
      if (exitPayload && !ProgressAutoSync::hasUnsyncedProgress(*exitPayload)) {
        exitPayload.reset();  // nothing new since the last sync
      }
    }
  }

  // Belt and braces: the render guard already frees this at the end of every
  // page render, but the autosync push below wants every spare byte for TLS.
  ImageBlock::releaseRenderCache();
  const std::string bookPath = epub ? epub->getPath() : "";
  section.reset();
  epub.reset();
  tm("teardown");

  // Nothing of this book can be laid out any more: put the global reader
  // settings back in place of any per-book overrides.
  BookSettings::end();
  renderer.setImagesBwDither(false);  // reader-only; the image viewer shares the writer

  if (exitPayload) {
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->clearCache();
    }
    if (sleepExit) {
      // After the sleep screen, with the framebuffer lent to TLS (main.cpp).
      ProgressAutoSync::deferForSleep(std::move(exitPayload));
    } else if (ProgressAutoSync::heapAllowsPush()) {
      LOG_INF("PAS", "Autosync on exit: pushing progress");
      // Blocking by necessity: nothing else runs after this exit.
      ProgressAutoSync::pushBlocking(*exitPayload);
    }
  }

  // Last, once nothing in the reader can render again: drop the SD-font caches
  // (mini glyph data, kern/ligature tables, advance tables) so they do not sit
  // in the middle of the heap for the next activity. All rebuilt on re-entry.
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->releaseSdFontCaches();
  }
  tm("syncFonts");
  LOG_INF("MEM", "reader exit: free=%u max_block=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  // After everything else: the epub must be closed, and the push above writes sync
  // sidecars under the old path that the move then carries across.
  FinishedBookMover::moveIfFinished(bookPath);
  tm("finishedMove");
}

void EpubReaderActivity::loop() {
  if (!epub) {
    finish();
    return;
  }

  // Ahead of all input handling: nothing below may open a sub-activity (sync,
  // menu) or leave the reader before a rendered book has been remembered.
  rememberBookOnceRendered(false);

  // One slice of the chapter being indexed, before this frame's input is read: a press
  // waits at most one slice, and the reader keeps turning pages while the rest of the
  // chapter is laid out.
  stepCurrentSectionBuild();

  // First page up and no render in flight: start the reading session. beginSession()
  // loads the store if boot deferred it. Ahead of the Sync hook below, which returns
  // early and pushes stats. As before, the opening position is not recorded here: the
  // render task's saveProgress() skips stats, and the first turn or the exit records it.
  if (statsSessionPending && section && !RenderLock::peek()) {
    statsSessionPending = false;
    READING_STATS.beginSession(epub->getPath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
  }

  // "Sync Book" from a context menu: the first page is on screen (so the book
  // is remembered as the one to reopen after the sync's silent reboot) and no
  // render is in flight, so the position the sync reads is settled.
  if (syncOnFirstPage && section && !RenderLock::peek()) {
    syncOnFirstPage = false;
    onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::SYNC);
    return;
  }

  // Sync on Open: the saved page is on screen and no render is in flight. Wait
  // for the boot clock sync to let go of the radio rather than preempting it:
  // its result is what says this boot can reach the network at all. Page turns
  // keep working while it runs.
  if (openPullPending && section && !RenderLock::peek() && !WifiTimeSync::isBootAttemptActive()) {
    openPullPending = false;
    runOpenPull();
    return;
  }

  // Once a page is up and no render is in flight: the Bluetooth path frees the
  // section and paints a popup, the auto-turn path may reflow.
  if (section && !RenderLock::peek()) applySlideSwitch();

  READING_STATS.tickActiveSession(activityManager.isQuietFor(ReadingStatsStore::DEFERRED_SAVE_QUIET_MS));

  // Record book completion on the main task (not render task) to avoid racing stats store.
  if (!bookFinishedRecorded && currentSpineIndex >= epub->getSpineItemsCount()) {
    bookFinishedRecorded = true;
    READING_STATS.updateProgress(100, true);
    hardcoverRatingDue = true;
  }
  if (hardcoverRatingDue && !RenderLock::peek()) {
    hardcoverRatingDue = false;
    maybeAskHardcoverRating();
    return;
  }

  // ── Footnote selection on the page ───────────────────────────────────────
  // A mode the reader enters only from its Footnotes action or menu row. While
  // it is up it owns every control (and pauses the automatic page turn), so
  // none of the bindings below can turn the page out from under the highlight.
  if (handleFootnoteSelectInput()) {
    clearQueuedPageTurns();
    return;
  }

  // ── Page turns queued while the last page was rendering ──────────────────
  // Ahead of the automatic turn and of this frame's input, so turns are applied
  // in the order they were asked for.
  if (drainQueuedPageTurns()) return;

  // ── Automatic page turn ──────────────────────────────────────────────────
  if (automaticPageTurnActive) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      automaticPageTurnActive = false;
      requestUpdate();
      return;
    }
    if (!section) {
      requestUpdate();
      return;
    }
    if (RenderLock::peek()) {
      lastPageTurnTime = millis();
      return;
    }
    if ((millis() - lastPageTurnTime) >= pageTurnDuration) {
      pageTurn(true);
      return;
    }
  }

  if (showBookmarkMessage && (millis() - bookmarkMessageTime) >= bookmarkMessageDurationMs) {
    showBookmarkMessage = false;
    requestUpdate();
  }

  if (showDictionaryMessage && (millis() - dictionaryMessageTime) >= bookmarkMessageDurationMs) {
    showDictionaryMessage = false;
    requestUpdate();
  }

  if (showFontDamagedMessage && (millis() - fontDamagedMessageTime) >= bookmarkMessageDurationMs) {
    showFontDamagedMessage = false;
    requestUpdate();
  }

  // ── Custom combos (chords) ───────────────────────────────────────────────
  // Deliberately ahead of every per-button block below: a chord has to be
  // recognised before its own keys are read as presses, and the frames where
  // it is released have to be swallowed after, or the combo action runs and
  // then so does every single-button binding its keys carry.
  switch (readerCombos.update(mappedInput)) {
    case ReaderCombos::Result::Fired:
      // Return whatever the action reports: the chord is spent either way, and
      // letting the frame fall through would re-read the keys still under the
      // user's fingers.
      executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(readerCombos.firedAction()));
      return;
    case ReaderCombos::Result::Consumed:
      return;
    case ReaderCombos::Result::None:
      break;
  }

  // ── Power: long press always sleeps; short press = configured action ──────
  if (mappedInput.isPressed(MappedInputManager::Button::Power) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Power) >= skipChapterMs) {
    enterDeepSleepFromReaderAction();
    return;
  }
  // Guard against Power+Down screenshot combo (main.cpp:520) consuming the Power release.
  if (mappedInput.wasReleased(MappedInputManager::Button::Power) && !gpio.wasReleased(HalGPIO::BTN_DOWN)) {
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressPower))) return;
  }

  // ── Confirm: long press (hold-based, single-fire) ─────────────────────────
  if (mappedInput.isPressed(MappedInputManager::Button::Confirm) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Confirm) >= skipChapterMs && !longPressFeedbackShown) {
    longPressFeedbackShown = true;
    executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressConfirm));
    return;
  }
  const bool longPressConfirmConsumed = longPressFeedbackShown;
  if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
    longPressFeedbackShown = false;
  }

  // ── Confirm: short press ─────────────────────────────────────────────────
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && !longPressConfirmConsumed) {
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressConfirm))) return;
  }

  // ── Back: long press (hold-based, single-fire) ───────────────────────────
  if (mappedInput.isPressed(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime(MappedInputManager::Button::Back) >= skipChapterMs && !longPressBackFired) {
    longPressBackFired = true;
    executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressBack));
    return;
  }
  const bool longPressBackConsumed = longPressBackFired;
  if (!mappedInput.isPressed(MappedInputManager::Button::Back)) {
    longPressBackFired = false;
  }

  // ── Back: short press (footnote aware) ───────────────────────────────────
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && !longPressBackConsumed) {
    if (footnoteDepth > 0) {
      restoreSavedPosition();
      return;
    }
    if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressBack))) return;
  }

#if FREEINK_CAP_TOUCH
  // X4 Pro: logical Left/Right are the action bar's OUTER SLOTS (BTN_LEFT /
  // BTN_RIGHT), which is what MappedInputManager's mapping table and Reader
  // Controls' "Left"/"Right" rows both say they are.
  //
  // They were bound to Up/Down here, on the theory that the Left/Right action
  // slots stood for the vertical swipes. They cannot: a vertical swipe injects
  // the SIDE KEY's own index on this board (it is deliberately "the side key's
  // gesture twin"), so Up/Down here meant this block and the Side Up/Down blocks
  // below both fired on one press. Nothing short-circuited that, because
  // executeReaderAction returns false for most actions — Sync, Open Menu,
  // Bookmark, Refresh, Skip Chapter Back — so the press ran the Left/Right
  // binding AND then the side binding. That is a remote page-turn also kicking
  // off a WiFi sync, or a page moving twice, from a single click.
  //
  // Swipes carry no orientation swap: the direction transform in
  // MappedInputManager already tracks the screen.
  constexpr auto kLeftActionButton = MappedInputManager::Button::Left;
  constexpr auto kRightActionButton = MappedInputManager::Button::Right;
  const auto shortPressLeft = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressLeft);
  const auto longPressLeft = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressLeft);
  const auto shortPressRight = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressRight);
  const auto longPressRight = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressRight);
#else
  constexpr auto kLeftActionButton = MappedInputManager::Button::Left;
  constexpr auto kRightActionButton = MappedInputManager::Button::Right;
  // Resolve Left/Right actions, swapping when frontButtonFollowOrientation is active.
  const bool swapFront =
      SETTINGS.frontButtonFollowOrientation && (SETTINGS.orientation == CrossPointSettings::INVERTED ||
                                                SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW);
  const auto shortPressLeft = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerShortPressRight
                                                                                       : SETTINGS.readerShortPressLeft);
  const auto longPressLeft = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerLongPressRight
                                                                                      : SETTINGS.readerLongPressLeft);
  const auto shortPressRight = static_cast<CrossPointSettings::READER_ACTION>(
      swapFront ? SETTINGS.readerShortPressLeft : SETTINGS.readerShortPressRight);
  const auto longPressRight = static_cast<CrossPointSettings::READER_ACTION>(swapFront ? SETTINGS.readerLongPressLeft
                                                                                       : SETTINGS.readerLongPressRight);
#endif

  // ── Left (X4 Pro: swipe up): long press / short press ────────────────────
  if (longPressLeft != CrossPointSettings::READER_ACTION_NONE) {
    if (mappedInput.isPressed(kLeftActionButton) && mappedInput.getHeldTime(kLeftActionButton) >= skipChapterMs &&
        !longPressLeftFired) {
      longPressLeftFired = true;
      executeReaderAction(longPressLeft);
      return;
    }
    if (!mappedInput.isPressed(kLeftActionButton)) {
      longPressLeftFired = false;
    }
    if (mappedInput.wasReleased(kLeftActionButton) && mappedInput.getHeldTime(kLeftActionButton) < skipChapterMs) {
      if (executeReaderAction(shortPressLeft)) return;
    }
  } else {
    if (mappedInput.wasPressed(kLeftActionButton)) {
      if (executeReaderAction(shortPressLeft)) return;
    }
  }

  // ── Right (X4 Pro: swipe down): long press / short press ─────────────────
  if (longPressRight != CrossPointSettings::READER_ACTION_NONE) {
    if (mappedInput.isPressed(kRightActionButton) && mappedInput.getHeldTime(kRightActionButton) >= skipChapterMs &&
        !longPressRightFired) {
      longPressRightFired = true;
      executeReaderAction(longPressRight);
      return;
    }
    if (!mappedInput.isPressed(kRightActionButton)) {
      longPressRightFired = false;
    }
    if (mappedInput.wasReleased(kRightActionButton) && mappedInput.getHeldTime(kRightActionButton) < skipChapterMs) {
      if (executeReaderAction(shortPressRight)) return;
    }
  } else {
    if (mappedInput.wasPressed(kRightActionButton)) {
      if (executeReaderAction(shortPressRight)) return;
    }
  }

  // ── Side Up (PageBack): long press / short press ─────────────────────────
  {
    const auto shortPressSideUp = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressSideUp);
    const auto longPressSideUp = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressSideUp);
    if (longPressSideUp != CrossPointSettings::READER_ACTION_NONE) {
      if (mappedInput.isPressed(MappedInputManager::Button::PageBack) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageBack) >= skipChapterMs && !longPressPageBackFired) {
        longPressPageBackFired = true;
        executeReaderAction(longPressSideUp);
        return;
      }
      if (!mappedInput.isPressed(MappedInputManager::Button::PageBack)) {
        longPressPageBackFired = false;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::PageBack) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageBack) < skipChapterMs) {
        if (executeReaderAction(shortPressSideUp)) return;
      }
    } else {
      if (mappedInput.wasPressed(MappedInputManager::Button::PageBack)) {
        if (executeReaderAction(shortPressSideUp)) return;
      }
    }
  }

  // ── Side Down (PageForward): long press / short press ────────────────────
  {
    const auto shortPressSideDown = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressSideDown);
    const auto longPressSideDown = static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerLongPressSideDown);
    if (longPressSideDown != CrossPointSettings::READER_ACTION_NONE) {
      if (mappedInput.isPressed(MappedInputManager::Button::PageForward) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageForward) >= skipChapterMs &&
          !longPressPageForwardFired) {
        longPressPageForwardFired = true;
        executeReaderAction(longPressSideDown);
        return;
      }
      if (!mappedInput.isPressed(MappedInputManager::Button::PageForward)) {
        longPressPageForwardFired = false;
      }
      if (mappedInput.wasReleased(MappedInputManager::Button::PageForward) &&
          mappedInput.getHeldTime(MappedInputManager::Button::PageForward) < skipChapterMs) {
        if (executeReaderAction(shortPressSideDown)) return;
      }
    } else {
      if (mappedInput.wasPressed(MappedInputManager::Button::PageForward)) {
        if (executeReaderAction(shortPressSideDown)) return;
      }
    }
  }

#if FREEINK_CAP_TOUCH
  // ── Hold Action = Look Up & Highlight: a drag that starts on a word clips ──
  if (handleDragClip()) return;

  // ── Tap-and-hold zones (configurable; default Clip in every zone) ─────────
  // Runs before the tap zones: a hold fires while the finger is still down, and
  // suppressing the contact stops the lift from also firing a tap-zone action.
  {
    int holdX, holdY;
    const auto holdZone = mappedInput.wasTouchLongPressZone(holdX, holdY);
    if (holdZone != MappedInputManager::TapZone::None) {
      const auto zoneHoldAction = [&] {
        uint8_t holdSetting = SETTINGS.readerHoldMiddle;
        if (holdZone == MappedInputManager::TapZone::Left) holdSetting = SETTINGS.readerHoldLeft;
        if (holdZone == MappedInputManager::TapZone::Right) holdSetting = SETTINGS.readerHoldRight;
        return static_cast<CrossPointSettings::READER_ACTION>(holdSetting);
      };
      // A hold on a word already highlighted offers to delete that clipping
      // wherever the hold is a highlight gesture. Ask lists it as a row below;
      // a Dictionary hold still looks the word up.
      const bool highlightHold = SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_HIGHLIGHT ||
                                 SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_SELECT ||
                                 SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_LOOKUP_HIGHLIGHT ||
                                 (SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_SHORTCUT &&
                                  zoneHoldAction() == CrossPointSettings::READER_ACTION_CREATE_CLIPPING);
      if (highlightHold) {
        const int held = clippingAtPoint(holdX, holdY);
        if (held >= 0) {
          mappedInput.suppressTouchContact();
          confirmDeleteClippingAt(static_cast<size_t>(held));
          return;
        }
      }
      if (SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_ASK) {
        // Hold Action = Ask: the list opens over the page, so the contact ends
        // here (its lift must not land on the list as a tap) and the chosen
        // mode re-finds the word from the remembered point.
        mappedInput.suppressTouchContact();
        askHoldAction(holdX, holdY);
        return;
      }
      if (SETTINGS.readerHoldMode != CrossPointSettings::READER_HOLD_SHORTCUT) {
        // Hold Action = Dictionary / Highlight / Select Text / Look Up &
        // Highlight: the hold is a word gesture and the zones do not apply.
        // The contact is deliberately left live when the word selector opens,
        // which adopts it so the same finger can go on to drag out a phrase or
        // a range (a suppressed contact reports no position, see
        // InputManager::isTouchHeldAt). The selector suppresses it when it
        // ends. Look Up & Highlight: lifting on the held word looks it up, and
        // a drag across other words saves them as a clipping (clipOnDrag).
        // No word under the finger: nothing happens, and the contact is
        // dropped here so its lift cannot turn the page.
        const bool lookUpHighlight = SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_LOOKUP_HIGHLIGHT;
        const bool forLookup = SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_DICTIONARY || lookUpHighlight;
        const bool selectMode = SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_SELECT;
        if (!startClipSelection(holdX, holdY, forLookup, /*liveContact=*/true, selectMode, /*dragEntry=*/false,
                                /*clipOnDrag=*/lookUpHighlight)) {
          mappedInput.suppressTouchContact();
        }
        return;
      }
      mappedInput.suppressTouchContact();
      const auto holdAction = zoneHoldAction();
      if (holdAction == CrossPointSettings::READER_ACTION_CREATE_CLIPPING) {
        // Keep the Kindle-style word-precise anchor the generic action lacks.
        startClipSelection(holdX, holdY);
      } else {
        executeReaderAction(holdAction);
      }
      return;
    }
  }

  // ── A tap on a picture opens it full screen (before the tap zones) ───────
  {
    int tapX, tapY;
    if (pageImageCount > 0 && mappedInput.wasTapPoint(tapX, tapY)) {
      const int hit = pageImageAt(tapX, tapY);
      if (hit >= 0 && openImageViewer(hit)) return;
    }
  }

  // ── Bound swipes and edge swipes (Reader Controls) ──────────────────────
  // Only bound swipes arrive here; an unbound one does nothing on the reading
  // page (MappedInputManager drops it rather than injecting a side-key press).
  {
    const uint8_t swipe = mappedInput.wasReaderSwipe();
    if (swipe < CrossPointSettings::READER_SWIPE_COUNT) {
      const uint8_t action = SETTINGS.effectiveReaderSwipeAction(swipe);
      if (!ReaderUtils::pageTurnTapPaused(action)) {
        dispatchingSwipe = swipe;
        executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(action));
        dispatchingSwipe = CrossPointSettings::READER_SWIPE_COUNT;
      }
      return;
    }
  }

  // ── Screen tap zones and the home key (configurable reader actions) ───────
  switch (mappedInput.wasTapZone()) {
    case MappedInputManager::TapZone::Left:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapLeft)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapLeft))) return;
      break;
    case MappedInputManager::TapZone::Middle:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapMiddle)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapMiddle))) return;
      break;
    case MappedInputManager::TapZone::Right:
      if (ReaderUtils::pageTurnTapPaused(SETTINGS.readerTapRight)) break;
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerTapRight))) return;
      break;
    case MappedInputManager::TapZone::None:
      break;
  }
  switch (mappedInput.homeKeyGesture()) {
    case MappedInputManager::HomeKeyGesture::Tap:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerShortPressHome))) return;
      break;
    case MappedInputManager::HomeKeyGesture::DoubleTap:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.readerDoubleTapHome))) return;
      break;
    case MappedInputManager::HomeKeyGesture::LongPress:
      if (executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(SETTINGS.effectiveReaderLongPressHome())))
        return;
      break;
    case MappedInputManager::HomeKeyGesture::None:
      break;
  }
#endif

  // ── Tilt sensor: always page forward/back regardless of button mapping ───
  {
    const auto tilt = ReaderUtils::detectTiltPageTurn();
    if (tilt.next) {
      executeReaderAction(CrossPointSettings::READER_ACTION_PAGE_FORWARD);
    } else if (tilt.prev) {
      executeReaderAction(CrossPointSettings::READER_ACTION_PAGE_BACK);
    }
  }

  // Idle only: every button action above returns early, so reaching here means the
  // reader is sitting on a settled page — the right moment to bring a wanted-but-
  // torn-down Bluetooth stack back (frees the chapter layout, so keep it off the
  // input path).
  maybeAutoRestoreBluetooth();
  maybeRefreshForRemoteConnect();
}

void EpubReaderActivity::maybeRefreshForRemoteConnect() {
  const bool connected = BluetoothHIDManager::getInstance().hasConnectedDevice();
  // Connect only. A disconnect also happens every time a section build or sync
  // tears the stack down, and redrawing for those would stack a second render
  // on top of the one the build already does; the next page turn catches it.
  if (!connected || statusBarShowsRemote) {
    return;
  }
  statusBarShowsRemote = true;  // one request per connect, even before the render lands
  if (SETTINGS.statusBarHidden || !SETTINGS.statusBarElementPlaced(CrossPointSettings::SB_ELEM_BLUETOOTH) || !section) {
    return;
  }
  LOG_DBG("BT", "Remote connected, redrawing page for the status bar icon");
  requestUpdate();
}

// Translate an absolute percent into a spine index plus a normalized position
// within that spine so we can jump after the section is loaded.
void EpubReaderActivity::openPageSelection() {
  if (!epub || publisherPageCount == 0) return;
  const std::string& cachePath = epub->getCachePath();

  // Start the picker near where the reader is. The list is in document order,
  // so the entries of this chapter are one run: [first, next). Which of them
  // the current screen falls on is interpolated from the position in the
  // chapter rather than looked up -- resolving every anchor of the run would
  // be one section-file scan each, for a number the user is about to change.
  const auto spine = static_cast<uint16_t>(std::clamp(currentSpineIndex, 0, static_cast<int>(UINT16_MAX) - 1));
  const uint16_t first = PageList::lowerBoundSpine(cachePath, publisherPageCount, spine);
  const uint16_t next = PageList::lowerBoundSpine(cachePath, publisherPageCount, static_cast<uint16_t>(spine + 1));
  uint16_t initial = first;
  if (next > first) {
    if (section && section->pageCount > 0) {
      initial = static_cast<uint16_t>(first + static_cast<uint32_t>(next - first) *
                                                  static_cast<uint32_t>(section->currentPage) /
                                                  static_cast<uint32_t>(section->pageCount));
    }
  } else if (first > 0) {
    initial = static_cast<uint16_t>(first - 1);  // no page starts in this chapter: the last one before it
  }
  if (initial >= publisherPageCount) initial = static_cast<uint16_t>(publisherPageCount - 1);

  startActivityForResult(
      std::make_unique<EpubReaderPageSelectionActivity>(renderer, mappedInput, cachePath, publisherPageCount, initial),
      [this](const ActivityResult& result) {
        if (!result.isCancelled) {
          jumpToPublisherPage(static_cast<uint16_t>(std::get<PageResult>(result.data).page));
        }
      });
}

void EpubReaderActivity::jumpToPublisherPage(const uint16_t index) {
  if (!epub) return;
  PageList::Entry entry;
  if (!PageList::read(epub->getCachePath(), index, entry) || entry.spineIndex >= epub->getSpineItemsCount()) {
    LOG_ERR("ERS", "Page list entry %u unusable", index);
    requestUpdate();
    return;
  }
  LOG_DBG("ERS", "Go to page '%s': spine %u anchor '%s'", entry.label, entry.spineIndex, entry.anchor);
  {
    RenderLock lock(*this);
    // Same route a footnote or TOC link takes: the render resolves the anchor
    // to a screen once the chapter is laid out, and falls back to the
    // chapter's first screen when the id is not in its anchor map.
    pendingAnchor = entry.anchor;
    currentSpineIndex = entry.spineIndex;
    nextPageNumber = 0;
    section.reset();
  }
  requestUpdate();
}

void EpubReaderActivity::jumpToPercent(int percent) {
  if (!epub) {
    return;
  }
  clearQueuedPageTurns();

  const size_t bookSize = epub->getBookSize();
  if (bookSize == 0) {
    return;
  }

  // Normalize input to 0-100 to avoid invalid jumps.
  percent = clampPercent(percent);

  // Convert percent into a byte-like absolute position across the spine sizes.
  // Use an overflow-safe computation: (bookSize / 100) * percent + (bookSize % 100) * percent / 100
  size_t targetSize =
      (bookSize / 100) * static_cast<size_t>(percent) + (bookSize % 100) * static_cast<size_t>(percent) / 100;
  if (percent >= 100) {
    // Ensure the final percent lands inside the last spine item.
    targetSize = bookSize - 1;
  }

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount == 0) {
    return;
  }

  // First spine item whose end offset reaches the absolute position (last item if none does).
  const int targetSpineIndex =
      findSpineForSize(spineCount, targetSize, [this](int index) { return epub->getCumulativeSpineItemSize(index); });
  const size_t prevCumulative = targetSpineIndex > 0 ? epub->getCumulativeSpineItemSize(targetSpineIndex - 1) : 0;

  const size_t cumulative = epub->getCumulativeSpineItemSize(targetSpineIndex);
  const size_t spineSize = (cumulative > prevCumulative) ? (cumulative - prevCumulative) : 0;
  // Store a normalized position within the spine so it can be applied once loaded.
  pendingSpineProgress =
      (spineSize == 0) ? 0.0f : static_cast<float>(targetSize - prevCumulative) / static_cast<float>(spineSize);
  if (pendingSpineProgress < 0.0f) {
    pendingSpineProgress = 0.0f;
  } else if (pendingSpineProgress > 1.0f) {
    pendingSpineProgress = 1.0f;
  }

  // Reset state so render() reloads and repositions on the target spine.
  {
    RenderLock lock(*this);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    pendingPercentJump = true;
    section.reset();
  }
}

void EpubReaderActivity::toggleBluetoothFromReader() {
  auto& btMgr = BluetoothHIDManager::getInstance();
  const bool turningOn = !btMgr.isEnabled();
  // Record the user's intent up front. When turning on, this arms maybeAutoRestore()
  // so the stack comes back by itself after the memory-critical operations that tear
  // it down (chapter/section build, sync); when turning off, it disarms that restore
  // so the stack stays down.
  btMgr.setBluetoothWanted(turningOn);
  {
    RenderLock lock(*this);
    // BLE enable is the known freeze risk (loop WDT reboot skips onExit()).
    flushProgress();
    if (SETTINGS.darkMode) renderer.invertScreen();
    GUI.drawPopup(renderer, turningOn ? tr(STR_BT_TURNING_ON) : tr(STR_BT_TURNING_OFF));
    // drawPopup() has already pushed this frame; repainting the identical
    // buffer in light mode is a wasted refresh. Dark mode still refreshes: it
    // re-inverts first, so that frame differs from the one drawPopup showed.
    if (SETTINGS.darkMode) {
      renderer.invertScreen();
      renderer.displayBuffer();
    }
  }
  if (turningOn) {
    // The BLE stack wants ~56KB and the page must still be renderable
    // afterwards. Free the chapter layout (reloads from cache), the book
    // metadata (reloaded below) and the glyph cache (re-warms) before
    // starting it. The Epub release matters as much as the section's: with
    // its spine/TOC strings resident the controller's chunks interleave
    // with them, and the free heap left for the next render is shredded —
    // single-digit KB with no glyph-buffer-sized block on the X3.
    const std::string epubPath = epub ? epub->getPath() : std::string();
    {
      RenderLock lock(*this);
      if (section) {
        nextPageNumber = section->currentPage;
        cachedChapterTotalPageCount = section->pageCount;
        section.reset();
      }
      epub.reset();
    }
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->clearCache();
    }
    if (!btMgr.enable()) {
      // A memory refusal is real and nothing left in the reader can undo it: the
      // controller needs one >=30KB contiguous block, and a BLE session that has
      // been torn down leaves small allocations scattered through the working
      // region that cap the largest block well below that (measured on-device:
      // ~17KB largest with ~82KB free). By this point the chapter layout, the
      // Epub and the glyph cache are already freed, so there is nothing more to
      // give up — only a fresh heap carries the stack and the book at once.
      //
      // Say so and let the user decide. Rebooting the device out from under
      // someone who is reading is not ours to take: it costs the page they are
      // on to a mechanism they never asked for, and it fails silently when the
      // fresh heap is still not enough.
      const bool restartWouldHelp =
          btMgr.lastStatus == BtStatus::HeapFragmented || btMgr.lastStatus == BtStatus::NotEnoughMemory;
      RenderLock lock(*this);
      if (SETTINGS.darkMode) renderer.invertScreen();
      GUI.drawPopup(renderer, restartWouldHelp ? tr(STR_BT_RESTART_FOR_MEMORY) : tr(STR_BT_ENABLE_FAILED));
      // As above: drawPopup() already displayed; only dark mode's re-inverted frame differs.
      if (SETTINGS.darkMode) {
        renderer.invertScreen();
        renderer.displayBuffer();
      }
      vTaskDelay(2500 / portTICK_PERIOD_MS);
    }
    // The Epub comes back whether or not enable() succeeded — the reader
    // can't render without it.
    if (!epubPath.empty() && !reloadEpubAfterBluetooth(epubPath)) {
      return;
    }
  } else {
    btMgr.disable();
  }
  pagesUntilFullRefresh = 1;
  requestUpdate();
}

void EpubReaderActivity::maybeAutoRestoreBluetooth() {
  auto& btMgr = BluetoothHIDManager::getInstance();
  // Cheap outs first — most idle frames leave here immediately.
  if (btMgr.isEnabled() || !btMgr.isBluetoothWanted()) {
    return;
  }
  // Only restore when a chapter is resident: freeing it is what buys the
  // controller's contiguous block, so this guarantees we NEVER enable() on an
  // un-freed (possibly fragmented) heap — the exact state that hangs controller
  // init. If section is null (mid-build / empty chapter) we simply wait.
  if (!section || !epub) {
    return;
  }
  // Let the page settle before doing a heap-freeing restore: it avoids stacking a
  // re-render on top of a chapter-turn burst, and gives the section build's
  // transient allocations time to free so the controller's contiguous block is
  // actually there. This is the "wait longer after a chapter loads" the X3 needs.
  static constexpr unsigned long BT_AUTO_RESTORE_SETTLE_MS = 3000;
  if (millis() - lastPageTurnTime < BT_AUTO_RESTORE_SETTLE_MS) {
    return;
  }
  // Gate + rate-limit live in the manager (wanted, not paused, WiFi settle).
  if (!btMgr.beginAutoRestoreAttempt()) {
    return;
  }

  LOG_INF("BT", "Auto-restoring Bluetooth: freeing chapter layout for the controller's heap");
  // Free exactly what the manual toggle frees — the resident chapter layout, the
  // Epub and the glyph cache — so esp_bt_controller_init() gets its >=30KB
  // contiguous block AND the post-enable heap isn't shredded around the spine/TOC
  // strings. The position is preserved; the section reloads from cache on the
  // redraw below and the Epub is reloaded here.
  const std::string epubPath = epub->getPath();
  {
    RenderLock lock(*this);
    if (section) {
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
      section.reset();
    }
    epub.reset();
  }
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }
  if (!btMgr.enable()) {
    // A memory refusal will not have cleared five seconds later: this path has
    // already freed everything it owns. Retrying on the short clock would free
    // the chapter and reload the Epub once per cycle for nothing, so hold off
    // for the same interval the degraded-heap render guard uses.
    const bool memoryRefusal =
        btMgr.lastStatus == BtStatus::NotEnoughMemory || btMgr.lastStatus == BtStatus::HeapFragmented;
    LOG_INF("BT", "Auto-restore enable() failed (heap still too tight); retrying %s",
            memoryRefusal ? "after the long hold-off" : "after backoff");
    if (memoryRefusal) {
      btMgr.deferAutoRestore(BT_GUARD_RESTORE_DEFER_MS);
    }
  }
  // The Epub comes back whether or not enable() succeeded — the reader can't
  // render without it.
  if (!reloadEpubAfterBluetooth(epubPath)) {
    return;
  }
  // Redraw: reloads the section from cache (images stay suppressed while wanted, so
  // the page looks identical) and clears the transiently-null section state.
  requestUpdate();
}

bool EpubReaderActivity::reloadEpubAfterBluetooth(const std::string& epubPath) {
  RenderLock lock(*this);
  epub = std::make_shared<Epub>(epubPath, "/.crosspoint");
  // Framebuffer-leased inflate dictionary: this reload runs right after the BLE
  // stack's ~56KB landed, when the heap can't spare the inflate scratch malloc
  // (see ReaderActivity::loadEpub).
  InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
  if (!epub->load(true, SETTINGS.embeddedStyle == 0)) {
    LOG_ERR("BT", "Failed to reload epub after Bluetooth enable");
    onGoHome();
    return false;
  }
  return true;
}

void EpubReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  switch (action) {
    case EpubReaderMenuActivity::MenuAction::TOGGLE_BLUETOOTH: {
      toggleBluetoothFromReader();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER: {
      const int spineIdx = currentSpineIndex;
      const std::string path = epub->getPath();
      startActivityForResult(
          std::make_unique<EpubReaderChapterSelectionActivity>(renderer, mappedInput, epub, path, spineIdx),
          [this](const ActivityResult& result) {
            if (!result.isCancelled) {
              // Always reload, even for the current spine: re-selecting the chapter you're in
              // should go to its start, and subchapters in the same file differ only by anchor.
              const auto& chapter = std::get<ChapterResult>(result.data);
              RenderLock lock(*this);
              pendingAnchor = chapter.tocIndex >= 0 ? epub->getTocItem(chapter.tocIndex).anchor : std::string();
              currentSpineIndex = chapter.spineIndex;
              nextPageNumber = 0;
              section.reset();
            }
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::FOOTNOTES: {
      if (currentPageFootnotes.empty()) {
        openFootnoteList();  // its "no footnotes on this page" screen
      } else {
        openFootnoteSelect();
      }
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT: {
      float bookProgress = 0.0f;
      if (epub && epub->getBookSize() > 0 && section && section->pageCount > 0) {
        const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(section->pageCount);
        bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f;
      }
      const int initialPercent = clampPercent(static_cast<int>(bookProgress + 0.5f));
      startActivityForResult(
          std::make_unique<EpubReaderPercentSelectionActivity>(renderer, mappedInput, initialPercent),
          [this](const ActivityResult& result) {
            if (!result.isCancelled) {
              jumpToPercent(std::get<PercentResult>(result.data).percent);
            }
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_TO_PAGE:
      openPageSelection();
      break;
    case EpubReaderMenuActivity::MenuAction::BOOKMARKS: {
      const int currentSpinePageCount = section ? section->pageCount : 0;
      startActivityForResult(std::make_unique<EpubReaderBookmarksActivity>(renderer, mappedInput, epub, epub->getPath(),
                                                                           currentSpineIndex, currentSpinePageCount),
                             [this](const ActivityResult& result) {
                               reloadBookmarkCache();
                               if (!result.isCancelled) {
                                 const auto& jump = std::get<SyncResult>(result.data);
                                 RenderLock lock(*this);
                                 currentSpineIndex = jump.spineIndex;
                                 nextPageNumber = jump.page;
                                 section.reset();
                               }
                               requestUpdate();
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::ADD_BOOKMARK: {
      const auto bookmarkResult = addBookmark();
      if (bookmarkResult != BookmarkToggleResult::None) {
        bookmarkMessageWasRemoval = (bookmarkResult == BookmarkToggleResult::Removed);
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
      }
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SAVE_CLIPPING:
      startClipSelection();
      break;
    case EpubReaderMenuActivity::MenuAction::LOOK_UP:
      openDictionaryLookup();
      break;
    case EpubReaderMenuActivity::MenuAction::VIEW_CLIPPINGS: {
      startActivityForResult(
          std::make_unique<EpubReaderClippingListActivity>(renderer, mappedInput, CLIPPINGS.getClippings()),
          [this](const ActivityResult& result) {
            // get_if: a default ActivityResult is not cancelled but holds monostate, and
            // std::get on the wrong alternative aborts under -fno-exceptions.
            const auto* jump = result.isCancelled ? nullptr : std::get_if<ClippingJumpResult>(&result.data);
            if (jump) {
              handleClippingJump(*jump);
            } else {
              requestUpdate();
            }
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
        auto p = section->loadPageFromSectionFile();
        if (p) {
          std::string fullText;
          for (const auto& el : p->elements) {
            if (el->getTag() == TAG_PageLine) {
              const auto& line = static_cast<const PageLine&>(*el);
              if (line.getBlock()) {
                const auto& block = *line.getBlock();
                for (uint16_t i = 0; i < block.wordCount(); i++) {
                  if (!fullText.empty()) fullText += " ";
                  fullText += block.wordText(i);
                }
              }
            }
          }
          if (!fullText.empty()) {
            startActivityForResult(std::make_unique<QrDisplayActivity>(renderer, mappedInput, fullText),
                                   [this](const ActivityResult& result) {});
            break;
          }
        }
      }
      // If no text or page loading failed, just close menu
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::NEARBY_POSITION_SYNC: {
      const int currentPage = section ? section->currentPage : nextPageNumber;
      const int totalPages = section ? section->pageCount : std::max(1, cachedChapterTotalPageCount);
      std::optional<uint16_t> paragraphIndex;
      if (section && currentPage >= 0 && currentPage < section->pageCount) {
        if (const auto pIdx = section->getParagraphIndexForPage(static_cast<uint16_t>(currentPage))) {
          paragraphIndex = *pIdx;
        }
      }

      CrossPointPosition localPos = {currentSpineIndex, currentPage, totalPages};
      if (paragraphIndex.has_value()) {
        localPos.paragraphIndex = *paragraphIndex;
        localPos.hasParagraphIndex = true;
      }
      KOReaderPosition localKoPos = ProgressMapper::toKOReader(epub, localPos);
      const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex);
      std::string localChapterName = (tocIdx >= 0) ? epub->getTocItem(tocIdx).title : "";
      const std::string savedEpubPath = epub->getPath();

      // Land the current position before handing over: the sync screen reboots
      // back into the book on the way out, so anything still only in memory here
      // would be lost even when the user cancels.
      {
        RenderLock lock(*this);  // render() may be mid-noteProgress on the other task
        saveProgress(currentSpineIndex, currentPage, totalPages);
      }

      // ESP-NOW brings the WiFi stack up (~40KB) inside a reader that is already
      // holding a laid-out section. Drop the section first.
      LOG_DBG("NBPS", "Releasing section for nearby position sync (heap before: %u)", (unsigned)ESP.getFreeHeap());
      {
        RenderLock lock(*this);
        if (section) {
          nextPageNumber = section->currentPage;
        }
        section.reset();
      }
      LOG_DBG("NBPS", "Section released for nearby position sync (heap after: %u)", (unsigned)ESP.getFreeHeap());

      // No result handler: the sync screen writes any accepted position to
      // progress.bin itself and silent-reboots into the book (onExit runs before
      // a popped activity's handler, so a SyncResult would never be delivered).
      startActivityForResult(
          std::make_unique<NearbyBookPositionSyncActivity>(
              renderer, mappedInput, epub, savedEpubPath, currentSpineIndex, currentPage, totalPages,
              std::move(localKoPos), std::move(localChapterName), KOREADER_STORE.getMatchMethod(), paragraphIndex),
          nullptr);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      {
        RenderLock lock(*this);
        if (epub && section) {
          uint16_t backupSpine = currentSpineIndex;
          uint16_t backupPage = section->currentPage;
          uint16_t backupPageCount = section->pageCount;
          section.reset();
          epub->clearCache();
          epub->setupCacheDir();
          reloadBookmarkCache();
          saveProgress(backupSpine, backupPage, backupPageCount);
        }
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DARK_MODE:
      executeReaderAction(CrossPointSettings::READER_ACTION_DARK_MODE);
      break;
    case EpubReaderMenuActivity::MenuAction::SCREENSHOT: {
      {
        RenderLock lock(*this);
        pendingScreenshot = true;
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::READER_CONTROLS: {
      startActivityForResult(std::make_unique<ReaderControlsActivity>(renderer, mappedInput),
                             [this](const ActivityResult&) {
                               requestUpdate();  // button mappings may have changed — refresh hint labels
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::STATUS_BAR: {
      // The status bar's text size and top margin change the page area, so drop
      // the laid-out chapter first, as Font & Layout does: the reader repaginates
      // on return (a cache hit when the page area came back unchanged).
      reflowCurrentChapter();
      startActivityForResult(std::make_unique<StatusBarSettingsActivity>(renderer, mappedInput),
                             [this](const ActivityResult&) {
                               pagesUntilFullRefresh = 1;  // the bar area changed under a fast turn
                               requestUpdate();
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::CUSTOMISE_MENU: {
      // The menu is rebuilt from SETTINGS.readerMenuVisible every time it opens,
      // so there is nothing to refresh here beyond the reader behind it.
      startActivityForResult(std::make_unique<ReaderMenuSettingsActivity>(renderer, mappedInput),
                             [this](const ActivityResult&) { requestUpdate(); });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::FONT_LAYOUT:
    case EpubReaderMenuActivity::MenuAction::BOOK_SETTINGS: {
      // Font & Layout edits the GLOBAL settings, Book Settings this book's own.
      // Same editor either way; it lays out a sample text, never the book, so
      // the only copy of the book in memory stays the reader's.
      const bool perBook = (action == EpubReaderMenuActivity::MenuAction::BOOK_SETTINGS);
      // Drop the laid-out chapter BEFORE the editor opens rather than after it
      // closes: the reader repaginates on return regardless, and the editor
      // (preview snapshot, SD-font sample glyphs) then has that heap to itself.
      reflowCurrentChapter();
      if (!perBook) {
        // Show the editor the global values, not this book's overrides.
        BookSettings::suspend();
      }
      startActivityForResult(
          std::make_unique<FontLayoutPreviewActivity>(
              renderer, mappedInput,
              perBook ? FontLayoutPreviewActivity::Mode::Book : FontLayoutPreviewActivity::Mode::Global),
          [this](const ActivityResult&) {
            // No-op unless suspended above: the book's overrides go back on top
            // of whatever the global editor left.
            BookSettings::resume();
            // Either editor may leave a different font active than the one the
            // book is read in (the global one after a global edit, the book's
            // after "Use Global Settings").
            ensureSdFontLoaded();
            // The preview restores the renderer to its entry orientation on exit;
            // re-apply the (possibly changed) reader orientation. The chapter is
            // already marked for repagination with the new settings.
            ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
            requestUpdate();
          });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SYNC: {
      // An upload also updates Hardcover, which reads the stats record.
      recordStatsProgress();
      std::string epubPath = epub->getPath();
      uint32_t bookId = BookFusionBookIdStore::loadBookId(epubPath.c_str());

      if (bookId != 0 && BF_TOKEN_STORE.hasToken()) {
        // BookFusion book with a valid account. Full-screen WiFi selection,
        // then full-screen sync activity. Mirrors the KOReader sync flow so
        // the two paths feel consistent.
        const int currentPage = section ? section->currentPage : nextPageNumber;
        const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;
        const int spineIndex = currentSpineIndex;
        startActivityForResult(
            std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
            [this, bookId, spineIndex, currentPage, totalPages](const ActivityResult& result) {
              if (result.isCancelled) return;
              startActivityForResult(
                  std::make_unique<BookFusionSyncActivity>(renderer, mappedInput, epub, bookId, spineIndex, currentPage,
                                                           totalPages, BookFusionSyncActivity::Direction::ASK),
                  [this](const ActivityResult& syncResult) {
                    if (syncResult.isCancelled) return;
                    const auto& sync = std::get<SyncResult>(syncResult.data);
                    RenderLock lock(*this);
                    currentSpineIndex = sync.spineIndex;
                    nextPageNumber = 0;
                    cachedChapterTotalPageCount = 0;
                    pendingPageJump.reset();
                    if (sync.intraSpineProgress >= 0.0f) {
                      pendingSpineProgress = sync.intraSpineProgress;
                      pendingPercentJump = true;
                    } else {
                      nextPageNumber = sync.page;
                    }
                    section.reset();
                    pagesUntilFullRefresh = 1;  // full refresh on the post-sync redraw
                  });
            });
      } else if (KOREADER_STORE.hasCredentials()) {
        // KOReader fallback. KOReaderSyncActivity already runs its own full-
        // screen WiFi selection, then shows its comparison screen and asks
        // which way to sync.
        const int currentPage = section ? section->currentPage : nextPageNumber;
        const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;
        const CrossPointPosition localPos = koSyncLocalPosition(currentPage, totalPages);
        std::optional<uint16_t> paragraphIndex;
        if (localPos.hasParagraphIndex) paragraphIndex = localPos.paragraphIndex;
        std::optional<uint32_t> visibleTextOffset;
        if (localPos.hasVisibleTextOffset) visibleTextOffset = localPos.visibleTextOffset;
        const auto direction = KOReaderSyncActivity::Direction::ASK;
        {
          // KOReaderSyncActivity exits by silent-restarting into the book, which
          // skips onExit(): land the debounced position first.
          RenderLock lock(*this);
          flushProgress();
        }
        startActivityForResult(
            std::make_unique<KOReaderSyncActivity>(renderer, mappedInput, epub, epub->getPath(), currentSpineIndex,
                                                   currentPage, totalPages, paragraphIndex, direction,
                                                   visibleTextOffset),
            [this](const ActivityResult& result) {
              if (!result.isCancelled) {
                const auto& sync = std::get<SyncResult>(result.data);
                if (currentSpineIndex != sync.spineIndex || (section && section->currentPage != sync.page)) {
                  RenderLock lock(*this);
                  currentSpineIndex = sync.spineIndex;
                  nextPageNumber = sync.page;
                  cachedChapterTotalPageCount = 0;
                  pendingPageJump.reset();
                  saveProgress(currentSpineIndex, nextPageNumber, 0);
                  section.reset();
                }
              }
            });
      } else {
        // No backend for this book: the row shows anyway (buildMenuItems), so
        // say why rather than doing nothing. Reuses the transient reader popup.
        LOG_INF("BFS", "Sync: no provider for this book (bookId=%lu token=%d koreader=%d)", (unsigned long)bookId,
                (int)BF_TOKEN_STORE.hasToken(), (int)KOREADER_STORE.hasCredentials());
        dictionaryMessage =
            BF_TOKEN_STORE.hasToken() ? StrId::STR_SYNC_NOT_LINKED_POPUP : StrId::STR_SYNC_NOT_SET_UP_POPUP;
        showDictionaryMessage = true;
        dictionaryMessageTime = millis();
        requestUpdate();
      }
      break;
    }
  }
}

void EpubReaderActivity::applyOrientation(const uint8_t orientation) {
  // No-op if the selected orientation matches current settings.
  if (SETTINGS.orientation == orientation) {
    return;
  }
  clearQueuedPageTurns();

  // Preserve current reading position so we can restore after reflow.
  {
    RenderLock lock(*this);
    if (section) {
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }

    // Persist the selection so the reader keeps the new orientation on next launch.
    SETTINGS.orientation = orientation;
    SETTINGS.saveToFile();

    // Update renderer orientation to match the new logical coordinate system.
    ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);

    // Reset section to force re-layout in the new orientation.
    section.reset();
  }
}

void EpubReaderActivity::reflowCurrentChapter() {
  clearQueuedPageTurns();
  RenderLock lock(*this);
  if (section) {
    // Preserve the current reading position across the reflow.
    cachedSpineIndex = currentSpineIndex;
    cachedChapterTotalPageCount = section->pageCount;
    nextPageNumber = section->currentPage;
  }
  // Reset section to force re-layout with the new settings on the next render.
  section.reset();
}

void EpubReaderActivity::toggleAutoPageTurn(const uint8_t selectedPageTurnOption) {
  if (selectedPageTurnOption == 0 || selectedPageTurnOption >= PAGE_TURN_DURATIONS_MS.size()) {
    automaticPageTurnActive = false;
    autoPageTurnMode = false;
    return;
  }

  unsigned long duration;
  if (selectedPageTurnOption == 1) {
    // Auto mode: use calibrated reading speed; disable if uncalibrated
    if (SETTINGS.readingSpeedSecondsPerPage == 0) {
      automaticPageTurnActive = false;
      autoPageTurnMode = false;
      return;
    }
    duration = static_cast<unsigned long>(SETTINGS.readingSpeedSecondsPerPage) * 1000UL;
    autoPageTurnMode = true;
  } else {
    duration = PAGE_TURN_DURATIONS_MS[selectedPageTurnOption];
    autoPageTurnMode = false;
  }

  lastPageTurnTime = millis();
  pageTurnDuration = duration;
  automaticPageTurnActive = true;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  // resets cached section so that space is reserved for auto page turn indicator when None or progress bar only
  if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
    // Preserve current reading position so we can restore after reflow.
    RenderLock lock(*this);
    if (section) {
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    section.reset();
  }
}

void EpubReaderActivity::applySlideSwitch() {
  using A = CrossPointSettings;
  if (!gpio.hasToggleSwitch()) return;
  const uint8_t action = SETTINGS.readerSlideSwitch;
  if (!A::isReaderOnlySwitchAction(action)) return;
  const bool on = gpio.isToggleSwitchOn();
  // Act on the position last APPLIED, not on an edge: entering a book with the
  // switch on starts the function, and a menu toggle of it is left alone until
  // the switch next moves.
  if (slideSwitchAppliedAction == action && slideSwitchAppliedOn == static_cast<int8_t>(on)) return;
  slideSwitchAppliedAction = action;
  slideSwitchAppliedOn = on;
  LOG_INF("SWITCH", "Reader slide switch %s -> action %u", on ? "on" : "off", action);

  if (action == A::READER_ACTION_TOGGLE_BLUETOOTH) {
    auto& btMgr = BluetoothHIDManager::getInstance();
    if (on) {
      // Wanted but torn down for a section build: auto-restore brings it back.
      if (!btMgr.isEnabled() && !btMgr.isBluetoothWanted()) toggleBluetoothFromReader();
    } else if (btMgr.isEnabled()) {
      toggleBluetoothFromReader();
    } else if (btMgr.isBluetoothWanted()) {
      btMgr.setBluetoothWanted(false);  // disarm a pending auto-restore
    }
    return;
  }

  // READER_ACTION_AUTO_PAGE_TURN: on = restart at the last speed used.
  if (automaticPageTurnActive == on) return;
  if (on) {
    uint8_t option = SETTINGS.autoPageTurnLast;
    const bool usable = option >= 1 && option < PAGE_TURN_DURATIONS_MS.size() &&
                        (option != 1 || SETTINGS.readingSpeedSecondsPerPage > 0);
    // Same fallback as the Auto Page Turn action: reading speed when calibrated.
    if (!usable) option = SETTINGS.readingSpeedSecondsPerPage > 0 ? 1 : 2;
    toggleAutoPageTurn(option);
  } else {
    toggleAutoPageTurn(0);
  }
  requestUpdate();
}

namespace {
// Most turns held while a page renders. Enough to skip ahead on purpose; small enough that
// leaning on a button through a slow render cannot run away through the chapter.
constexpr int8_t MAX_QUEUED_PAGE_TURNS = 5;
// requestUpdate() only raises a flag: the render task takes the RenderLock a moment later, so
// right after a turn RenderLock::peek() still reads "idle". Presses inside this window are
// treated as arriving mid-render, which keeps pageTurn() from moving section->currentPage
// under a render that is just starting.
constexpr unsigned long PAGE_TURN_SETTLE_MS = 200UL;
}  // namespace

void EpubReaderActivity::requestPageTurn(const bool isForwardTurn) {
  // While the chapter is still being indexed a turn is applied at once (pageTurn's build
  // branch moves the target page; the render pass shows it when the build reaches it), never
  // queued: the queue's drain crosses chapters on a half-built page count.
  if (sectionBuildActive.load(std::memory_order_relaxed)) {
    clearQueuedPageTurns();
    if (!RenderLock::peek() && section) pageTurn(isForwardTurn);
    return;
  }

  const bool renderBusy = RenderLock::peek() || (millis() - lastPageTurnTime) < PAGE_TURN_SETTLE_MS;
  if (!renderBusy && queuedPageTurns == 0) {
    pageTurn(isForwardTurn);
    return;
  }

  // Net count: a press against the queued direction takes one queued turn back, exactly as
  // it would if both had been applied in turn.
  const int next = queuedPageTurns + (isForwardTurn ? 1 : -1);
  queuedPageTurns = static_cast<int8_t>(std::clamp<int>(next, -MAX_QUEUED_PAGE_TURNS, MAX_QUEUED_PAGE_TURNS));
}

bool EpubReaderActivity::drainQueuedPageTurns() {
  if (queuedPageTurns == 0) return false;
  if (sectionBuildActive.load(std::memory_order_relaxed)) {
    // The turn that crossed into this chapter started a build; presses from here on go
    // straight to pageTurn (see requestPageTurn).
    clearQueuedPageTurns();
    return false;
  }
  if (RenderLock::peek() || (millis() - lastPageTurnTime) < PAGE_TURN_SETTLE_MS) return false;

  // Nothing to turn in: no chapter loaded and no render coming to load one (a failed build),
  // or the end-of-book screen, where a forward press means "go home" and must be a real one.
  if (!epub || !section || currentSpineIndex >= epub->getSpineItemsCount()) {
    clearQueuedPageTurns();
    return false;
  }

  // All queued turns in one go, so the panel refreshes once for the page the reader asked
  // for instead of once per page skipped. A turn that crosses a chapter boundary drops the
  // section; the rest stay queued and are applied once the new chapter has rendered.
  bool turned = false;
  while (queuedPageTurns != 0 && section) {
    const bool forward = queuedPageTurns > 0;
    if (!forward && currentSpineIndex == 0 && section->currentPage == 0) {
      clearQueuedPageTurns();  // already on the first page of the book
      break;
    }
    queuedPageTurns = static_cast<int8_t>(queuedPageTurns + (forward ? -1 : 1));
    pageTurn(forward);
    turned = true;
  }
  return turned;
}

void EpubReaderActivity::pageTurn(bool isForwardTurn) {
  ReaderUtils::updateReadingSpeed(readingSpeedLastTurnMs);
  sessionPageTurns++;
  READING_STATS.noteActivity();
  PowerHistory::recordReaderPageTurn();
  // Every path below ends in a render (a page, the next chapter's build pass or the end-of-book
  // screen), so the panel's power-on can start now and run under the page load and render.
  ReaderUtils::prewarmPanelForTurn(renderer);
  if (section->hasActiveBuild()) {
    // The chapter is still being laid out, so its page count is not known yet. Forward moves
    // the target optimistically (the popup covers it until the build gets there; completion
    // clamps a target past the end to the last page). Back past the first page leaves the
    // chapter, which abandons the build.
    if (isForwardTurn) {
      section->currentPage++;
    } else if (section->currentPage > 0) {
      section->currentPage--;
    } else if (currentSpineIndex > 0) {
      RenderLock lock(*this);
      nextPageNumber = 0;
      pendingPageJump = std::numeric_limits<uint16_t>::max();
      currentSpineIndex--;
      section.reset();
    }
    lastPageTurnTime = millis();
    requestUpdate();
    return;
  }
  if (isForwardTurn) {
    if (section->currentPage < section->pageCount - 1) {
      section->currentPage++;
    } else {
      // We don't want to delete the section mid-render, so grab the semaphore
      {
        RenderLock lock(*this);
        nextPageNumber = 0;
        currentSpineIndex++;
        section.reset();
      }
    }
  } else {
    if (section->currentPage > 0) {
      section->currentPage--;
    } else if (currentSpineIndex > 0) {
      // We don't want to delete the section mid-render, so grab the semaphore
      {
        RenderLock lock(*this);
        nextPageNumber = 0;
        pendingPageJump = std::numeric_limits<uint16_t>::max();
        currentSpineIndex--;
        section.reset();
      }
    }
  }

  // Persist reading-stats progress every few turns, on the main task (never from render(), which
  // races the stats store). updateProgress() debounces the actual SD write, so this only bounds
  // the calculateProgress() recompute. `section` is null right after a cross-spine turn — skip
  // those; the next in-section turn (or onExit) records. onExit() captures the final exact value.
  static constexpr uint32_t STATS_PROGRESS_EVERY_N_TURNS = 3;
  if (section && (sessionPageTurns % STATS_PROGRESS_EVERY_N_TURNS) == 0) {
    recordStatsProgress();
  }

  lastPageTurnTime = millis();

  // ── Autosync ─────────────────────────────────────────────────────────────
  // Deciding whether to push is cheap and never touches the network; the push
  // itself holds the main task for several seconds (WiFi association + TLS
  // handshake). Where that stall lands relative to the render is the whole
  // difference between "the page turn hung" and "the buttons were dead for a
  // moment while I was already reading", so the two boards order it
  // differently.
  const bool syncDue = autosyncDueThisTurn();

#if CROSSPOINT_TIGHT_HEAP
  // The push has to release the chapter layout to fit the TLS session, so it
  // cannot run after the render — the page it just drew would be gone and a
  // second full repaint would be needed to get it back. Sync first, draw once.
  // Returns false when the teardown could not reload the book and sent us Home
  // — the activity is finishing, so don't request another render.
  if (syncDue && !runAutosyncNow()) {
    return;
  }
  requestUpdate();
#else
  // Roomy board: the push keeps the section and Epub resident, so the page can
  // go up first. Wait for it to actually land on the panel (requestUpdate()
  // only sets a flag the manager acts on after this loop iteration, which would
  // put the render back behind the push) and push after.
  if (!syncDue) {
    requestUpdate();
    return;
  }
  requestUpdateAndWait();
  runAutosyncNow();
#endif
}

// TODO: Failure handling
namespace {
// Visible text of a laid-out word: skips the U+2003 paragraph-indent marker without copying.
const char* clipVisibleText(const char* text) { return clipword::hasEmSpacePrefix(text) ? text + 3 : text; }
}  // namespace

bool EpubReaderActivity::startClipSelection(const int anchorX, const int anchorY, const bool forLookup,
                                            const bool liveContact, const bool selectMode, const bool dragEntry,
                                            const bool clipOnDrag) {
  if (!section || !epub) {
    requestUpdate();
    return false;
  }

  int orientedMarginTop = 0, orientedMarginRight = 0, orientedMarginBottom = 0, orientedMarginLeft = 0;
  WordList clipWords;
  const int readerFontId = SETTINGS.getReaderFontId();
  int startPage = 0;
  std::string bookTitle;
  std::string author;
  std::string chapterTitle;

  {
    RenderLock lock(*this);
    if (!section || !epub) {
      requestUpdate();
      return false;
    }

    computeOrientedMargins(orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
    const int lineHeight = renderer.getLineHeight(readerFontId);
    startPage = section->currentPage;
    // A lookup is about the word on screen, so it builds only the visible page:
    // letting the cursor wander onto pages the reader is not showing would be
    // confusing, and the extra two pages are pure heap for a one-word pick.
    // Clips (select mode included) get the next two pages too, for a drag held
    // at the page edge to carry the range across (ClipSelectionActivity::dragPageTurn).
    const int pagesToLoad = forLookup ? 1 : std::min(3, section->pageCount - startPage);

    for (int pageIdx = 0; pageIdx < pagesToLoad; ++pageIdx) {
      section->currentPage = startPage + pageIdx;
      auto page = section->loadPageFromSectionFile();
      if (!page) break;

      // Counting pass over the in-memory page (no allocations) so the word vector and text
      // pool grow with one exact reserve per page. Letting push_back double through ~900
      // 48-byte entries previously demanded a ~46KB contiguous block mid-growth, which
      // abort()ed on the fragmented reader heap.
      size_t pageWordCount = 0;
      size_t pagePoolBytes = 0;
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& line = static_cast<const PageLine&>(*element);
        if (!line.getBlock()) continue;

        const auto& block = *line.getBlock();
        const uint16_t count = block.wordCount();
        for (uint16_t i = 0; i < count; ++i) {
          if (clipword::isBlank(clipVisibleText(block.wordText(i)))) continue;
          pageWordCount++;
          pagePoolBytes += block.wordTextLen(i) + 1;  // +1 for the '\0' terminator in the pool
        }
      }
      if (clipWords.textPool.size() + pagePoolBytes > UINT16_MAX) {
        // WordRef::textOffset is uint16_t; unreachable in practice (3 pages is ~12KB of text).
        LOG_ERR("CLIP", "Clipping text pool would exceed 64KB; stopping at page %d", pageIdx);
        break;
      }
      clipWords.words.reserve(clipWords.words.size() + pageWordCount);
      clipWords.textPool.reserve(clipWords.textPool.size() + pagePoolBytes);

      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& line = static_cast<const PageLine&>(*element);
        if (!line.getBlock()) continue;

        const auto& block = *line.getBlock();
        const uint16_t count = block.wordCount();
        // The font the line was laid out in: a block may override the reader font (a sized
        // heading on PSRAM boards), and the selection box has to cover the word as drawn.
        const int blockFontOverride = block.getBlockStyle().fontOverride;
        const int wordFontId = blockFontOverride != 0 ? blockFontOverride : readerFontId;
        const int wordLineHeight = blockFontOverride != 0 ? renderer.getLineHeight(wordFontId) : lineHeight;
        if (renderer.isSdCardFont(wordFontId) && count > 0) {
          uint8_t styleMask = 0;
          std::string joined;
          for (uint16_t i = 0; i < count; ++i) {
            styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(block.wordStyle(i)) & 0x03));
            joined += block.wordText(i);
          }
          renderer.ensureSdCardFontReady(wordFontId, joined.c_str(), styleMask);
        }
        for (uint16_t i = 0; i < count; ++i) {
          const char* wordText = block.wordText(i);
          if (clipword::isBlank(clipVisibleText(wordText))) continue;

          const auto textStyle = static_cast<EpdFontFamily::Style>(block.wordStyle(i) & ~EpdFontFamily::UNDERLINE);
          // With the line's own letter spacing, so the selection box covers the word as drawn.
          int wordWidth =
              renderer.getTextAdvanceX(wordFontId, wordText, textStyle, block.getBlockStyle().characterSpacing);
          if (wordWidth <= 0) continue;

          WordRef word;
          word.textOffset = static_cast<uint16_t>(clipWords.textPool.size());
          word.x = static_cast<int16_t>(orientedMarginLeft + line.xPos + block.wordXpos(i));
          word.y = static_cast<int16_t>(orientedMarginTop + line.yPos);
          if (i + 1 < count && block.wordXpos(i + 1) > block.wordXpos(i)) {
            wordWidth = std::min(wordWidth, static_cast<int>(block.wordXpos(i + 1) - block.wordXpos(i)));
          }
          word.w = static_cast<int16_t>(wordWidth);
          word.h = static_cast<int16_t>(wordLineHeight);
          word.pageIdx = static_cast<uint8_t>(pageIdx);
          word.style = textStyle;
          clipWords.textPool.append(wordText, block.wordTextLen(i));
          clipWords.textPool.push_back('\0');
          clipWords.words.push_back(word);
        }
      }
    }

    section->currentPage = startPage;

    // Mark paragraph starts (em-space indent, or a visibly indented first line) so exported
    // clipping text can insert paragraph breaks.
    auto endsWithHyphen = [](const char* word) {
      const size_t len = strlen(word);
      return len > 0 && word[len - 1] == '-';
    };
    const int indentThreshold = renderer.getLineHeight(readerFontId) / 2;
    int previousLineFirstIdx = -1;
    auto& words = clipWords.words;
    for (int i = 0; i < static_cast<int>(words.size()); ++i) {
      const bool newLine = i == 0 || words[i].pageIdx != words[i - 1].pageIdx || words[i].y != words[i - 1].y;
      if (!newLine) continue;

      const bool byEmSpace = clipword::hasEmSpacePrefix(clipWords.textOf(words[i]));
      const bool byIndent = !byEmSpace && previousLineFirstIdx >= 0 &&
                            words[i].x > words[previousLineFirstIdx].x + indentThreshold &&
                            !endsWithHyphen(clipWords.textOf(words[i - 1]));
      if (byEmSpace || byIndent) {
        words[i].paragraphStart = true;
      }
      previousLineFirstIdx = i;
    }

    const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
    if (tocIndex >= 0) {
      chapterTitle = epub->getTocItem(tocIndex).title;
    }
    bookTitle = epub->getTitle();
    author = epub->getAuthor();
  }

  if (clipWords.words.empty()) {
    // A hold on an all-image page is "no word under the finger", not an error:
    // leave the page exactly as it is.
    if (liveContact || dragEntry) return false;
    LOG_ERR(forLookup ? "DICT" : "CLIP", "No selectable words on current EPUB page");
    requestUpdate();
    return false;
  }

  // Tap-and-hold entry: resolve the touched point to a word on the visible page
  // (page 0 of the built list) and open with it selected and anchored.
  int initialCursorIdx = 0;
  bool preAnchored = false;
  if (anchorX >= 0 && anchorY >= 0) {
    const int idx = clipword::findWordAt(clipWords, 0, anchorX, anchorY);
    if (idx >= 0) {
      initialCursorIdx = idx;
      preAnchored = true;
    }
  }

  // A live contact is handed over on the word findWordAt resolves it to: the
  // one under the finger, or the nearest when the hold lands in a margin or the
  // gap between paragraphs. Only a page with no words does nothing at all.
  // The lookup preconditions are checked after that, so they are only ever
  // reported for a hold that would otherwise have looked something up.
  if (liveContact) {
    if (!preAnchored) return false;
    if (forLookup && !dictionaryLookupAllowed()) return false;
  }

  // A drag acts only on the word it lands on. findWordAt snaps to the nearest
  // word, which would make a margin or a blank line start a clip and leave no
  // way to swipe-turn the page, so the box is checked here. The slop covers the
  // gap between words and a finger landing a little off the glyphs.
  if (dragEntry) {
    if (!preAnchored) return false;
    constexpr int kTapSlop = 8;
    const WordRef& hit = clipWords.words[initialCursorIdx];
    if (anchorX < hit.x - kTapSlop || anchorX >= hit.x + hit.w + kTapSlop || anchorY < hit.y - kTapSlop ||
        anchorY >= hit.y + hit.h + kTapSlop) {
      return false;
    }
  }

  if (selectMode) {
    // Look Up is offered only with a dictionary set; Clip always is, so a
    // selection is never a dead end on a device without one.
    const bool lookupAvailable = SETTINGS.dictionaryName[0] != '\0';
    startActivityForResult(
        std::make_unique<ClipSelectionActivity>(renderer, mappedInput, std::move(clipWords), readerFontId, *section,
                                                startPage, orientedMarginTop, orientedMarginLeft, initialCursorIdx,
                                                /*preAnchored=*/true, /*lookupMode=*/false, liveContact,
                                                /*selectMode=*/true, lookupAvailable),
        [this, bookTitle = std::move(bookTitle), author = std::move(author),
         chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
          // get_if, not get: see the handlers below.
          if (!result.isCancelled) {
            if (const auto* pick = std::get_if<WordPickResult>(&result.data)) {
              if (!pick->word.empty() && dictionaryLookupAllowed()) {
                performDictionaryLookup(pick->word);
                return;
              }
            } else if (const auto* clip = std::get_if<ClippingResult>(&result.data)) {
              saveClipping(*clip, bookTitle, author, chapterTitle);
            }
          }
          requestUpdate();
        });
    return true;
  }

  if (forLookup) {
    auto selector = std::make_unique<ClipSelectionActivity>(
        renderer, mappedInput, std::move(clipWords), readerFontId, *section, startPage, orientedMarginTop,
        orientedMarginLeft, initialCursorIdx, /*preAnchored=*/false, /*lookupMode=*/true, liveContact);
#if FREEINK_CAP_TOUCH
    if (clipOnDrag) selector->setClipOnDrag();
#else
    (void)clipOnDrag;
#endif
    startActivityForResult(std::move(selector), [this, bookTitle = std::move(bookTitle), author = std::move(author),
                                                 chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
      // get_if, not get: a default ActivityResult is NOT cancelled but holds
      // monostate, and std::get on the wrong alternative aborts under -fno-exceptions.
      if (!result.isCancelled) {
        if (const auto* pick = std::get_if<WordPickResult>(&result.data)) {
          if (!pick->word.empty()) {
            performDictionaryLookup(pick->word);
            return;
          }
        } else if (const auto* clip = std::get_if<ClippingResult>(&result.data)) {
          // Look Up & Highlight: the finger went on across other words.
          saveClipping(*clip, bookTitle, author, chapterTitle);
        }
      }
      requestUpdate();
    });
    return true;
  }

  auto selector = std::make_unique<ClipSelectionActivity>(
      renderer, mappedInput, std::move(clipWords), readerFontId, *section, startPage, orientedMarginTop,
      orientedMarginLeft, initialCursorIdx, preAnchored, /*lookupMode=*/false, liveContact);
#if FREEINK_CAP_TOUCH
  if (dragEntry) selector->setDragEntry();
#endif
  startActivityForResult(std::move(selector), [this, bookTitle = std::move(bookTitle), author = std::move(author),
                                               chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
    // get_if, not get: a default ActivityResult is NOT cancelled but holds monostate, and
    // std::get on the wrong alternative aborts under -fno-exceptions.
    const auto* clipPtr = result.isCancelled ? nullptr : std::get_if<ClippingResult>(&result.data);
    if (clipPtr) saveClipping(*clipPtr, bookTitle, author, chapterTitle);
    requestUpdate();
  });
  return true;
}

bool EpubReaderActivity::dragsHighlight() const {
  return SETTINGS.readerHoldMode == CrossPointSettings::READER_HOLD_LOOKUP_HIGHLIGHT;
}

#if FREEINK_CAP_TOUCH
void EpubReaderActivity::askHoldAction(const int holdX, const int holdY) {
  // Rows in display order. Delete Highlight is listed only for a hold on a
  // highlighted word and Look Up only while a dictionary is set, so the rows
  // are picked here rather than fixed.
  enum : int8_t { ASK_DELETE = 0, ASK_LOOKUP, ASK_CLIP, ASK_SELECT, ASK_ROW_COUNT };
  const int heldClip = clippingAtPoint(holdX, holdY);
  std::array<int8_t, ASK_ROW_COUNT> rows{};
  int rowCount = 0;
  if (heldClip >= 0) rows[rowCount++] = ASK_DELETE;
  if (SETTINGS.dictionaryName[0] != '\0') rows[rowCount++] = ASK_LOOKUP;
  rows[rowCount++] = ASK_CLIP;
  rows[rowCount++] = ASK_SELECT;

  // Heap: one small activity object, freed when the list closes. The labels
  // are tr() pointers into flash; the std::string the picker asks for is the
  // only copy and lives for one paint.
  auto picker = makeUniqueNoThrow<ListPickerActivity>(
      renderer, mappedInput, tr(STR_HOLD_ACTION), rowCount, 0,
      [rows](const int index) {
        switch (rows[index]) {
          case ASK_DELETE:
            return std::string(tr(STR_DELETE_HIGHLIGHT));
          case ASK_LOOKUP:
            return std::string(tr(STR_LOOKUP));
          case ASK_CLIP:
            return std::string(tr(STR_CLIP));
          default:
            return std::string(tr(STR_HOLD_ACTION_SELECT));
        }
      },
      nullptr, /*markInitial=*/false);
  if (!picker) {
    LOG_ERR("EPUB", "OOM: hold action list");
    return;
  }
  startActivityForResult(std::move(picker), [this, holdX, holdY, rows, heldClip](const ActivityResult& result) {
    if (result.isCancelled) return;
    switch (rows[std::get<ListPickResult>(result.data).index]) {
      case ASK_DELETE:
        confirmDeleteClippingAt(static_cast<size_t>(heldClip));
        break;
      case ASK_LOOKUP:
        startClipSelection(holdX, holdY, /*forLookup=*/true);
        break;
      case ASK_CLIP:
        startClipSelection(holdX, holdY);
        break;
      default:
        startClipSelection(holdX, holdY, /*forLookup=*/false, /*liveContact=*/false, /*selectMode=*/true);
        break;
    }
  });
}

int EpubReaderActivity::clippingAtPoint(const int x, const int y) const {
  // The rects are the page's highlight bands as last drawn (computeClippingHighlights), in
  // the same screen space the hold point arrives in. The slop matches a tap's: a finger a
  // little above or below the band is still on that word.
  constexpr int kSlop = 8;
  if (!CLIPPINGS.hasClippings()) return -1;
  const size_t clipCount = CLIPPINGS.getClippings().size();
  for (int r = 0; r < clipHighlightRectCount; ++r) {
    const auto& rect = clipHighlightRects[r];
    if (x < rect.x - kSlop || x >= rect.x + rect.w + kSlop || y < rect.y - kSlop || y >= rect.y + rect.h + kSlop) {
      continue;
    }
    if (rect.clip >= clipCount) return -1;  // the store changed under the drawn page
    return rect.clip;
  }
  return -1;
}

bool EpubReaderActivity::handleDragClip() {
  if (SETTINGS.readerHoldMode != CrossPointSettings::READER_HOLD_LOOKUP_HIGHLIGHT) {
    dragClip = DragClip::Idle;
    return false;
  }

  // A new contact starts tracking at its touch-down point.
  int lx, ly;
  if (mappedInput.wasTouchDownPoint(lx, ly)) {
    dragClip = DragClip::Tracking;
    dragClipStartX = static_cast<int16_t>(lx);
    dragClipStartY = static_cast<int16_t>(ly);
    return false;
  }
  // The finger as heldTouchPoint() sees it: nothing while the contact is
  // suppressed (a hold or a zone action already spent it), on the action bar,
  // or on the home key, so none of those can become a clip.
  if (mappedInput.isHomeKeyDown() || !mappedInput.heldTouchPoint(lx, ly)) {
    dragClip = DragClip::Idle;
    return false;
  }
  if (dragClip == DragClip::Spent) return false;
  if (dragClip == DragClip::Idle) {
    // Fallback for a touch-down edge that an earlier return in loop() (or a
    // sub-screen still open when the finger landed) kept from reaching here.
    dragClip = DragClip::Tracking;
    dragClipStartX = static_cast<int16_t>(lx);
    dragClipStartY = static_cast<int16_t>(ly);
    return false;
  }

  // A swipe's distance (InputManager::TOUCH_SWIPE_MIN_PX). Below it a lift is
  // still a tap (the SDK's tap release slop runs up to the swipe distance) for
  // the tap zones, so starting the clip any earlier would take page turns away
  // from a finger that wobbled.
  constexpr int kDragStartPx = 60;
  const int dx = lx - dragClipStartX;
  const int dy = ly - dragClipStartY;
  if (dx * dx + dy * dy < kDragStartPx * kDragStartPx) return false;

  // One try per contact: whichever way it goes, the rest of this contact is
  // either the selector's drag or a swipe.
  dragClip = DragClip::Spent;
  // A pull in from an edge that has an action stays an edge swipe even when it
  // starts on a word near the margin: edge swipes (Back among them) always work.
  if (mappedInput.isActiveEdgeSwipe(dragClipStartX, dragClipStartY, lx, ly)) return false;
  // Off the text (a margin, a picture, blank space) it is a plain swipe, which
  // does nothing in this mode (dragsHighlight). On a word the selector adopts
  // the live contact; its ownsSwipes() keeps the lift from being injected.
  return startClipSelection(dragClipStartX, dragClipStartY, /*forLookup=*/false, /*liveContact=*/true,
                            /*selectMode=*/false, /*dragEntry=*/true);
}
#endif

void EpubReaderActivity::confirmDeleteClippingAt(const size_t index) {
  const auto& clips = CLIPPINGS.getClippings();
  if (index >= clips.size()) return;

  // Heap: one small activity object and the one-line body, gone when the
  // dialog closes. The body names the text about to go, on one line; the
  // dialog truncates it to its width.
  std::string body = clips[index].text;
  for (char& c : body) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  auto confirm =
      makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE_HIGHLIGHT) + std::string("?"), body);
  if (!confirm) {
    LOG_ERR("CLIP", "OOM: highlight delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirm), [this, index](const ActivityResult& result) {
    if (result.isCancelled || index >= CLIPPINGS.getClippings().size()) {
      requestUpdate();
      return;
    }
    // Queues the BookFusion highlight (and the crosspoint-sync copy) for
    // deletion on the next sync; My Clippings.txt keeps its text, as the
    // clipping list's delete does.
    const bool removed = CLIPPINGS.removeClippingAt(index);
    if (!removed) LOG_ERR("CLIP", "Failed to delete clipping %u", static_cast<unsigned>(index));
    GUI.drawPopup(renderer, removed ? tr(STR_HIGHLIGHT_DELETED) : tr(STR_HIGHLIGHT_DELETE_FAILED));
    delay(1000);
    requestUpdate();  // repaints the page without the band
  });
}

void EpubReaderActivity::deletePageClippings() {
  // The clippings highlighted on the page as last drawn: every band's owner,
  // each once. Bounded by the band array, so a fixed bitmask on the stack.
  static_assert(CLIPPING_MAX_PER_BOOK <= 64, "page clip set is a 64-bit mask");
  uint64_t set = 0;
  int count = 0;
  const size_t clipCount = CLIPPINGS.getClippings().size();
  for (int r = 0; r < clipHighlightRectCount; ++r) {
    const uint8_t clip = clipHighlightRects[r].clip;
    if (clip >= clipCount || (set & (1ull << clip))) continue;
    set |= 1ull << clip;
    ++count;
  }
  if (count == 0) {
    GUI.drawPopup(renderer, tr(STR_NO_CLIPPINGS_ON_PAGE));
    delay(1000);
    requestUpdate();
    return;
  }
  if (count == 1) {
    confirmDeleteClippingAt(static_cast<size_t>(__builtin_ctzll(set)));
    return;
  }

  // Heap: one small activity object and two short strings, gone when the
  // dialog closes. The body is the first clip's text, on one line.
  char heading[48];
  snprintf(heading, sizeof(heading), tr(STR_DELETE_HIGHLIGHTS_FORMAT), count);
  std::string body = CLIPPINGS.getClippings()[static_cast<size_t>(__builtin_ctzll(set))].text;
  for (char& c : body) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  auto confirm = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, heading, body);
  if (!confirm) {
    LOG_ERR("CLIP", "OOM: page clippings delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirm), [this, set](const ActivityResult& result) {
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    // Highest index first, so the indices still to go are not shifted by the
    // removals. Each one queues its BookFusion highlight and crosspoint-sync
    // copy for deletion on the next sync (ClippingStore journals).
    int removed = 0;
    for (size_t i = std::min<size_t>(CLIPPINGS.getClippings().size(), 64); i-- > 0;) {
      if (!(set & (1ull << i))) continue;
      if (CLIPPINGS.removeClippingAt(i)) {
        ++removed;
      } else {
        LOG_ERR("CLIP", "Failed to delete clipping %u", static_cast<unsigned>(i));
      }
    }
    char msg[48];
    if (removed == 1) {
      snprintf(msg, sizeof(msg), "%s", tr(STR_HIGHLIGHT_DELETED));
    } else {
      snprintf(msg, sizeof(msg), tr(STR_HIGHLIGHTS_DELETED_FORMAT), removed);
    }
    GUI.drawPopup(renderer, removed > 0 ? msg : tr(STR_HIGHLIGHT_DELETE_FAILED));
    delay(1000);
    requestUpdate();  // repaints the page without the bands
  });
}

void EpubReaderActivity::saveClipping(const ClippingResult& clip, const std::string& bookTitle,
                                      const std::string& author, const std::string& chapterTitle) {
  if (clip.text.empty()) return;
  const size_t clippingIndex = CLIPPINGS.getClippings().size();
  const auto addResult =
      CLIPPINGS.addClipping(static_cast<uint16_t>(currentSpineIndex), clip.sectionPage, clip.endSectionPage,
                            clip.sectionPageCount, clip.startPageWordIndex, clip.endPageWordIndex, clip.wordCount,
                            chapterTitle.c_str(), clip.paragraphIndex, clip.text);
  bool exported = false;
  if (addResult == ClippingStore::AddResult::Added) {
    exported = ClippingsManager::saveClipping(bookTitle, author, chapterTitle, static_cast<int>(clip.sectionPage) + 1,
                                              clip.text);
    if (!exported && !CLIPPINGS.removeClippingAt(clippingIndex)) {
      LOG_ERR("CLIP", "Failed to roll back clipping after export failure");
    }
  }
  const bool saved = addResult == ClippingStore::AddResult::Added && exported;
  GUI.drawPopup(renderer, addResult == ClippingStore::AddResult::LimitReached ? tr(STR_CLIPPING_LIMIT_REACHED)
                          : saved                                             ? tr(STR_CLIPPING_SAVED)
                                                                              : tr(STR_CLIPPING_FAILED));
  delay(1000);
}

bool EpubReaderActivity::dictionaryLookupAllowed() {
  const auto refuse = [this](const StrId message) {
    dictionaryMessage = message;
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    requestUpdate();
  };

  if (SETTINGS.dictionaryName[0] == '\0') {
    refuse(StrId::STR_DICT_NO_DICT_SET);
    return false;
  }

#if CROSSPOINT_BLE_EXCLUSIVE
  // A lookup wants far more than the framebuffer lease covers: the lease makes
  // the 32KB inflate window immune to fragmentation, but the .dz chunk table,
  // the definition buffer (up to MAX_DEFINITION_BYTES) and the styled-HTML page
  // set all come off the same heap the BLE stack is holding ~50KB of. Refuse
  // with an explanation rather than let the user pick a word and then fail on
  // it — or, worse, abort on an unchecked allocation.
  //
  // Deliberately NOT a BleMemoryPause: tearing the stack down here would drop
  // the user's page-turner mid-sentence to service a lookup they can retry a
  // second later. Turning Bluetooth off is their call, not ours.
  //
  // Compiled out on the X4 Pro, where PSRAM and radio coexistence mean the two
  // features never contend.
  if (BluetoothHIDManager::getInstance().isEnabled()) {
    refuse(StrId::STR_DICT_BT_ON);
    return false;
  }
#endif

  return true;
}

void EpubReaderActivity::openDictionaryLookup() {
  if (!dictionaryLookupAllowed()) return;
  startClipSelection(-1, -1, /*forLookup=*/true);
}

void EpubReaderActivity::performDictionaryLookup(const std::string& word) {
  // Paint the busy popup BEFORE the lookup: opening the dictionary, building a
  // stale sidecar and inflating the entry are all blocking SD work, and the
  // first-run index pass takes seconds. requestUpdateAndWait so it is actually
  // on the panel before we block, not merely queued.
  dictionaryMessage = dictionaryLookup.needsIndexing() ? StrId::STR_DICT_INDEXING : StrId::STR_DICT_LOOKING_UP;
  showDictionaryMessage = true;
  dictionaryMessageTime = millis();
  // Overlay it rather than repainting the page underneath: see the fast path at
  // the top of render(). Not taken in dark mode (double-invert).
  dictionaryPopupOverlayOnly = !SETTINGS.darkMode;
  requestUpdateAndWait();

  const auto tLookupStart = millis();
  const auto outcome = dictionaryLookup.run(renderer, word.c_str());
  LOG_DBG("ERS", "Dictionary lookup '%s': %lums (%s)", word.c_str(), millis() - tLookupStart,
          outcome.found ? "hit" : "miss");

  // run() borrowed the framebuffer as its inflate window, so whatever is in it
  // now is inflate scratch, not the page. Every path below therefore ends in a
  // full repaint — never a popup drawn over what is left there.
  showDictionaryMessage = false;

  if (outcome.found) {
    // The session and the looked-up word let the definition screen look up a
    // word inside the definition and come back to this one (DictionaryLookup
    // is a member of this activity, so it outlives the sub-screen).
    startActivityForResult(std::make_unique<DictionaryDefinitionActivity>(
                               renderer, mappedInput, outcome.headword, outcome.definition, outcome.html,
                               &dictionaryLookup, word, epub ? epub->getTitle().c_str() : ""),
                           [this](const ActivityResult&) { requestUpdate(); });
    return;
  }

  dictionaryMessage = outcome.message;
  showDictionaryMessage = true;
  dictionaryMessageTime = millis();
  requestUpdate();
}

void EpubReaderActivity::handleClippingJump(const ClippingJumpResult& jump) {
  clearQueuedPageTurns();
  RenderLock lock(*this);
  int page = jump.page;
  if (jump.visibleTextOffset != UINT32_MAX && epub) {
    // The saved page only holds under the layout it was saved with: a clip
    // from another device, or one saved before a font/margin change, is
    // placed by its content offset instead (when the chapter is laid out).
    Section target(epub, jump.spineIndex, renderer);
    const uint16_t cachedPages =
        Section::readCachedPageCount(Section::cacheFilePath(epub->getCachePath(), jump.spineIndex));
    if (!jump.pageIsLocal || cachedPages != jump.pageCount) {
      if (const auto offsetPage = target.getPageForVisibleTextOffset(jump.visibleTextOffset)) page = *offsetPage;
    }
  }
  currentSpineIndex = jump.spineIndex;
  nextPageNumber = page;
  cachedChapterTotalPageCount = 0;
  pendingPageJump.reset();
  section.reset();
  requestUpdate();
}

int EpubReaderActivity::anchorClippingsByOffset(const Page& page, const uint16_t pageNum, ClipWordRange* out,
                                                const int capacity) const {
  if (!section || capacity <= 0) return 0;
  // The page's visible-text span, from the section cache LUT: one or two small SD reads per
  // page draw, and only for a chapter that holds a clipping needing it.
  const auto pageStart = section->getVisibleTextOffsetForPage(pageNum);
  if (!pageStart) return 0;
  std::optional<uint32_t> pageEnd;
  if (pageNum + 1 < section->pageCount) pageEnd = section->getVisibleTextOffsetForPage(pageNum + 1);

  // The chapter's clippings that are not placed by their word anchors and whose offsets
  // touch this page. Bounded by the caller's range budget; 12 bytes each on the stack.
  struct Candidate {
    uint32_t start, end;
    uint16_t from, to;
    uint8_t clip;
  };
  static constexpr int MAX_CANDIDATES = 8;
  std::array<Candidate, MAX_CANDIDATES> candidates{};
  int candidateCount = 0;
  const int budget = std::min(capacity, MAX_CANDIDATES);
  const auto& clips = CLIPPINGS.getClippings();
  for (size_t c = 0; c < clips.size(); ++c) {
    const Clipping& clip = clips[c];
    if (clip.spineIndex != currentSpineIndex) continue;
    if (!clip.foreignAnchor && clip.pageCount == section->pageCount) continue;
    if (!clippingHasContentOffsets(clip)) continue;
    if (clip.endOffset <= *pageStart) continue;
    if (pageEnd && clip.startOffset >= *pageEnd) continue;
    if (candidateCount == budget) {
      LOG_DBG("CLIP", "More than %d re-anchored clippings on page %u; placing the first %d", budget, pageNum, budget);
      break;
    }
    candidates[candidateCount++] = {clip.startOffset, clip.endOffset, UINT16_MAX, 0, static_cast<uint8_t>(c)};
  }
  if (candidateCount == 0) return 0;

  // The parser counts source codepoints, whitespace included, and the cache keeps only each
  // page's first one. The words in between are placed by their own codepoint counts plus one
  // space per gap, scaled so the page's estimated length matches the LUT span when the next
  // page's start is known: this spreads the collapsed whitespace and any hidden text evenly
  // over the page. A word is a clipping's when its midpoint lands inside the clip's range, so
  // an estimate a few characters off still picks the same words.
  const auto wordCodepoints = [](const char* text) {
    uint32_t n = 0;
    for (const auto* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
      if ((*p & 0xC0) != 0x80) ++n;
    }
    return n;
  };
  const auto forEachVisibleWord = [&page](auto&& fn) {
    for (const auto& element : page.elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      if (!line.getBlock()) continue;
      const auto& block = *line.getBlock();
      const uint16_t count = block.wordCount();
      for (uint16_t i = 0; i < count; ++i) {
        const char* visible = clipVisibleText(block.wordText(i));
        if (clipword::isBlank(visible)) continue;
        fn(visible);
      }
    }
  };
  uint32_t total = 0;
  forEachVisibleWord([&](const char* visible) {
    if (total > 0) ++total;
    total += wordCodepoints(visible);
  });
  if (total == 0) return 0;
  const uint32_t span = pageEnd && *pageEnd > *pageStart ? *pageEnd - *pageStart : total;

  uint32_t cum = 0;
  uint16_t ordinal = 0;
  forEachVisibleWord([&](const char* visible) {
    if (cum > 0) ++cum;
    const uint32_t len = wordCodepoints(visible);
    const uint64_t twiceMid = (static_cast<uint64_t>(cum) * 2 + len) * span;
    const uint32_t mid = *pageStart + static_cast<uint32_t>(twiceMid / (2 * static_cast<uint64_t>(total)));
    cum += len;
    for (int c = 0; c < candidateCount; ++c) {
      auto& candidate = candidates[c];
      if (mid < candidate.start || mid >= candidate.end) continue;
      candidate.from = std::min(candidate.from, ordinal);
      candidate.to = std::max(candidate.to, ordinal);
    }
    ++ordinal;
  });

  int written = 0;
  for (int c = 0; c < candidateCount; ++c) {
    if (candidates[c].from > candidates[c].to) continue;  // its words fell on a neighbouring page
    out[written++] = {candidates[c].from, candidates[c].to, true, candidates[c].clip};
  }
  return written;
}

void EpubReaderActivity::computeClippingHighlights(const Page& page, const int orientedMarginLeft,
                                                   const int orientedMarginTop) {
  clipHighlightRectCount = 0;
  if (!section || !CLIPPINGS.hasClippings()) return;

  // Word ranges of the clippings that touch this page, as indices into the page's selectable
  // words. A clipping saved under this very layout (same page count, saved here) is placed by
  // its page/word anchors, which are exact. One saved under another layout (page count changed:
  // font, margins, orientation) or synced in from another firmware's layout (foreignAnchor) has
  // anchors that no longer mean the same words; it is re-anchored by its layout-independent
  // visible-text offsets instead, see below (CrossInk 6ec5bc9677, without its per-word source
  // ranges: the section cache format is unchanged, so the word positions are estimated).
  using WordRange = ClipWordRange;
  static constexpr int MAX_RANGES = 8;
  std::array<WordRange, MAX_RANGES> ranges{};
  int rangeCount = 0;
  bool anyOffsetAnchored = false;
  const auto pageNum = static_cast<uint16_t>(section->currentPage);
  const auto& clips = CLIPPINGS.getClippings();
  for (size_t c = 0; c < clips.size(); ++c) {
    const Clipping& clip = clips[c];
    if (clip.spineIndex != currentSpineIndex) continue;
    if (clip.foreignAnchor || clip.pageCount != section->pageCount) {
      anyOffsetAnchored = anyOffsetAnchored || clippingHasContentOffsets(clip);
      continue;
    }
    if (pageNum < clip.startPage || pageNum > clip.endPage) continue;
    if (rangeCount == MAX_RANGES) {
      LOG_DBG("CLIP", "More than %d clippings on page %u; highlighting the first %d", MAX_RANGES, pageNum, MAX_RANGES);
      break;
    }
    ranges[rangeCount++] = {clip.startPage == pageNum ? clip.startWordIndex : static_cast<uint16_t>(0),
                            clip.endPage == pageNum ? clip.endWordIndex : static_cast<uint16_t>(UINT16_MAX), false,
                            static_cast<uint8_t>(c)};
  }
  if (anyOffsetAnchored && rangeCount < MAX_RANGES) {
    rangeCount += anchorClippingsByOffset(page, pageNum, ranges.data() + rangeCount, MAX_RANGES - rangeCount);
  }
  if (rangeCount == 0) return;

  // Walk the page's words with exactly the same filter startClipSelection uses to number them
  // (non-blank, positive advance), so the saved indices map back onto the same words.
  const int readerFontId = SETTINGS.getReaderFontId();
  const int lineHeight = renderer.getLineHeight(readerFontId);
  const float lineCompression = SETTINGS.getReaderLineCompression();
  uint16_t wordIdx = 0;
  uint16_t visibleOrdinal = 0;
  bool extendLast = false;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    if (!line.getBlock()) continue;

    const auto& block = *line.getBlock();
    const uint16_t count = block.wordCount();
    // Measured as startClipSelection measures them: the line's own font and letter spacing.
    const int blockFontOverride = block.getBlockStyle().fontOverride;
    const int wordFontId = blockFontOverride != 0 ? blockFontOverride : readerFontId;
    const int wordLineHeight = blockFontOverride != 0 ? renderer.getLineHeight(wordFontId) : lineHeight;
    // Band = the line's layout pitch, not the font's line box. At tight line spacing
    // the parser advances lines by lineHeight * compression (< lineHeight), so a
    // full-height band ran into the next line and dotted over its words. Shrink it
    // to the pitch and centre it on the font box, so it stays behind this line's
    // glyphs and consecutive highlighted lines tile without overlapping (CrossInk
    // d3b0c96bc). Loose spacing keeps the font-height band.
    const int linePitch = static_cast<int>(wordLineHeight * lineCompression);
    const int bandHeight = linePitch > 0 && linePitch < wordLineHeight ? linePitch : wordLineHeight;
    const int bandInset = (wordLineHeight - bandHeight) / 2;
    const auto charSpacing = block.getBlockStyle().characterSpacing;
    extendLast = false;  // a new line always starts a new rect
    for (uint16_t i = 0; i < count; ++i) {
      const char* wordText = block.wordText(i);
      const char* visible = clipVisibleText(wordText);
      if (clipword::isBlank(visible)) continue;
      const uint16_t ordinal = visibleOrdinal++;
      const auto textStyle = static_cast<EpdFontFamily::Style>(block.wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      int wordWidth = renderer.getTextAdvanceX(wordFontId, wordText, textStyle, charSpacing);
      if (wordWidth <= 0) continue;

      const uint16_t idx = wordIdx++;
      const auto range = std::find_if(ranges.begin(), ranges.begin() + rangeCount, [idx, ordinal](const WordRange& r) {
        const uint16_t n = r.byVisibleOrdinal ? ordinal : idx;
        return n >= r.from && n <= r.to;
      });
      if (range == ranges.begin() + rangeCount) {
        extendLast = false;
        continue;
      }
      const uint8_t clipIdx = range->clip;

      if (i + 1 < count && block.wordXpos(i + 1) > block.wordXpos(i)) {
        wordWidth = std::min(wordWidth, static_cast<int>(block.wordXpos(i + 1) - block.wordXpos(i)));
      }
      // Don't paint the paragraph-indent em space in front of the first word.
      const int skipX =
          visible != wordText ? renderer.getTextAdvanceX(wordFontId, "\xe2\x80\x83", textStyle, charSpacing) : 0;
      const int x = orientedMarginLeft + line.xPos + block.wordXpos(i) + skipX;
      const int w = wordWidth - skipX;
      if (w <= 0) continue;

      if (extendLast && clipHighlightRects[clipHighlightRectCount - 1].clip == clipIdx) {
        // Consecutive word of the same clipping on the same line: stretch the rect over the
        // gap too, so the run reads as one continuous highlighter stroke. A neighbouring
        // clipping starts its own rect, so a hold can tell the two apart.
        auto& rect = clipHighlightRects[clipHighlightRectCount - 1];
        rect.w = static_cast<int16_t>(x + w - rect.x);
        continue;
      }
      if (clipHighlightRectCount == MAX_CLIP_HIGHLIGHT_RECTS) {
        LOG_DBG("CLIP", "Highlight rect limit (%d) reached on page %u", MAX_CLIP_HIGHLIGHT_RECTS, pageNum);
        return;
      }
      clipHighlightRects[clipHighlightRectCount++] = {
          static_cast<int16_t>(x), static_cast<int16_t>(orientedMarginTop + line.yPos + bandInset),
          static_cast<int16_t>(w), static_cast<int16_t>(bandHeight), clipIdx};
      extendLast = true;
    }
  }
}

void EpubReaderActivity::drawClippingHighlights() const {
  for (int r = 0; r < clipHighlightRectCount; ++r) {
    const auto& rect = clipHighlightRects[r];
    // 25% grey (the LightGray dither lattice), but only ever setting pixels black: unlike
    // fillRectDither it never whitens the glyph pixels already drawn, so it can go on top.
    for (int y = rect.y + (rect.y & 1); y < rect.y + rect.h; y += 2) {
      for (int x = rect.x + (rect.x & 1); x < rect.x + rect.w; x += 2) {
        renderer.drawPixel(x, y, true);
      }
    }
  }
}

void EpubReaderActivity::computeReadingGuides(const Page& page, const int orientedMarginTop,
                                              const int orientedMarginRight, const int orientedMarginBottom,
                                              const int orientedMarginLeft) {
  guideLineCount = 0;
  guideLeft = static_cast<int16_t>(orientedMarginLeft);
  guideRight = static_cast<int16_t>(renderer.getScreenWidth() - orientedMarginRight);
  guideTop = static_cast<int16_t>(orientedMarginTop);
  guideBottom = static_cast<int16_t>(renderer.getScreenHeight() - orientedMarginBottom);
  if (SETTINGS.readingGuideLines != CrossPointSettings::GUIDE_LINES_UNDER) return;

  // One rule per text line, just under its baseline (PageLine::yPos is the line top;
  // TextBlock::render puts the baseline at top + ascender of the block's effective font).
  constexpr int CLEARANCE_PX = 3;
  const int readerFontId = SETTINGS.getReaderFontId();
  for (const auto& element : page.elements) {
    if (guideLineCount >= MAX_GUIDE_LINES) break;
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = static_cast<const PageLine&>(*element).getBlock();
    if (!block) continue;
    const int fontOverride = block->getBlockStyle().fontOverride;
    const int fontId = fontOverride != 0 ? fontOverride : readerFontId;
    const int y = orientedMarginTop + element->yPos + renderer.getFontAscenderSize(fontId) + CLEARANCE_PX;
    if (y < guideTop || y >= guideBottom) continue;
    guideLineY[guideLineCount++] = static_cast<int16_t>(y);
  }
}

void EpubReaderActivity::computePageImageBoxes(const Page& page, const int orientedMarginLeft,
                                               const int orientedMarginTop) {
  pageImageCount = 0;
  for (const auto& element : page.elements) {
    if (pageImageCount >= MAX_PAGE_IMAGES) break;
    if (element->getTag() != TAG_PageImage) continue;
    const auto& image = static_cast<const PageImage&>(*element);
    const auto& block = image.getImageBlock();
    auto& box = pageImageBoxes[pageImageCount];
    box.x = static_cast<int16_t>(image.xPos + orientedMarginLeft);
    box.y = static_cast<int16_t>(image.yPos + orientedMarginTop);
    box.w = static_cast<int16_t>(block.getWidth());
    box.h = static_cast<int16_t>(block.getHeight());
    pageImagePaths[pageImageCount] = block.getImagePath();
    ++pageImageCount;
  }
}

int EpubReaderActivity::pageImageAt(const int x, const int y) const {
  for (int i = 0; i < pageImageCount; ++i) {
    const auto& box = pageImageBoxes[i];
    if (x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h) return i;
  }
  return -1;
}

bool EpubReaderActivity::openImageViewer(const int startIndex) {
  if (pageImageCount <= 0 || renderer.areImagesSuppressed()) return false;
  // Copied out: the page's arrays are rebuilt by the next render, which may run while the
  // viewer is open (a sleep/wake repaint of the stack).
  std::vector<std::string> paths;
  paths.reserve(pageImageCount);
  for (int i = 0; i < pageImageCount; ++i) paths.push_back(pageImagePaths[i]);
  startActivityForResult(std::make_unique<EpubImageViewerActivity>(renderer, mappedInput, std::move(paths), startIndex),
                         [this](const ActivityResult&) {
                           // The viewer drew over the whole panel: a full refresh clears its ghosting.
                           pagesUntilFullRefresh = 1;
                           requestUpdate();
                         });
  return true;
}

void EpubReaderActivity::drawReadingGuides() const {
  // Every other pixel: visible enough to lead the eye, light enough not to compete with the text.
  switch (SETTINGS.readingGuideLines) {
    case CrossPointSettings::GUIDE_LINES_UNDER:
      for (int i = 0; i < guideLineCount; ++i) {
        for (int x = guideLeft; x < guideRight; x += 2) renderer.drawPixel(x, guideLineY[i], true);
      }
      return;
    case CrossPointSettings::GUIDE_LINES_COLUMNS: {
      const int width = guideRight - guideLeft;
      if (width < 3) return;
      const int x1 = guideLeft + width / 3;
      const int x2 = guideLeft + (width * 2) / 3;
      for (int y = guideTop; y < guideBottom; y += 2) {
        renderer.drawPixel(x1, y, true);
        renderer.drawPixel(x2, y, true);
      }
      return;
    }
    default:
      return;
  }
}

void EpubReaderActivity::maskClippingHighlightsInGrayPlane() const {
  // Plane bit 0 = "no gray here"; fillRect(true) clears it. Highlighted words therefore stay
  // crisp BW instead of having AA computed for black-on-white laid over the highlight.
  for (int r = 0; r < clipHighlightRectCount; ++r) {
    const auto& rect = clipHighlightRects[r];
    renderer.fillRect(rect.x, rect.y, rect.w, rect.h, true);
  }
}

void EpubReaderActivity::computeOrientedMargins(int& orientedMarginTop, int& orientedMarginRight,
                                                int& orientedMarginBottom, int& orientedMarginLeft) const {
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  // The top status bar takes the top edge the same way the bottom bar takes
  // the bottom one. Its height is 0 until something is placed on it, so the
  // viewport (and with it the section-cache key) is unchanged for everyone else.
  const uint8_t topStatusBarHeight = UITheme::getTopStatusBarHeight();
  orientedMarginTop += std::max(SETTINGS.screenMargin, topStatusBarHeight);
  orientedMarginLeft += SETTINGS.screenMargin;
  orientedMarginRight += SETTINGS.screenMargin;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();

  // reserves space for automatic page turn indicator when no status bar or progress bar only
  if (automaticPageTurnActive &&
      (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight())) {
    orientedMarginBottom +=
        std::max(SETTINGS.screenMargin, static_cast<uint8_t>(statusBarHeight + UITheme::getStatusBarTextLaneHeight()));
  } else {
    orientedMarginBottom += std::max(SETTINGS.screenMargin, statusBarHeight);
  }

  // Status bars hidden via READER_ACTION_HIDE_STATUS_BAR: pagination must not
  // change (top+bottom sum — and therefore the viewport/section-cache key —
  // stays identical), so move half the difference between the strips the two
  // bars would have used from the larger margin to the smaller, re-centring
  // the text block in the freed space. With no top bar this is the classic
  // "half the bottom strip moves up".
  if (SETTINGS.statusBarHidden) {
    const int bottomExtra = std::max(0, static_cast<int>(statusBarHeight) - SETTINGS.screenMargin);
    const int topExtra = std::max(0, static_cast<int>(topStatusBarHeight) - SETTINGS.screenMargin);
    const int shift = (bottomExtra - topExtra) / 2;
    orientedMarginTop += shift;
    orientedMarginBottom -= shift;
  }

  // Reserve space for the button-hint widgets so text never runs under them. The widgets
  // always draw in portrait coords (forced), so the front hint bar sits on the physical
  // portrait-bottom edge and the side boxes on the portrait-right edge (and portrait-left
  // on X3). Map those physical edges to the current reading orientation and pad there.
  // This shrinks the viewport, which is part of the section cache key, so toggling the
  // hints reflows the chapter automatically (unless the text margins already cover them).
  if (SETTINGS.showButtonHints != CrossPointSettings::BUTTON_HINTS_OFF) {
    const auto& metrics = UITheme::getInstance().getMetrics();
#if FREEINK_CAP_TOUCH
    // The reader draws no front hint bar on the X4 Pro (no front buttons, and
    // the strip belongs to the Full Touch action bar on the menu screens), so
    // it reserves nothing for one. See renderButtonHints().
    const int frontReserve = 0;
#else
    const int frontReserve = metrics.buttonHintsHeight;  // front hint bar thickness
#endif
    const int sideReserve = metrics.sideButtonHintsWidth + 6;  // side/power box strip
    // Front-only modes draw just the front-button bar, so only it needs reserved space.
    const bool sideHints = !CrossPointSettings::buttonHintsFrontOnly(SETTINGS.showButtonHints);
    // X3 and X4 Pro draw a side box on BOTH portrait edges (one key per side);
    // the X4 stacks both boxes on the portrait-right edge only.
    const bool splitSide = gpio.sideKeysAreLeftRight();
    const bool powerOnTop = gpio.powerKeyOnTopEdge();  // X3, EEGO A4
    // Collect each edge's hint strip first, then let it overlap the plain text margin
    // there: a margin already wider than the hints holds them, no extra padding.
    int hintTop = 0, hintRight = 0, hintBottom = 0, hintLeft = 0;
    switch (SETTINGS.orientation) {
      case CrossPointSettings::PORTRAIT:
        hintBottom += frontReserve;
        if (sideHints) {
          hintRight += sideReserve;
          if (splitSide) hintLeft += sideReserve;
        }
        break;
      case CrossPointSettings::INVERTED:
        hintTop += frontReserve;
        if (sideHints) {
          hintLeft += sideReserve;
          if (splitSide) hintRight += sideReserve;
        }
        break;
      case CrossPointSettings::LANDSCAPE_CW:
        hintLeft += frontReserve;
        if (sideHints) {
          hintBottom += sideReserve;
          if (splitSide) hintTop += sideReserve;
        }
        break;
      case CrossPointSettings::LANDSCAPE_CCW:
        hintRight += frontReserve - 10;  // trimmed: front bar sits flush to the right bezel
        if (sideHints) {
          hintTop += sideReserve;
          if (splitSide) hintBottom += sideReserve - 12;  // trimmed: left-edge box reserve
          // A top-edge Power-button hint (X3, EEGO A4) maps to the left edge in landscape
          // CCW. The X4 Pro's power hint stays on the portrait-right edge, covered by the
          // base reserve.
          if (powerOnTop) hintLeft += sideReserve;
        }
        break;
    }
    // Only the text-margin part of an edge can hold a hint. Left/right carry just the
    // margin; top/bottom only when no status bar draws there (else the bar owns that
    // strip, and the hint still stacks on top of it as before).
    const int margin = SETTINGS.screenMargin;
    const int topSlack = topStatusBarHeight == 0 ? margin : 0;
    const int bottomSlack = (statusBarHeight == 0 && !automaticPageTurnActive) ? margin : 0;
    orientedMarginTop += std::max(0, hintTop - topSlack);
    orientedMarginRight += std::max(0, hintRight - margin);
    orientedMarginBottom += std::max(0, hintBottom - bottomSlack);
    orientedMarginLeft += std::max(0, hintLeft - margin);
  }
}

void EpubReaderActivity::render(RenderLock&& lock) {
#if CROSSPOINT_GRAY16_IMAGE && CROSSPOINT_VECTOR_FONTS
  // 16-level text keeps 16 coverage levels in TrueType glyphs. A no-op unless
  // the setting changed, when the glyph caches are dropped and refilled. Only
  // where the panel has the text turn (the X4 Pro's UC8179 draws pictures only).
  TtfEpdFont::setGray16Glyphs(SETTINGS.textGray16 && display.supportsGray16Image() && display.gray16DeepLevels() != 0);
#endif
  if (!epub) {
    return;
  }
  // Only renderContents knows the page's pictures; any other screen this render shows has none.
  pageImageCount = 0;
  // Whatever this render puts on the panel replaces the opening feedback, so
  // it must never pop up over a later page.
  struct FinishFeedbackOnExit {
    BookLoadingFeedback& feedback;
    ~FinishFeedbackOnExit() { feedback.finish(); }
  } finishFeedback{openingFeedback};

  // Busy-popup fast path: the page under the popup has not changed, so draw the
  // popup straight onto the framebuffer and drive the panel once. The full path
  // below re-renders the page first — on an AA page that is a BW render plus two
  // whole-page grayscale passes and three panel drives (measured at 1163ms on an
  // X4 Pro), all of it discarded when the definition screen opens a second later.
  //
  // Safe because this only ever runs BEFORE DictionaryLookup::run(): after run()
  // the framebuffer holds inflate scratch on the C3 (InflateScratchLease) and
  // must be fully repainted, which is what every post-lookup path still does.
  //
  // Excluded in dark mode: the frame already in the buffer has been inverted by
  // the render that drew it, and a second invertScreen() here would flip the
  // whole page back to light — the popup would have to be drawn pre-inverted.
  // Dark mode skips the AA passes anyway, so it has far less to save.
  if (dictionaryPopupOverlayOnly) {
    dictionaryPopupOverlayOnly = false;
    if (showDictionaryMessage) {
      // I18N.get, not tr(): the message is chosen at runtime.
      // drawPopup() pushes the frame itself; nothing touches the buffer after
      // it, so a displayBuffer() here only repainted the same pixels.
      GUI.drawPopup(renderer, I18N.get(dictionaryMessage));
    }
    return;
  }

  // edge case handling for sub-zero spine index
  if (currentSpineIndex < 0) {
    currentSpineIndex = 0;
  }
  // based bounds of book, show end of book screen
  if (currentSpineIndex > epub->getSpineItemsCount()) {
    currentSpineIndex = epub->getSpineItemsCount();
  }

  // Show end of book screen. Do NOT record stats here: render() runs on the render task, and
  // mutating/saving READING_STATS off the main task races it and trips the storageMutex
  // priority-disinherit assert. Completion is recorded from loop() (main task) instead.
  if (currentSpineIndex == epub->getSpineItemsCount()) {
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_END_OF_BOOK), true, EpdFontFamily::BOLD);
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    openGate.markPageRendered();
    return;
  }

  // Apply screen viewable areas and additional padding (shared with startClipSelection so the
  // selection overlay renders text at the exact same origin as the reading view).
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  computeOrientedMargins(orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);

  const uint16_t viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  const uint16_t viewportHeight = renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom;

  if (buildFailed) {
    // Said once, with a way out; the next press asks for a render and that one rebuilds.
    buildFailed = false;
    drawIndexFailed();
    automaticPageTurnActive = false;
    return;
  }

  if (!section) {
    const auto filepath = epub->getSpineItem(currentSpineIndex).href;
    LOG_DBG("ERS", "Loading file: %s, index: %d", filepath.c_str(), currentSpineIndex);
    section = std::unique_ptr<Section>(new Section(epub, currentSpineIndex, renderer));
    openingFeedback.showIfDue(renderer);

    if (!section->loadSectionFile(SETTINGS.getReaderFontId(), SETTINGS.getReaderLineCompression(),
                                  SETTINGS.extraParagraphSpacing, SETTINGS.paragraphAlignment, viewportWidth,
                                  viewportHeight, SETTINGS.hyphenationEnabled, SETTINGS.embeddedStyle,
                                  SETTINGS.imageRendering, ReaderUtils::effectiveFootnoteDisplay(),
                                  SETTINGS.bionicReading, SETTINGS.readerTextLayout())) {
      LOG_DBG("ERS", "Cache not found, building...");

      // A full chapter re-parse (ChapterHtmlSlimParser) is heap-heavy and can OOM mid-session
      // when free heap is lower than at book-load — e.g. after a rotate, which changes the
      // viewport and forces this rebuild. Free the cached font glyphs first so the parser has
      // the maximum contiguous heap; the cache re-warms on the next render. This is free —
      // no user-visible cost — so it happens before we consider sacrificing anything.
      if (auto* fcm = renderer.getFontCacheManager()) {
        fcm->clearCache();
      }

      // Only tear the BLE stack down if the build does not already fit. Killing
      // the user's page-turner mid-chapter is a real cost, so it is paid only
      // when measurement says it is necessary — not on every cache miss. The
      // stack intentionally stays down afterwards; it returns on the next
      // physical button press or via the reader-menu Bluetooth toggle. Held in
      // a member: the build now outlives this render.
      buildBlePause.reset();
      if (!ReaderUtils::sectionBuildFitsNow()) {
        LOG_INF("ERS", "Build needs %u contiguous, largest is %u — pausing BLE",
                static_cast<unsigned>(ReaderUtils::SECTION_BUILD_REQUIRED_BLOCK),
                static_cast<unsigned>(ReaderUtils::largestFreeBlock()));
        buildBlePause.emplace();
      }

      // The parser asks for the Indexing popup at the start of its first slice (chapters over
      // its size threshold). Painting it there cost a FAST refresh (~0.5 s) inside the slice
      // for a frame the page replaced moments later when the first slices finished the
      // chapter, and left a dark box the page then had to diff against. Deferred instead
      // (Witchhunt-reader 5563a5bb1): the request is only noted here, and
      // stepCurrentSectionBuild() asks for a render once the build has outlived its first
      // slice; renderSectionBuildingPass() then paints the page if it is readable by then,
      // the popup otherwise. A build the first slice finishes never shows one.
      const auto popupFn = [this]() { buildPopupWanted = true; };

      // The page target is consumed now, so a turn made during the build moves from it. A
      // target that needs the final page count (last page, percent) or an anchor the parser
      // has not reached waits for completion (applyPendingPosition). A saved position whose
      // page count may have changed (cachedChapterTotalPageCount) is shown as the page it
      // was saved on; completion re-scales it only when the count really differs, which is
      // the settings-changed case, not the cache-wipe or first-open one.
      buildDisplayedPage = -1;
      buildPopupShown = false;
      buildPopupWanted = false;
      buildStartMs = millis();
      if (pendingPageJump.has_value() && *pendingPageJump != std::numeric_limits<uint16_t>::max()) {
        section->currentPage = *pendingPageJump;
        pendingPageJump.reset();
      } else {
        section->currentPage = std::max(0, nextPageNumber);
      }
      buildTargetIsPage = !pendingPageJump.has_value() && pendingAnchor.empty() && !pendingPercentJump;

      // Presses from here until the chapter is on screen move the target page (requestPageTurn).
      sectionBuildActive.store(true, std::memory_order_relaxed);
      const bool started = section->startSectionBuild(
          SETTINGS.getReaderFontId(), SETTINGS.getCodeFontId(), SETTINGS.getReaderLineCompression(),
          SETTINGS.extraParagraphSpacing, SETTINGS.paragraphAlignment, viewportWidth, viewportHeight,
          SETTINGS.hyphenationEnabled, SETTINGS.embeddedStyle, SETTINGS.imageRendering,
          ReaderUtils::effectiveFootnoteDisplay(), SETTINGS.bionicReading, SETTINGS.readerTextLayout(), popupFn);
      if (!started) {
        LOG_ERR("ERS", "Failed to start the section build");
        finishSectionBuild();
        section.reset();
        drawIndexFailed();
        automaticPageTurnActive = false;
        return;
      }
      // The parse runs in slices from loop(); the page comes up through renderSectionBuildingPass
      // as soon as the build has written it (stepCurrentSectionBuild asks for the render).
      return;
    }
    LOG_DBG("ERS", "Cache found, skipping build...");
    openingFeedback.showIfDue(renderer);
    HeapReport::logBrief("reader.section");
    noteSectionPageCount();
    applyPendingPosition(/*keepCurrentPage=*/false);
  }

  if (section->hasActiveBuild()) {
    renderSectionBuildingPass(orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
    return;
  }

  renderer.clearScreen();

  if (section->pageCount == 0) {
    LOG_DBG("ERS", "No pages to render");
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_CHAPTER), true, EpdFontFamily::BOLD);
    renderStatusBar();
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    // The section built; an empty chapter is a readable position in a good book.
    openGate.markPageRendered();
    return;
  }

  if (section->currentPage < 0 || section->currentPage >= section->pageCount) {
    LOG_DBG("ERS", "Page out of bounds: %d (max %d)", section->currentPage, section->pageCount);
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_OUT_OF_BOUNDS), true, EpdFontFamily::BOLD);
    renderStatusBar();
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    return;
  }

  {
    auto p = section->loadPageFromSectionFile();
    if (!p) {
      LOG_ERR("ERS", "Failed to load page from SD - clearing section cache");
      section->clearCache();
      section.reset();
      requestUpdate();  // Try again after clearing cache
                        // TODO: prevent infinite loop if the page keeps failing to load for some reason
      automaticPageTurnActive = false;
      return;
    }

    // Hand the page's footnotes over by move, and only after the render. Copying
    // them beforehand kept two full vectors resident across the whole render —
    // MAX_FOOTNOTES_PER_PAGE * sizeof(FootnoteEntry) is ~17KB each — at exactly the
    // moment the render needs contiguous blocks for glyph groups and the grayscale
    // strip scratch, which is what drove both into their degraded fallbacks on
    // footnote-heavy pages. Release the outgoing page's copy first (clear() alone
    // keeps the capacity), and let the status bar read the cheap bool instead.
    std::vector<FootnoteEntry>().swap(currentPageFootnotes);
    currentPageHasFootnotes = !p->footnotes.empty();
    // Which of them have a marker the reader can highlight. A pass over the
    // page's word styles, no allocation; nothing at all on a page without notes.
    footnoteMarkerMask = FootnoteMarkers::scan(*p);
    if (footnoteSelectIndex >= 0 && ((footnoteMarkerMask >> footnoteSelectIndex) & 1U) == 0) {
      footnoteSelectIndex = -1;  // not this page's selection: render it as plain reading
    }

    // renderContents logs its own "Page render: ...total=" breakdown, which
    // covers exactly this span — no second timer needed.
    renderContents(*p, orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
    openGate.markPageRendered();

    currentPageFootnotes = std::move(p->footnotes);
  }
  silentIndexNextChapterIfNeeded(viewportWidth, viewportHeight);
  noteProgress(currentSpineIndex, section->currentPage, section->pageCount);

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  // Glyphs of a damaged .cpfont draw as blanks; say why, once per loaded font.
  if (SdCardFont::takeCorruptGlyphNotice()) {
    showFontDamagedMessage = true;
    fontDamagedMessageTime = millis();
  }

  if (showBookmarkMessage) {
    GUI.drawPopup(renderer, bookmarkMessageWasRemoval ? tr(STR_BOOKMARK_REMOVED) : tr(STR_BOOKMARK_ADDED));
    if (SETTINGS.darkMode) {
      renderer.invertScreen();
    }
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }

  if (showDictionaryMessage) {
    // I18N.get, not tr(): the message is chosen at runtime and tr() only accepts
    // a literal key name.
    GUI.drawPopup(renderer, I18N.get(dictionaryMessage));
    if (SETTINGS.darkMode) {
      renderer.invertScreen();
    }
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }

  if (showFontDamagedMessage) {
    GUI.drawPopup(renderer, tr(STR_FONT_DAMAGED));
    if (SETTINGS.darkMode) {
      renderer.invertScreen();
    }
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
}

void EpubReaderActivity::noteSectionPageCount() {
  // Update cache with the actual page count for this chapter now that it's loaded/rendered
  if (section->pageCount > 0 && currentSpineIndex < static_cast<int>(spinePageCountCache.size())) {
    if (cachedTotalBookPages == 0) {
      // onEnter's buildBookPageCache() bailed out (no cached sections yet —
      // e.g. right after a .crosspoint wipe). This section's file exists now
      // (created above), so build the full per-spine estimate from it.
      // Patching only this spine into a zero total would instead switch the
      // time-left code off its byte-fraction fallback while every unvisited
      // chapter still counts 0 pages, collapsing the book estimate to
      // chapter scale ("30m left" in a book that needs hours).
      buildBookPageCache();
    } else {
      const uint16_t oldEstimate = spinePageCountCache[currentSpineIndex];
      const uint16_t actualCount = section->pageCount;
      if (oldEstimate != actualCount) {
        cachedTotalBookPages += static_cast<int>(actualCount) - static_cast<int>(oldEstimate);
        spinePageCountCache[currentSpineIndex] = actualCount;
      }
    }
  }
}

void EpubReaderActivity::applyPendingPosition(const bool keepCurrentPage) {
  if (pendingPageJump.has_value()) {
    if (*pendingPageJump >= section->pageCount && section->pageCount > 0) {
      section->currentPage = section->pageCount - 1;
    } else {
      section->currentPage = *pendingPageJump;
    }
    pendingPageJump.reset();
  } else if (!keepCurrentPage) {
    section->currentPage = nextPageNumber;
  }
  if (section->currentPage < 0) {
    section->currentPage = 0;
  } else if (section->currentPage >= section->pageCount && section->pageCount > 0) {
    LOG_DBG("ERS", "Clamping cached page %d to %d", section->currentPage, section->pageCount - 1);
    section->currentPage = section->pageCount - 1;
  }

  if (!pendingAnchor.empty()) {
    if (const auto page = section->getPageForAnchor(pendingAnchor)) {
      section->currentPage = *page;
      LOG_DBG("ERS", "Resolved anchor '%s' to page %d", pendingAnchor.c_str(), *page);
    } else {
      LOG_DBG("ERS", "Anchor '%s' not found in section %d", pendingAnchor.c_str(), currentSpineIndex);
    }
    pendingAnchor.clear();
  }

  // handles changes in reader settings and reset to approximate position based on cached progress
  if (cachedChapterTotalPageCount > 0) {
    // only goes to relative position if spine index matches cached value
    if (currentSpineIndex == cachedSpineIndex && section->pageCount != cachedChapterTotalPageCount) {
      float progress = static_cast<float>(section->currentPage) / static_cast<float>(cachedChapterTotalPageCount);
      int newPage = static_cast<int>(progress * section->pageCount);
      section->currentPage = newPage;
    }
    cachedChapterTotalPageCount = 0;  // resets to 0 to prevent reading cached progress again
  }

  if (pendingPercentJump && section->pageCount > 0) {
    // Apply the pending percent jump now that we know the new section's page count.
    int newPage = static_cast<int>(pendingSpineProgress * static_cast<float>(section->pageCount));
    if (newPage >= section->pageCount) {
      newPage = section->pageCount - 1;
    }
    section->currentPage = newPage;
    pendingPercentJump = false;
  }
}

void EpubReaderActivity::drawIndexFailed() {
  // Say so, with a way out: this used to leave the "Indexing" popup on the
  // panel with nothing to tell a failed build from a slow one.
  renderer.clearScreen();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawPopup(renderer, tr(STR_INDEX_FAILED));
}

void EpubReaderActivity::finishSectionBuild() {
  sectionBuildActive.store(false, std::memory_order_relaxed);
  buildBlePause.reset();
  buildDisplayedPage = -1;
  buildPopupShown = false;
  buildPopupWanted = false;
}

void EpubReaderActivity::stepCurrentSectionBuild() {
  if (!sectionBuildActive.load(std::memory_order_relaxed)) {
    return;
  }
  // Never wait behind a render: a blocked loop task cannot read input. peek() is true while
  // the render task holds the lock.
  if (RenderLock::peek()) {
    return;
  }
  RenderLock lock;
  if (!section || !section->hasActiveBuild()) {
    // The section went away under the build (a chapter crossed back out of it, a menu
    // action reset it): the Section's destructor dropped the partial file.
    finishSectionBuild();
    return;
  }

  // Layout needs glyph metrics only (the SD fonts' persistent advance tables, which survive
  // this), never bitmaps. Anything drawn between slices (the popup, a menu, a mid-build page)
  // leaves page-scoped glyph bitmaps and decompressor scratch wired in the middle of the heap
  // the parser is working in; hand them back before every slice, as the build did once before
  // it started and drawBuildPage() does after its draw (Witchhunt-reader 253a8fa64 does the
  // same at every Building slice). Pointer resets and a few frees when there is nothing cached.
  if (auto* fcm = renderer.getFontCacheManager()) fcm->clearCache();

  Section::BuildStep step;
  {
    // Full clock for the slice: a build long enough to matter has outlasted the idle
    // down-clock, and the wall-clock budget is only checked between 1 KB chunks.
    HalPowerManager::Lock powerLock;
    step = section->stepSectionBuild(BUILD_SLICE_MS);
  }

  if (step == Section::BuildStep::More) {
    // The build has outlived a slice and the parser asked for the Indexing popup: have the
    // render task paint it (renderSectionBuildingPass draws the page instead if the target
    // is readable by then). A build that finished in this slice never shows one.
    if (buildPopupWanted && !buildPopupShown) {
      requestUpdate();
    }
    // A link into this chapter resolves as soon as the parser has passed its anchor, so the
    // reader does not sit behind the popup for the whole build when its page was among the
    // first laid out. The answer is the one the finished cache gives.
    if (!pendingAnchor.empty()) {
      if (const auto page = section->activeBuildPageForAnchor(pendingAnchor)) {
        LOG_DBG("ERS", "Anchor '%s' resolved mid-build to page %u", pendingAnchor.c_str(), *page);
        section->currentPage = *page;
        pendingAnchor.clear();
        buildTargetIsPage = !pendingPageJump.has_value() && !pendingPercentJump;
      }
    }
    // The page the reader is waiting on just became readable: have the render task draw it.
    const int want = section->currentPage;
    if (buildTargetIsPage && want >= 0 && want < static_cast<int>(section->activeBuildPageCount()) &&
        want != buildDisplayedPage) {
      requestUpdate();
    }
    return;
  }

  finishSectionBuild();
  if (step != Section::BuildStep::Done) {
    LOG_ERR("ERS", "Failed to persist page data to SD");
    section.reset();
    buildFailed = true;
    automaticPageTurnActive = false;
    requestUpdate();
    return;
  }

  LOG_INF("ERS", "Chapter %d indexed in %lu ms: %u pages", currentSpineIndex,
          static_cast<unsigned long>(millis() - buildStartMs), static_cast<unsigned>(section->pageCount));
  HeapReport::logBrief("reader.section");
  noteSectionPageCount();
  // A page target tracked the reader's turns through the build: keep it (clamped). The
  // rest land now that the page count is final.
  applyPendingPosition(/*keepCurrentPage=*/true);
  requestUpdate();
}

void EpubReaderActivity::renderSectionBuildingPass(const int orientedMarginTop, const int orientedMarginRight,
                                                   const int orientedMarginBottom, const int orientedMarginLeft) {
  const int target = section->currentPage;
  const int built = static_cast<int>(section->activeBuildPageCount());
  if (buildTargetIsPage && target >= 0 && target < built && target != buildDisplayedPage) {
    // Drawn, or given up on: either way the step stops asking for this page. A page that
    // cannot be read now (no heap for it beside the parser) waits for the finished cache.
    buildDisplayedPage = target;
    auto page = section->loadPageFromActiveBuild(static_cast<uint16_t>(target));
    if (page) {
      drawBuildPage(*page, orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
      buildPopupShown = false;
      return;
    }
    LOG_ERR("ERS", "Mid-build page %d could not be read; waiting for the build", target);
  }
  // Not built yet, or a target that waits for the page count: the popup, once, over whatever
  // is on the panel.
  if (!buildPopupShown) {
    openingFeedback.finish();
    GUI.drawPopup(renderer, tr(STR_INDEXING));
    buildPopupShown = true;
  }
}

void EpubReaderActivity::drawBuildPage(Page& page, const int orientedMarginTop, const int orientedMarginRight,
                                       const int orientedMarginBottom, const int orientedMarginLeft) {
  const int viewportBottom = renderer.getScreenHeight() - orientedMarginBottom;
  const int viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  auto* fcm = renderer.getFontCacheManager();
  fcm->resetStats();
  {
    // Scan pass, prewarm, then the draw -- as renderContents does, minus the retry: a glyph
    // that does not fit beside the parser is missing from this draw only; the finished
    // chapter is drawn again in full.
    auto scope = fcm->createPrewarmScope();
    page.renderWithImagePlaceholders(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    if (ReaderUtils::footnotesOnPage()) {
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    }
    scope.endScanAndPrewarm();
    renderer.clearScreen();
    page.renderWithImagePlaceholders(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    if (ReaderUtils::footnotesOnPage()) {
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    }
  }
  renderStatusBar();
  if (SETTINGS.darkMode) renderer.invertScreen();
  ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  // Hand the glyph slots back before the build resumes: ~9 KB taken out of the middle of the
  // largest free block while the parser's working set holds the rest of the heap is what
  // starves the rest of the build. The next page's prewarm rebuilds them anyway.
  fcm->clearCache();

  // This page is on screen now, so it owns the footnote state (the list can be opened mid-build)
  // and counts as the book's first rendered page.
  std::vector<FootnoteEntry>().swap(currentPageFootnotes);
  currentPageHasFootnotes = !page.footnotes.empty();
  footnoteMarkerMask = FootnoteMarkers::scan(page);
  if (footnoteSelectIndex >= 0 && ((footnoteMarkerMask >> footnoteSelectIndex) & 1U) == 0) {
    footnoteSelectIndex = -1;
  }
  currentPageFootnotes = std::move(page.footnotes);
  openGate.markPageRendered();
}

void EpubReaderActivity::silentIndexNextChapterIfNeeded(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  if (!epub || !section || section->pageCount < 2) {
    return;
  }

  // Build the next chapter cache while the penultimate page is on screen.
  if (section->currentPage != section->pageCount - 2) {
    return;
  }

  const int nextSpineIndex = currentSpineIndex + 1;
  if (nextSpineIndex < 0 || nextSpineIndex >= epub->getSpineItemsCount()) {
    return;
  }

  Section nextSection(epub, nextSpineIndex, renderer);
  if (nextSection.loadSectionFile(SETTINGS.getReaderFontId(), SETTINGS.getReaderLineCompression(),
                                  SETTINGS.extraParagraphSpacing, SETTINGS.paragraphAlignment, viewportWidth,
                                  viewportHeight, SETTINGS.hyphenationEnabled, SETTINGS.embeddedStyle,
                                  SETTINGS.imageRendering, ReaderUtils::effectiveFootnoteDisplay(),
                                  SETTINGS.bionicReading, SETTINGS.readerTextLayout())) {
    return;
  }

  // Cheap and invisible: the glyph cache re-warms on the next render.
  if (!ReaderUtils::sectionBuildFitsNow()) {
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->clearCache();
    }
  }

  // Deliberately does NOT pause BLE, unlike the on-demand path. This prefetch
  // runs with the current chapter's layout still resident, which is what pins
  // the heap into pieces; measured on-device, tearing the BLE stack down here
  // returned 48KB of free heap and moved the largest block by 0 bytes. Killing
  // the user's remote for a build that then fails anyway is the worst outcome,
  // so when there is no room we skip. The chapter still gets built at the real
  // turn, where `section` has been released first and the heap is far less
  // fragmented — that path keeps its BleMemoryPause because it must succeed.
  if (!ReaderUtils::sectionBuildFitsNow()) {
    LOG_DBG("ERS", "Skipping prefetch of chapter %d: largest block %u < %u needed (deferred to chapter turn)",
            nextSpineIndex, static_cast<unsigned>(ReaderUtils::largestFreeBlock()),
            static_cast<unsigned>(ReaderUtils::SECTION_BUILD_REQUIRED_BLOCK));
    return;
  }

  LOG_DBG("ERS", "Silently indexing next chapter: %d (largest block %u)", nextSpineIndex,
          static_cast<unsigned>(ReaderUtils::largestFreeBlock()));

  if (!nextSection.createSectionFile(
          SETTINGS.getReaderFontId(), SETTINGS.getCodeFontId(), SETTINGS.getReaderLineCompression(),
          SETTINGS.extraParagraphSpacing, SETTINGS.paragraphAlignment, viewportWidth, viewportHeight,
          SETTINGS.hyphenationEnabled, SETTINGS.embeddedStyle, SETTINGS.imageRendering,
          ReaderUtils::effectiveFootnoteDisplay(), SETTINGS.bionicReading, SETTINGS.readerTextLayout())) {
    LOG_ERR("ERS", "Failed silent indexing for chapter: %d", nextSpineIndex);
  }
}

void EpubReaderActivity::saveProgress(int spineIndex, int currentPage, int pageCount) {
  pendingProgressSpine = spineIndex;
  pendingProgressPage = currentPage;
  pendingProgressCount = pageCount;
  progressDirty = true;
  flushProgress();

  const float chapterProgress =
      (pageCount > 0) ? static_cast<float>(currentPage) / static_cast<float>(pageCount) : 0.0f;
  const auto progressPercent = static_cast<int8_t>(epub->calculateProgress(spineIndex, chapterProgress) * 100.0f);
  // saveProgress() is called from render() (render task) on every page. Mutating/saving
  // READING_STATS there races the main task and crashes (storageMutex priority-disinherit), so
  // only record stats progress from the main task. Reaching/ending the book is still recorded
  // via loop() and onExit(); reading time accrues via noteActivity() on page turns.
  if (!activityManager.isOnRenderTask()) {
    READING_STATS.updateProgress(
        static_cast<uint8_t>(std::clamp(static_cast<int>(progressPercent), 0, 100)),
        progressPercent >= READING_COMPLETED_PERCENT, "",
        static_cast<uint8_t>(std::clamp(static_cast<int>((chapterProgress * 100.0f) + 0.5f), 0, 100)));
  }
}

void EpubReaderActivity::noteProgress(int spineIndex, int currentPage, int pageCount) {
  if (spineIndex == pendingProgressSpine && currentPage == pendingProgressPage && pageCount == pendingProgressCount) {
    return;  // re-render of the same page (status bar tick, popup dismiss, ...)
  }
  pendingProgressSpine = spineIndex;
  pendingProgressPage = currentPage;
  pendingProgressCount = pageCount;
  progressDirty = true;
  if (positionsSinceProgressFlush < UINT8_MAX) ++positionsSinceProgressFlush;

  if (spineIndex != lastSavedProgressSpine || positionsSinceProgressFlush >= PROGRESS_FLUSH_PAGES ||
      millis() - lastProgressFlushMs >= PROGRESS_FLUSH_MS) {
    flushProgress();
  }
}

void EpubReaderActivity::flushProgress() {
  if (!progressDirty || !epub || pendingProgressSpine < 0) return;
  // progress.bin + Recent Books live in EpubReaderUtils so the nearby position
  // sync screen can land a received position without coming back through here.
  EpubReaderUtils::saveProgress(*epub, pendingProgressSpine, pendingProgressPage, pendingProgressCount);
  progressDirty = false;
  positionsSinceProgressFlush = 0;
  lastSavedProgressSpine = pendingProgressSpine;
  lastProgressFlushMs = millis();
}

// cachedBookmarks stays resident for the whole reading session but only feeds
// the "this page is bookmarked" check. User-given names are list-screen data:
// release them here so a named bookmark costs the reader no heap.
static void dropBookmarkNames(std::vector<BookmarkEntry>& bookmarks) {
  for (auto& bookmark : bookmarks) {
    std::string().swap(bookmark.name);
  }
}

EpubReaderActivity::BookmarkToggleResult EpubReaderActivity::addBookmark() {
  // Bookmark toggle reads/writes SD files and page data; serialize with render()
  // to avoid storage mutex races between main and render tasks.
  if (activityManager.isOnRenderTask()) {
    LOG_ERR("ERS", "addBookmark() called on render task; ignoring");
    return BookmarkToggleResult::None;
  }

  RenderLock lock(*this);

  if (!section || !epub) {
    return BookmarkToggleResult::None;
  }

  const int currentPage = section->currentPage;
  const int pageCount = section->pageCount;
  if (currentPage < 0 || currentPage >= pageCount || pageCount <= 0) {
    return BookmarkToggleResult::None;
  }

  std::string pageText;
  if (auto page = section->loadPageFromSectionFile()) {
    for (const auto& el : page->elements) {
      if (el->getTag() != TAG_PageLine) {
        continue;
      }
      const auto& line = static_cast<const PageLine&>(*el);
      if (!line.getBlock()) {
        continue;
      }
      const auto& block = *line.getBlock();
      for (uint16_t i = 0; i < block.wordCount(); i++) {
        if (!pageText.empty()) {
          pageText += " ";
        }
        pageText += block.wordText(i);
      }
      if (pageText.size() > 300) {
        break;
      }
    }
  }

  CrossPointPosition pos = {currentSpineIndex, currentPage, pageCount};
  const KOReaderPosition koPos = ProgressMapper::toKOReader(epub, pos);

  BookmarkEntry entry;
  entry.percentage = koPos.percentage;
  entry.xpath = koPos.xpath;
  entry.summary = BookmarkUtil::sanitizeBookmarkSummary(pageText);
  entry.computedSpineIndex = static_cast<uint16_t>(std::max(0, currentSpineIndex));
  entry.computedChapterPageCount = static_cast<uint16_t>(std::max(0, pageCount));
  entry.computedChapterProgress = static_cast<uint16_t>(std::max(0, currentPage));

  const std::string path = BookmarkUtil::getBookmarkPath(epub->getPath());
  Storage.mkdir(BookmarkUtil::getBookmarksDir().c_str());

  std::vector<BookmarkEntry> bookmarks;
  if (Storage.exists(path.c_str())) {
    String json = Storage.readFile(path.c_str());
    if (!json.isEmpty()) {
      JsonSettingsIO::loadBookmarks(bookmarks, json.c_str());
    }
  }

  auto isSameBookmark = [&entry](const BookmarkEntry& existing) {
    if (!entry.xpath.empty() && !existing.xpath.empty()) {
      return existing.xpath == entry.xpath;
    }

    // Fallback for legacy/partial entries: compare normalized book percentage.
    static constexpr float BOOKMARK_PERCENT_EPSILON = 0.0005f;
    return std::fabs(existing.percentage - entry.percentage) <= BOOKMARK_PERCENT_EPSILON;
  };

  const auto existingIt = std::find_if(bookmarks.begin(), bookmarks.end(), isSameBookmark);
  if (existingIt != bookmarks.end()) {
    bookmarks.erase(existingIt);
    if (!JsonSettingsIO::saveBookmarks(bookmarks, path.c_str())) {
      LOG_ERR("ERS", "Failed to save bookmark to %s", path.c_str());
      return BookmarkToggleResult::None;
    }
    cachedBookmarks = std::move(bookmarks);
    dropBookmarkNames(cachedBookmarks);
    return BookmarkToggleResult::Removed;
  } else {
    bookmarks.insert(bookmarks.begin(), entry);
    if (!JsonSettingsIO::saveBookmarks(bookmarks, path.c_str())) {
      LOG_ERR("ERS", "Failed to save bookmark to %s", path.c_str());
      return BookmarkToggleResult::None;
    }
    cachedBookmarks = std::move(bookmarks);
    dropBookmarkNames(cachedBookmarks);
    return BookmarkToggleResult::Added;
  }
}

void EpubReaderActivity::reloadBookmarkCache() {
  cachedBookmarks.clear();
  if (!epub) {
    return;
  }
  const std::string path = BookmarkUtil::getBookmarkPath(epub->getPath());
  if (Storage.exists(path.c_str())) {
    String json = Storage.readFile(path.c_str());
    if (!json.isEmpty()) {
      JsonSettingsIO::loadBookmarks(cachedBookmarks, json.c_str());
      dropBookmarkNames(cachedBookmarks);
    }
  }
}

bool EpubReaderActivity::isCurrentPageBookmarked() const {
  if (!section || cachedBookmarks.empty()) {
    return false;
  }
  // Match on the cached page mapping the bookmark was created with; bookmarks made
  // under a different pagination (font size change etc.) simply don't light up.
  return std::any_of(cachedBookmarks.begin(), cachedBookmarks.end(), [this](const BookmarkEntry& b) {
    return b.computedSpineIndex == static_cast<uint16_t>(currentSpineIndex) &&
           b.computedChapterProgress == static_cast<uint16_t>(section->currentPage) &&
           b.computedChapterPageCount == static_cast<uint16_t>(section->pageCount);
  });
}

void EpubReaderActivity::recordStatsProgress() {
  if (!epub || !section || section->pageCount == 0) {
    return;
  }
  const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(section->pageCount);
  const auto progressPercent =
      static_cast<int8_t>(epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f);
  std::string chapterTitle;
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) {
    chapterTitle = epub->getTocItem(tocIndex).title;
  }
  READING_STATS.updateProgress(
      static_cast<uint8_t>(std::clamp(static_cast<int>(progressPercent), 0, 100)),
      progressPercent >= READING_COMPLETED_PERCENT, chapterTitle,
      static_cast<uint8_t>(std::clamp(static_cast<int>((chapterProgress * 100.0f) + 0.5f), 0, 100)));
}

std::unique_ptr<ProgressAutoSync::Payload> EpubReaderActivity::buildAutosyncPayload(
    const ProgressAutoSync::Trigger& trigger) {
  if (!epub || trigger.provider == ProgressAutoSync::Provider::None) {
    return nullptr;
  }

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;

  auto payload = makeUniqueNoThrow<ProgressAutoSync::Payload>();
  if (!payload) {
    LOG_ERR("PAS", "Autosync payload allocation failed");
    return nullptr;
  }

  payload->provider = trigger.provider;
  payload->epubPath = epub->getPath();
  payload->spineIndex = currentSpineIndex;
  payload->pageNumber = currentPage;
  payload->totalPages = totalPages;

  if (trigger.provider == ProgressAutoSync::Provider::BookFusion) {
    if (!makeBookFusionPosition(epub, currentSpineIndex, currentPage, totalPages, payload->bfPos)) {
      return nullptr;
    }
    payload->bookId = trigger.bookId;
    payload->bookPercent = payload->bfPos.percentage;
    // READING_STATS is main-task-only, so the reading-time total has to be read
    // here and carried; the sync task can never touch the store itself.
    if (const ReadingBookStats* bookStats = READING_STATS.findBook(payload->epubPath)) {
      payload->totalReadingMs = bookStats->totalReadingMs;
    }
    return payload;
  }

  // KOReader. The XPath must be generated here: ChapterXPathResolver reads the
  // chapter out of the EPUB, and Epub/zip access is not safe against the render
  // task re-parsing a chapter concurrently.
  const CrossPointPosition localPos = koSyncLocalPosition(currentPage, totalPages);
  const KOReaderPosition koPos = ProgressMapper::toKOReader(epub, localPos);
  payload->koXpath = koPos.xpath;
  payload->koXpathIsGuess = !koPos.structural;
  payload->koPercentage = koPos.percentage;
  payload->koPosition = ProgressMapper::toRichPosition(localPos, koPos);
  payload->bookPercent = koPos.percentage * 100.0f;
  // Empty unless the user turned Send Book Details on, so the default costs the
  // push nothing; the strings have to be copied here because the push releases
  // the Epub before it opens TLS.
  payload->koMetadata = KOReaderMetadata::fromBook(*epub);
  // The filename hash is trivial; the binary one reads the EPUB off SD, so the
  // sync task computes (and caches) that instead of stalling the page turn.
  if (KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::FILENAME) {
    payload->koDocumentHash = KOReaderDocumentId::calculateFromFilename(payload->epubPath);
  }
  return payload;
}

bool EpubReaderActivity::autosyncDueThisTurn() {
  // Cheapest possible bail-out: this runs on every page turn.
  if (SETTINGS.autosyncMode == CrossPointSettings::AUTOSYNC_OFF || !epub || !section || section->pageCount <= 0) {
    return false;
  }

  // Fire an armed sync only on the second page of a chapter. That's the
  // furthest point from silentIndexNextChapterIfNeeded()'s penultimate-page
  // build of the next chapter — the 32KB-contiguous allocation most likely to
  // fail if it collided with the WiFi stack. It's also a natural pause: the
  // reader has just settled into a new chapter.
  static constexpr int AUTOSYNC_FIRE_PAGE = 1;  // zero-based; the 2nd page
  if (ProgressAutoSync::isArmed() && section->currentPage == AUTOSYNC_FIRE_PAGE) {
    return true;
  }

  const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(section->pageCount);
  const float bookPercent = epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f;
  ProgressAutoSync::armIfThresholdCrossed(epub->getPath(), currentSpineIndex, bookPercent);
  return false;
}

bool EpubReaderActivity::runAutosyncNow() {
  const auto trigger = ProgressAutoSync::providerFor(epub->getPath());
  auto payload = buildAutosyncPayload(trigger);
  if (!payload) {
    ProgressAutoSync::disarm();
    return true;
  }
  // Autosync coexists with a Bluetooth remote. On a tight-heap board the BLE
  // stack holds ~56KB and shares the single radio with WiFi, so it MUST come
  // down before the push — otherwise the WiFi+TLS session has no heap. Pausing
  // it here (rather than leaving it to the section-build path) also keeps the
  // loop-task auto-restore fenced out for the whole memory-critical section. If
  // Bluetooth is "wanted", the reader's maybeAutoRestoreBluetooth() brings the
  // stack back once the push is done, the WiFi settle timer has elapsed, and a
  // chapter is resident again. Self-gating: on a roomy board pauseForMemory()
  // declines and this is a no-op (see DevicePolicy.h).
  std::optional<BleMemoryPause> blePause;
  blePause.emplace();

  const std::string epubPath = payload->epubPath;
  releaseBookForTls();

  if (ProgressAutoSync::heapAllowsPush()) {
    ProgressAutoSync::pushBlocking(*payload);
    // Bringing the BT controller up right after esp_wifi_stop() hard-freezes
    // this chip if it happens too soon. Stamp the WiFi-off time so the BLE
    // auto-restore honours BLE_WIFI_SETTLE_MS before re-enabling.
    BluetoothHIDManager::getInstance().noteWifiActivity();
  } else {
    ProgressAutoSync::disarm();
  }
  payload.reset();

  return reloadBookAfterTls(epubPath);
}

void EpubReaderActivity::runOpenPull() {
  if (!epub) return;
  const std::string epubPath = epub->getPath();
  // The boot clock sync is this boot's evidence about the network. When it ran
  // and still has no clock, the saved network was out of reach (away from home):
  // skip, rather than hold the reader for another join. When it never ran
  // (Sync Clock on Boot off — the RTC boards keep time without it) nothing says
  // either way, so try: the join gives up ~2 s after the driver rules the
  // network out (ProgressAutoSync's connectSilently).
  if (!TimeUtils::wasTimeSyncedThisBoot() && WifiTimeSync::bootAttemptStarted()) {
    LOG_INF("OPEN", "Sync on Open skipped: the boot clock sync found no network");
    return;
  }
  // Same provider precedence as every other sync path: a BookFusion-linked book
  // with a token goes to BookFusion, anything else to KOReader / CrossPoint Sync.
  // Each has its own Sync on Open switch, in its own settings screen.
  const auto trigger = ProgressAutoSync::providerFor(epubPath);
  LOG_INF("OPEN", "Sync on Open: provider %d (KOReader switch %d, BookFusion switch %d)",
          static_cast<int>(trigger.provider), KOREADER_STORE.getSyncOnOpen() ? 1 : 0, SETTINGS.bookfusionSyncOnOpen);
  OpenPullRemote remote;
  remote.provider = trigger.provider;
  OpenPull outcome = OpenPull::Skipped;
  if (trigger.provider == ProgressAutoSync::Provider::BookFusion && SETTINGS.bookfusionSyncOnOpen) {
    outcome = openPullBookFusion(epubPath, trigger.bookId, remote);
  } else if (trigger.provider == ProgressAutoSync::Provider::KOReader && KOREADER_STORE.getSyncOnOpen()) {
    outcome = openPullKOReader(epubPath, remote);
  }

  switch (outcome) {
    case OpenPull::Skipped:
    case OpenPull::Left:
      return;
    case OpenPull::Ask:
      askJumpToRemote(remote);  // redraws the page when it closes
      return;
    case OpenPull::Nothing:
#if CROSSPOINT_TIGHT_HEAP
      // The section went with the release: draw the same page back from its
      // cache (a quiet redraw of what is already on the panel).
      requestUpdate();
#endif
      return;
  }
}

bool EpubReaderActivity::beginOpenPullTls(std::optional<BleMemoryPause>& blePause) {
  {
    // A wedge in the WiFi bring-up (loop WDT reboot) would skip onExit().
    RenderLock lock(*this);
    flushProgress();
  }
  // Same budget as an autosync push: BLE down on a tight board, the book
  // released for the handshake (loaded back by reloadBookAfterTls). The page
  // stays on the panel throughout; only input waits (a few seconds).
  blePause.emplace();
  releaseBookForTls();
  return ProgressAutoSync::heapAllowsPush();
}

EpubReaderActivity::OpenPull EpubReaderActivity::openPullKOReader(const std::string& epubPath, OpenPullRemote& out) {
  // The binary hash reads the EPUB off SD; it must run while the Epub is alive.
  const std::string documentHash = KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::FILENAME
                                       ? KOReaderDocumentId::calculateFromFilename(epubPath)
                                       : KOReaderDocumentId::calculate(epubPath);
  if (documentHash.empty()) {
    LOG_ERR("OPEN", "Sync on Open: no document hash");
    return OpenPull::Skipped;
  }

  // Local position with paragraph precision, captured before the section goes.
  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;
  CrossPointPosition localPos = koSyncLocalPosition(currentPage, totalPages);
  localPos.hasResolvedSpineIndex = true;  // our own layout: spine and page are both trusted
  localPos.hasMappedPage = true;
  const KOReaderPosition localKoPos = ProgressMapper::toKOReader(epub, localPos);

  int64_t lastSyncTs = 0;
  const bool hasLastSyncTs = KOReaderSyncStateStore::loadLastSyncTimestamp(epubPath.c_str(), lastSyncTs);
  KOReaderStoredPosition lastSynced;
  const bool hasLastSynced = KOReaderSyncStateStore::loadLastSyncedPosition(epubPath.c_str(), lastSynced);

  std::optional<BleMemoryPause> blePause;
  KOReaderProgress remote;
  KOReaderSyncClient::Error result = KOReaderSyncClient::LOW_MEMORY;
  if (beginOpenPullTls(blePause)) {
    result = ProgressAutoSync::pullKOReaderBlocking(documentHash, remote);
    // See runAutosyncNow: the BLE auto-restore must wait out the WiFi settle time.
    BluetoothHIDManager::getInstance().noteWifiActivity();
  }
  if (!reloadBookAfterTls(epubPath)) return OpenPull::Left;

  if (result != KOReaderSyncClient::OK) {
    if (result != KOReaderSyncClient::NOT_FOUND) {
      LOG_INF("OPEN", "Sync on Open pull failed: %s", KOReaderSyncClient::errorString(result));
    }
    return OpenPull::Nothing;
  }

  // The record this device last pushed or pulled, read back: nothing new.
  static constexpr float kSamePercent = 0.0005f;
  if (hasLastSynced && std::fabs(remote.percentage - lastSynced.percentage) < kSamePercent) {
    LOG_INF("OPEN", "KOReader remote %.4f is the last synced position: nothing new", remote.percentage);
    return OpenPull::Nothing;
  }
  // With both timestamps, only a record saved after our last sync is newer (a
  // declined prompt records the remote time, so it is not asked again).
  // Without them only a position further on counts, as in the quick sync.
  const bool comparable = hasLastSyncTs && remote.timestamp > 0;
  if (comparable && remote.timestamp <= lastSyncTs) {
    LOG_INF("OPEN", "KOReader remote ts=%lld not after last sync ts=%lld: nothing new",
            static_cast<long long>(remote.timestamp), static_cast<long long>(lastSyncTs));
    return OpenPull::Nothing;
  }

  CrossPointPosition remotePos = ProgressMapper::toCrossPoint(
      epub, KOReaderPosition{remote.progress, remote.percentage}, currentSpineIndex, std::max(1, totalPages));
  ProgressMapper::refinePageFromLayout(epub, renderer, remotePos);
  if (!remotePos.hasMappedPage && remote.position.has_value()) {
    if (auto rich = ProgressMapper::fromRichPosition(epub, *remote.position)) {
      ProgressMapper::refinePageFromLayout(epub, renderer, *rich);
      remotePos = *rich;
    }
  }
  const ProgressComparison cmp = compareProgress(localPos, localKoPos.percentage, remotePos, remote.percentage);
  LOG_INF("OPEN", "KOReader remote %.4f ts=%lld vs local %.4f last ts=%lld: comparison %d", remote.percentage,
          static_cast<long long>(remote.timestamp), localKoPos.percentage, static_cast<long long>(lastSyncTs),
          static_cast<int>(cmp));
  if (cmp == ProgressComparison::Synchronized || (!comparable && cmp != ProgressComparison::RemoteAhead) ||
      remotePos.spineIndex < 0 || remotePos.spineIndex >= epub->getSpineItemsCount()) {
    return OpenPull::Nothing;
  }

  out.spine = remotePos.spineIndex;
  out.page = std::max(0, remotePos.pageNumber);
  out.percent = static_cast<int>(remote.percentage * 100.0f + 0.5f);
  strlcpy(out.device, remote.device.c_str(), sizeof(out.device));
  out.koPercentage = remote.percentage;
  out.koTimestamp = remote.timestamp;
  return OpenPull::Ask;
}

EpubReaderActivity::OpenPull EpubReaderActivity::openPullBookFusion(const std::string& epubPath, const uint32_t bookId,
                                                                    OpenPullRemote& out) {
  const int localSpine = currentSpineIndex;
  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;
  // The server's updated_at as of this device's last push or pull. Our own
  // push stores the server's reply time, so reading our own record back matches.
  char lastSyncAt[40] = {};
  const bool hasLastSyncAt = BookFusionBookIdStore::loadLastSyncAt(epubPath.c_str(), lastSyncAt, sizeof(lastSyncAt));

  std::optional<BleMemoryPause> blePause;
  BookFusionPosition remote;
  BookFusionSyncClient::Error result = BookFusionSyncClient::NETWORK_ERROR;
  if (beginOpenPullTls(blePause)) {
    result = ProgressAutoSync::pullBookFusionBlocking(bookId, remote);
    BluetoothHIDManager::getInstance().noteWifiActivity();
  }
  if (!reloadBookAfterTls(epubPath)) return OpenPull::Left;

  if (result != BookFusionSyncClient::OK) {
    if (result != BookFusionSyncClient::NOT_FOUND) {
      LOG_INF("OPEN", "Sync on Open pull failed: %s", BookFusionSyncClient::errorString(result));
    }
    return OpenPull::Nothing;
  }

  int spine = 0;
  float intra = 0.0f;
  if (!resolveBookFusionPosition(epub, remote, spine, intra)) return OpenPull::Nothing;
  // In-chapter page, estimated: the open chapter's real count, else the page
  // cache's per-chapter estimate. Only for the comparison and the prompt; the
  // jump itself goes by the fraction (pendingSpineProgress).
  int chapterPages = 0;
  if (spine == localSpine) {
    chapterPages = totalPages;
  } else if (spine < static_cast<int>(spinePageCountCache.size())) {
    chapterPages = spinePageCountCache[spine];
  }
  const int page = chapterPages > 0 ? std::min(chapterPages - 1, static_cast<int>(intra * chapterPages)) : 0;
  const bool same = spine == localSpine && page == currentPage;
  const bool remoteAhead = spine > localSpine || (spine == localSpine && page > currentPage);
  // BookFusion keeps the furthest position: a push from behind is ignored, and
  // its reply carries the server's record, which pushBookFusion stores as this
  // device's baseline (stamp and position both). So the baseline cannot say
  // whether this device ever *applied* a position from elsewhere; only where it
  // is can. A position ahead of this page is offered. One behind it is offered
  // only when written after our last sync (another device went back).
  const bool comparable = hasLastSyncAt && remote.updatedAt[0] != '\0';
  const bool newerStamp = comparable && strcmp(remote.updatedAt, lastSyncAt) > 0;
  char declinedAt[40] = {};
  const bool declined = remote.updatedAt[0] != '\0' &&
                        BookFusionBookIdStore::loadOpenDeclinedAt(epubPath.c_str(), declinedAt, sizeof(declinedAt)) &&
                        strcmp(declinedAt, remote.updatedAt) == 0;
  LOG_INF("OPEN", "BookFusion remote %.1f%% (%s) spine %d page %d vs local spine %d page %d, last sync %s%s",
          remote.percentage, remote.updatedAt, spine, page, localSpine, currentPage, hasLastSyncAt ? lastSyncAt : "-",
          declined ? ", declined before" : "");
  if (same || declined || !(remoteAhead || newerStamp)) return OpenPull::Nothing;

  out.spine = spine;
  out.page = page;
  out.intra = intra;
  out.percent = static_cast<int>(remote.percentage + 0.5f);
  out.bf = remote;
  return OpenPull::Ask;
}

void EpubReaderActivity::askJumpToRemote(const OpenPullRemote& remote) {
  char heading[48];
  if (!spinePageCountCache.empty() && cachedTotalBookPages > 0) {
    // The book page number the status bar would show there.
    int bookPage = remote.page + 1;
    for (int i = 0; i < remote.spine && i < static_cast<int>(spinePageCountCache.size()); i++) {
      bookPage += spinePageCountCache[i];
    }
    snprintf(heading, sizeof(heading), tr(STR_JUMP_TO_PAGE_FORMAT), bookPage);
  } else {
    snprintf(heading, sizeof(heading), tr(STR_JUMP_TO_PERCENT_FORMAT), remote.percent);
  }
  char body[96];
  if (remote.device[0] != '\0') {
    snprintf(body, sizeof(body), tr(STR_NEWER_POSITION_FROM_FORMAT), remote.device, remote.percent);
  } else {
    snprintf(body, sizeof(body), tr(STR_NEWER_POSITION_FORMAT), remote.percent);
  }

  // Heap: one small dialog, two short strings and the OpenPullRemote copy in the
  // result callback (~130 bytes), all gone when the dialog closes.
  auto confirm = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, heading, body);
  if (!confirm) {
    LOG_ERR("OPEN", "OOM: jump-to-remote prompt");
    requestUpdate();
    return;
  }
  startActivityForResult(std::move(confirm), [this, remote](const ActivityResult& r) {
    if (!epub) return;
    const std::string bookPath = epub->getPath();
    const char* path = bookPath.c_str();
    const bool bookFusion = remote.provider == ProgressAutoSync::Provider::BookFusion;

    if (r.isCancelled) {
      // Stay here. Record that this remote position has been seen so the next
      // wake does not ask about it again; the next push sends ours.
      if (bookFusion) {
        // Its own marker: last_sync_at may already hold this stamp (a push's
        // reply), so it cannot record the refusal (openPullBookFusion).
        if (remote.bf.updatedAt[0] != '\0') BookFusionBookIdStore::saveOpenDeclinedAt(path, remote.bf.updatedAt);
      } else if (remote.koTimestamp > 0) {
        KOReaderSyncStateStore::saveLastSyncTimestamp(path, remote.koTimestamp);
      }
      requestUpdate();
      return;
    }

    // Same bookkeeping as each provider's manual pull, so the next sync sees
    // this position as the synced one.
    if (bookFusion) {
      if (remote.bf.updatedAt[0] != '\0') BookFusionBookIdStore::saveLastSyncAt(path, remote.bf.updatedAt, false);
      BookFusionBookIdStore::saveLastSyncedPosition(path, storedPositionFromBookFusion(remote.bf));
    } else {
      if (remote.koTimestamp > 0) {
        KOReaderSyncStateStore::saveLastSyncTimestamp(path, remote.koTimestamp);
      } else {
        int64_t localTs = 0;
        if (localEpochSeconds(localTs)) KOReaderSyncStateStore::saveLastSyncTimestamp(path, localTs);
      }
      KOReaderStoredPosition stored;
      stored.percentage = remote.koPercentage;
      stored.spineIndex = remote.spine;
      stored.pageNumber = remote.page;
      stored.totalPages = 0;
      KOReaderSyncStateStore::saveLastSyncedPosition(path, stored);
    }

    {
      RenderLock lock(*this);
      currentSpineIndex = remote.spine;
      cachedChapterTotalPageCount = 0;
      pendingPageJump.reset();
      if (bookFusion) {
        // BookFusion names a fraction of the chapter, placed once it is laid
        // out (as the BookFusion sync's own pull does).
        nextPageNumber = 0;
        pendingSpineProgress = remote.intra;
        pendingPercentJump = true;
      } else {
        nextPageNumber = remote.page;
        saveProgress(currentSpineIndex, nextPageNumber, 0);
      }
      section.reset();
      pagesUntilFullRefresh = 1;  // a clean full refresh on the jump
    }
    requestUpdate();
  });
}

void EpubReaderActivity::releaseBookForTls() {
#if CROSSPOINT_TIGHT_HEAP
  // Release the chapter layout AND the book metadata before the TLS session,
  // exactly as the manual sync does. The wolfSSL handshake is far leaner than
  // the old mbedTLS one (no 2x16KB contiguous record pair, X25519 key share),
  // but the reader idles around 70KB free and the WiFi stack alone takes
  // ~40KB, so this insurance stays until the new headroom is measured
  // on-device with BLE up. The section reloads from its cache file on the
  // next render; the Epub is reloaded by reloadBookAfterTls().
  //
  // None of this applies to a PSRAM board, where the session runs with
  // megabytes free — and holding onto the chapter there is what lets
  // pageTurn() render the page *before* an autosync push instead of after it.
  {
    RenderLock lock(*this);
    if (section) {
      nextPageNumber = section->currentPage;
      cachedChapterTotalPageCount = section->pageCount;
      section.reset();
    }
    epub.reset();
  }
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();  // re-warms on the next render
  }
#endif
}

bool EpubReaderActivity::reloadBookAfterTls(const std::string& epubPath) {
#if CROSSPOINT_TIGHT_HEAP
  // Reload the book metadata released above. Failing here leaves the reader
  // with no book, so bail to Home rather than rendering a half-dead activity.
  RenderLock lock(*this);
  epub = std::make_shared<Epub>(epubPath, "/.crosspoint");
  // Framebuffer-leased inflate dictionary: this reload runs right after a WiFi/TLS
  // session, when the heap is at its most fragmented (see ReaderActivity::loadEpub).
  InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
  if (!epub->load(true, SETTINGS.embeddedStyle == 0)) {
    LOG_ERR("PAS", "Failed to reload epub after a sync");
    onGoHome();
    return false;
  }
#else
  (void)epubPath;
#endif
  return true;
}

#if CROSSPOINT_GRAY16_IMAGE
bool EpubReaderActivity::presentGray16Page(Page& page, const int orientedMarginLeft, const int orientedMarginTop,
                                           const int viewportBottom, const int viewportWidth, const bool withPictures) {
  // A text page needs the two-step text turn (beginGray16Text); a driver with
  // only displayGray16Image (the X4 Pro's UC8179) shows picture pages, as one
  // clean draw, and nothing else.
  if (!withPictures && display.gray16DeepLevels() == 0) return false;
  // The pictures are painted below in 8 bits from the 4 bpp page, not drawn
  // into the planes (ImageBlock::render).
  renderer.setGray16ImagesDeferred(true);
  const uint16_t w = display.getDisplayWidth(), h = display.getDisplayHeight();
  const size_t levelBytes = static_cast<size_t>(w / 2) * h;  // 192 KB at 800x480
  const size_t frameBytes = display.getBufferSize();         // 48 KB
  if (!gray16Buffer) {
    // Far over internal RAM's budget: PSRAM, which the Picco always has.
    gray16Buffer =
        static_cast<uint8_t*>(heap_caps_malloc(levelBytes + frameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!gray16Buffer) {
      LOG_ERR("ERS", "16-level text: no PSRAM for %u bytes", static_cast<unsigned>(levelBytes + frameBytes));
      return false;
    }
    // Fast, non-flashing turns between pages, a full clean one every
    // refresh-frequency pages (the same cadence as the B/W reader's HALF).
    display.setGray16Turn(static_cast<uint8_t>(std::max(1, SETTINGS.getRefreshFrequency() - 1)));
    if (display.gray16TextSoftLevel() >= 0) display.setGray16TextSoftPull(gray16::TEXT_SOFT_PULL);
  }
  const unsigned long t0 = millis();
  // Dark mode: the page is composed as in light mode, then every level is
  // complemented (0 <-> 15), so the base and the passes see an ordinary
  // 16-level page that happens to be mostly black. bwFrame stays the
  // un-inverted B/W page: overlays draw on it and invert at display time.
  const bool dark = SETTINGS.darkMode != 0;
  uint8_t* const levels = gray16Buffer;
  uint8_t* const bwFrame = gray16Buffer + levelBytes;
  uint8_t* const fb = renderer.getFrameBuffer();
  memcpy(bwFrame, fb, frameBytes);  // the B/W page just rendered
  // Level tables per glyph format: 4-bit coverage (16 entries: a 4-bit SD
  // font, and the 2-bit fonts' four tones at entries 0/5/10/15), the built-in
  // reader fonts' 4-bit values (16, coverage >> 4) and 8-bit TrueType glyphs
  // (256). For each, the tone, the base (deep levels black) and the soft
  // plane. Static, 864 bytes: built once from the driver's measured tones and
  // paths, Picco (S3) only.
  static uint8_t coverage[16], fullInk[16], softInk[16];
  static uint8_t coverageTop[16], fullInkTop[16], softInkTop[16];
  static uint8_t coverage8[256], fullInk8[256], softInk8[256];
  // Picture pages: the picture's levels (jpirnay's ordered dither), and the
  // paths' deep levels / soft level, which their text-turn base is taken from.
  static GrayLevelQuantizer quantizer;  // 512 B of tables, Picco only
  static uint16_t deepLevels = 0;
  static int textSoftLevel = -1;
  static bool coverageReady = false;
  if (!coverageReady) {
    const int16_t* lstarX10 = display.gray16LevelLstar();
    const uint16_t deep = display.gray16DeepLevels();
    if (!lstarX10) {
      LOG_ERR("ERS", "16-level text: no measured tones from the driver");
      return false;
    }
    float lstar[16];
    for (int l = 0; l < 16; ++l) lstar[l] = lstarX10[l] / 10.0f;
    const int softLevel = display.gray16TextSoftLevel();  // -1: these paths pull every deep level back in the passes
    if (deep) {
      gray16::textCoverageLevels(coverage, lstar, deep);
      gray16::textCoverageLevelsTopBits(coverageTop, lstar, deep);
      gray16::textCoverageLevels8(coverage8, lstar, deep);
    } else {
      // No text turn: the glyph tones go in a clean image draw, nearest level each.
      gray16::coverageLevels(coverage, lstar);
      memcpy(coverageTop, coverage, sizeof(coverageTop));  // no such glyphs on a board without the turn
      gray16::coverageLevels8(coverage8, lstar);
    }
    deepLevels = deep;
    textSoftLevel = softLevel;
    uint8_t lightness[16];  // whole L*, as GrayLevelQuantizer takes them
    for (int l = 0; l < 16; ++l) lightness[l] = static_cast<uint8_t>((lstarX10[l] + 5) / 10);
    if (!quantizer.init(lightness, 16)) LOG_ERR("ERS", "16-level pictures: measured tones do not fall; disabled");
    for (int c = 0; c < 16; ++c) {
      fullInk[c] = (deep >> coverage[c]) & 1 ? 15 : 0;
      softInk[c] = coverage[c] == softLevel ? 15 : 0;
      fullInkTop[c] = (deep >> coverageTop[c]) & 1 ? 15 : 0;
      softInkTop[c] = coverageTop[c] == softLevel ? 15 : 0;
    }
    for (int c = 0; c < 256; ++c) {
      fullInk8[c] = (deep >> coverage8[c]) & 1 ? 15 : 0;
      softInk8[c] = coverage8[c] == softLevel ? 15 : 0;
    }
    coverageReady = true;
  }
  const auto setLevels = [&](const uint8_t* table16, const uint8_t* tableTop, const uint8_t* table256) {
    renderer.setGray16Levels(table16);
    renderer.setGray16LevelsTopBits(tableTop);
#if CROSSPOINT_VECTOR_FONTS
    renderer.setGray16Levels8(table256);
#else
    (void)table256;
#endif
  };
  // One render of the page in GRAY16_PLANE mode: glyphs ink where their level
  // has the plane's bit; everything else draws black (level 15).
  const auto renderPlane = [&](const uint8_t plane) {
    renderer.clearScreen();
    renderer.setRenderMode(GfxRenderer::GRAY16_PLANE);
    renderer.setGray16Plane(plane);
    page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    if (ReaderUtils::footnotesOnPage())
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    drawClippingHighlights();
    drawReadingGuides();
    renderStatusBar();
    renderer.setRenderMode(GfxRenderer::BW);
  };
  // Folds the four plane renders (cleared bit = ink) into the 4 bpp page.
  const size_t rowBytes = static_cast<size_t>(w / 8);
  const auto renderLevels = [&](const uint8_t* table, const uint8_t* tableTop, const uint8_t* table8) {
    memset(levels, 0, levelBytes);
    setLevels(table, tableTop, table8);
    for (uint8_t plane = 0; plane < 4; ++plane) {
      renderPlane(plane);
      const uint8_t hi = static_cast<uint8_t>(1u << (plane + 4)), lo = static_cast<uint8_t>(1u << plane);
      for (uint16_t y = 0; y < h; ++y) {
        const uint8_t* src = fb + y * rowBytes;
        uint8_t* dst = levels + static_cast<size_t>(y) * (w / 2);
        for (size_t xb = 0; xb < rowBytes; ++xb) {
          const uint8_t ink = static_cast<uint8_t>(~src[xb]);
          if (!ink) continue;
          uint8_t* d = dst + xb * 4;
          if (ink & 0x80) d[0] |= hi;
          if (ink & 0x40) d[0] |= lo;
          if (ink & 0x20) d[1] |= hi;
          if (ink & 0x10) d[1] |= lo;
          if (ink & 0x08) d[2] |= hi;
          if (ink & 0x04) d[2] |= lo;
          if (ink & 0x02) d[3] |= hi;
          if (ink & 0x01) d[3] |= lo;
        }
      }
    }
    memcpy(fb, bwFrame, frameBytes);  // menus and overlays draw over the B/W page
  };
  // Every level to its complement: no borrow crosses a nibble, so a byte-wise
  // NOT inverts both pixels. 192 KB of PSRAM, a word at a time.
  const auto invertLevels = [&]() {
    auto* words = reinterpret_cast<uint32_t*>(levels);  // gray16Buffer is heap-aligned
    for (size_t i = 0; i < levelBytes / sizeof(uint32_t); ++i) words[i] = ~words[i];
  };
  // The text turn's base (and soft plane, for paths that have a soft level)
  // from the composed levels: 1 bpp panel-native, cleared bit = ink. The base
  // must hold exactly the deep-path levels black. On failure the B/W page is
  // back in the framebuffer.
  const auto beginTextTurnFromLevels = [&](const char* what) -> bool {
    uint8_t* soft = nullptr;
    if (textSoftLevel >= 0) {
      soft = static_cast<uint8_t*>(
          heap_caps_malloc(frameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));  // 48 KB, freed below
      if (!soft) {
        LOG_ERR("ERS", "%s: no PSRAM for the soft plane", what);
        memcpy(fb, bwFrame, frameBytes);
        return false;
      }
      memset(soft, 0xFF, frameBytes);
    }
    memset(fb, 0xFF, frameBytes);
    for (uint16_t y = 0; y < h; ++y) {
      const uint8_t* row = levels + static_cast<size_t>(y) * (w / 2);
      for (uint16_t x = 0; x < w; ++x) {
        const uint8_t l = (x & 1) ? (row[x / 2] & 0x0F) : (row[x / 2] >> 4);
        const size_t byte = static_cast<size_t>(y) * rowBytes + x / 8;
        const uint8_t bit = static_cast<uint8_t>(0x80 >> (x & 7));
        if ((deepLevels >> l) & 1) fb[byte] &= static_cast<uint8_t>(~bit);
        if (soft && l == textSoftLevel) soft[byte] &= static_cast<uint8_t>(~bit);
      }
    }
    const bool based = display.beginGray16Text(fb, soft);
    if (soft) heap_caps_free(soft);
    if (!based) {
      memcpy(fb, bwFrame, frameBytes);
      LOG_ERR("ERS", "%s: base refused; normal page instead", what);
    }
    return based;
  };
  if (withPictures) {
    // The text turn, not a clean image draw: no full clears going in, and the
    // next page clears its grays like any text page's. The page's text levels
    // (deep split as on a text page), then each picture decoded again in 8 bits
    // over its box; the base is then taken from the composed levels, since it
    // must hold exactly the deep-path levels black, pictures included. A picture
    // that fails keeps the box the page drew; none painted and the page goes out
    // as usual. The dither still aims at the clean-draw tones: the turn's own
    // (page history makes them somewhat darker) are not measured for these paths.
    if (quantizer.levels() != 16) return false;
    renderLevels(coverage, coverageTop, coverage8);
    const Gray16Sink sink{levels, w, h, &quantizer, &renderer};
    const int painted = page.renderImagesGray16(renderer, orientedMarginLeft, orientedMarginTop, sink);
    const unsigned long tComposed = millis();
    if (painted == 0) {
      LOG_DBG("ERS", "16-level pictures: none decoded, the page goes out as usual");
      return false;
    }
    if (dark) invertLevels();
    if (!deepLevels) {
      // No text turn on this panel (the X4 Pro's UC8179): the composed page as
      // one clean 16-level image draw, a flash like the sleep cover's; the
      // driver makes the next frame a full one.
      const bool ok = display.displayGray16Image(levels, HalDisplay::HALF_REFRESH, true);
      memcpy(fb, bwFrame, frameBytes);  // menus and overlays draw over the B/W page
      if (!ok) {
        LOG_ERR("ERS", "16-level pictures: image draw refused; normal page instead");
        return false;
      }
      LOG_INF("ERS", "16-level picture page (image draw): %d picture(s), composed %lu ms, drawn %lu ms", painted,
              tComposed - t0, millis() - tComposed);
      return true;
    }
    if (!beginTextTurnFromLevels("16-level pictures")) return false;
    const unsigned long tBase = millis();
    display.finishGray16Text(levels, true);
    memcpy(fb, bwFrame, frameBytes);  // menus and overlays draw over the B/W page
    LOG_INF("ERS", "16-level picture page: %d picture(s), composed %lu ms, base %lu ms, gray passes %lu ms", painted,
            tComposed - t0, tBase - tComposed, millis() - tBase);
    return true;
  }

  if (dark) {
    // Dark mode: the levels first (there is no plane render of the inverted
    // page), complemented, then the base taken from them as a picture page's
    // is. The page is up a little later than in light mode, where the base
    // goes out while the levels render.
    renderLevels(coverage, coverageTop, coverage8);
    invertLevels();
    const unsigned long tPlanes = millis();
    if (!beginTextTurnFromLevels("16-level dark text")) return false;
    const unsigned long tBase = millis();
    display.finishGray16Text(levels, true);
    memcpy(fb, bwFrame, frameBytes);  // menus and overlays draw over the B/W page
    LOG_INF("ERS", "16-level dark page: planes %lu ms, base %lu ms, gray passes %lu ms", tPlanes - t0, tBase - tPlanes,
            millis() - tBase);
    return true;
  }

  // 1. The base: the dark levels (deep-black path) black, about every pixel
  //    two thirds covered or more (gray16::TEXT_BASE_COVERAGE; a 2-bit font's
  //    dark and black pixels), up with the reader's usual B/W turn: the page
  //    reads at once.
  //    The lightest deep level's pixels go in a second plane (the start of
  //    `levels`, not filled yet) so the turn pulls them back to gray itself.
  uint8_t* const soft = levels;
  setLevels(softInk, softInkTop, softInk8);
  renderPlane(3);
  memcpy(soft, fb, frameBytes);
  setLevels(fullInk, fullInkTop, fullInk8);
  renderPlane(3);
  if (!display.beginGray16Text(fb, soft)) {
    memcpy(fb, bwFrame, frameBytes);
    LOG_ERR("ERS", "16-level text: base refused; normal page instead");
    return false;
  }
  const unsigned long tBase = millis();
  // 2. The levels, rendered while the base draws, then the calibrated passes.
  renderLevels(coverage, coverageTop, coverage8);
  const unsigned long tPlanes = millis();
  display.finishGray16Text(levels, true);
  LOG_INF("ERS", "16-level page: base at %lu ms, planes %lu ms, gray passes %lu ms", tBase - t0, tPlanes - tBase,
          millis() - tPlanes);
  return true;
}
#endif

#if CROSSPOINT_GRAY16_PLANES
bool EpubReaderActivity::presentGray16PlanesPage(Page& page, const int orientedMarginLeft, const int orientedMarginTop,
                                                 const int viewportBottom, const int viewportWidth) {
  // The UC8253 X3's two-pass 16-level planes (freeink-sdk PR #220) without a
  // page buffer: the page is rendered once per plane into the one framebuffer
  // (Gray16Planes.h) and each plane goes to the controller as it is done. Six
  // renders a page against the B/W reader's one, hence the "(test)" toggle;
  // zuyan9's reader hides that behind RLE-compressed planes staged while idle,
  // the next step if the turns feel slow.
  const unsigned long t0 = millis();
  // Glyph coverage -> level: a 4-bit font's coverage is its level; the 2-bit
  // fonts' quarter and three-quarter tones sit on PR #220's calibrated
  // split-rail anchors 6 and 9, as the pictures' do.
  static constexpr uint8_t kCoverageLevels[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  static constexpr uint8_t kCoverageLevels2Bit[4] = {0, 6, 9, 15};
  renderer.setGray16Levels(kCoverageLevels);
  renderer.setGray16Levels2Bit(kCoverageLevels2Bit);
#if CROSSPOINT_VECTOR_FONTS
  {
    uint8_t levels8[256];
    for (int c = 0; c < 256; ++c) levels8[c] = static_cast<uint8_t>((c * 15 + 127) / 255);
    renderer.setGray16Levels8(levels8);
  }
#endif
  renderer.setGray16ImagesDeferred(false);  // every plane draws the pictures' 4-bit .px4 levels (ImageBlock)

  // One plane: the page in GRAY16_PLANE mode, ink where `mask` has the pixel's
  // level. A pass plane is then inverted whole: 1 where the mask has the
  // level, 0 elsewhere, white and black included (no drive on either).
  const auto renderPlane = [&](const uint16_t mask, const bool passPlane) {
    renderer.clearScreen();
    renderer.setRenderMode(GfxRenderer::GRAY16_PLANE);
    renderer.setGray16LevelMask(mask);
    page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    if (ReaderUtils::footnotesOnPage())
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    drawClippingHighlights();
    drawReadingGuides();
    renderStatusBar();
    renderer.setRenderMode(GfxRenderer::BW);
    if (passPlane) renderer.invertScreen();
  };

  // 1. The base: levels 8..15 black, on the one-pass cross-dissolve (FAST) or,
  //    every refresh-frequency pages, the single bipolar scrub (HALF) that is
  //    this path's periodic clean. It runs while the pass-1 planes render.
  const bool scrub = pagesUntilFullRefresh <= 1;
  renderPlane(gray16planes::kMaskBwClear, false);
  renderer.displayGray16BaseAsync(scrub ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  pagesUntilFullRefresh = scrub ? SETTINGS.getRefreshFrequency() : pagesUntilFullRefresh - 1;
  const unsigned long tBase = millis();
  // A turn queued meanwhile wants the next page, not this one's grey. The base
  // is a complete B/W page and the controller holds it in both planes once the
  // waveform ends, so the next turn is an ordinary differential one.
  if (queuedPageTurns.load(std::memory_order_relaxed) != 0) {
    LOG_DBG("ERS", "16-level planes skipped after the base: a page turn is waiting");
    return true;
  }

  // 2. Pass 1, coarse: DTM1 then DTM2. The first copy waits the base out.
  renderPlane(gray16planes::kMaskPass1Dtm1, true);
  renderer.copyGrayscaleLsbBuffers();
  renderPlane(gray16planes::kMaskPass1Dtm2, true);
  renderer.copyGrayscaleMsbBuffers();
  renderer.displayGray16Pass1Async();
  const unsigned long tPass1 = millis();

  // 3. Pass 2, fine.
  renderPlane(gray16planes::kMaskPass2Dtm1, true);
  renderer.copyGrayscaleLsbBuffers();
  renderPlane(gray16planes::kMaskPass2Dtm2, true);
  renderer.copyGrayscaleMsbBuffers();
  renderer.displayGray16Pass2Async();
  const unsigned long tPass2 = millis();

  // 4. Cleanup: DTM1 holds every inked level as 0 ("prior ink"), so the next
  //    FAST turn (a page, a menu, a popup) cross-dissolves in one pass. The
  //    same plane is the B/W baseline put back in DTM2, and it stays in the
  //    framebuffer as the page the menus and overlays draw over (the light AA
  //    fringes read as ink there).
  renderPlane(gray16planes::kMaskCleanupBlack, false);
  renderer.beginGray16Cleanup();
  renderer.copyGrayscaleLsbBuffers();
  renderer.finishGray16Cleanup();
  // The sunlight fading fix parks the rails after every page; the passes needed
  // them up until here. Otherwise the driver's 1.2 s idle power-off takes them.
  if (SETTINGS.fadingFix) renderer.powerOffScreen();
  LOG_INF("ERS", "16-level planes: base at %lu ms, pass 1 %lu ms, pass 2 %lu ms, cleanup %lu ms (%s base)", tBase - t0,
          tPass1 - tBase, tPass2 - tPass1, millis() - tPass2, scrub ? "scrub" : "dissolve");
  return true;
}
#endif

void EpubReaderActivity::renderContents(Page& page, const int orientedMarginTop, const int orientedMarginRight,
                                        const int orientedMarginBottom, const int orientedMarginLeft) {
  const auto t0 = millis();
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  // Text Darkness for this paint only -- the B/W frame, the gray strip/overlay
  // passes and the 16-level planes all run inside this call -- so menus and
  // every other screen keep their text as converted.
  const GfxRenderer::TextDarknessScope darkness(renderer, SETTINGS.textDarkness);

  // Degraded-heap guard: with the BLE stack (and especially a connected remote)
  // resident, the heap can fragment to where the render's contiguous
  // allocations no longer fit even with ~10KB total free — glyphs go missing
  // and any unchecked allocation aborts the device. Tear the stack down instead
  // (same BleMemoryPause the section builds use, safe from the render task);
  // the freed ~50KB defragments the render, and the reader's auto-restore
  // re-enables BLE once the page settles. The remote reconnects on its next
  // press. Crashing loses the reading session; a reconnect press does not.
  {
    auto& btMgr = BluetoothHIDManager::getInstance();
    if (btMgr.isEnabled() && ESP.getMaxAllocHeap() < BT_RENDER_MIN_LARGEST_BLOCK) {
      LOG_INF("ERS", "Largest free block %u < %lu before render; pausing Bluetooth to defragment",
              ESP.getMaxAllocHeap(), (unsigned long)BT_RENDER_MIN_LARGEST_BLOCK);
      BleMemoryPause blePause;  // stack goes down now; flag clears at scope end so auto-restore can re-arm
      // Without the defer, restore's ~5s retry re-enables into the same tight
      // heap and the guard fires again — an endless enable/reload/pause cycle.
      btMgr.deferAutoRestore(BT_GUARD_RESTORE_DEFER_MS);
    }
  }

  auto* fcm = renderer.getFontCacheManager();
  fcm->resetStats();

  // The image failure list dedupes across this page's BW and band passes only.
  // Clearing it here means an image that failed under transient heap pressure
  // gets another chance on the next page instead of staying blank for the boot.
  ImageBlock::clearRenderFailures();

  // The cached-pixel RAM slot belongs to one page render. Release it on every
  // exit path — including the early returns below — so it is never still
  // holding up to ~84KB when the next page starts building.
  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;

  const int viewportBottom = renderer.getScreenHeight() - orientedMarginBottom;
  const int viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;

  // Font prewarm: scan pass accumulates text, then prewarm, then real render.
  // Retried once if the prewarm could not fit a glyph buffer — see below.
  const uint32_t heapBefore = esp_get_free_heap_size();
  std::optional<FontCacheManager::PrewarmScope> scope;
  for (uint8_t attempt = 0;; attempt++) {
    scope.reset();  // hand back a failed attempt's glyph buffers before retrying
    scope.emplace(fcm->createPrewarmScope());
    page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);  // scan pass
    if (ReaderUtils::footnotesOnPage())
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    scope->endScanAndPrewarm();

    // Ground truth, unlike the largest-block guard above, which only predicts:
    // the prewarm has just reported that a glyph buffer would not fit, so this
    // page WILL paint with characters missing — the "losing words" a connected
    // page-turner produces once free heap sits near 10KB. The only meaningful
    // heap to reclaim here is the BLE stack's ~50KB, so give it back and lay
    // the page out again. One retry only: if it still doesn't fit, the heap is
    // short for some other reason and looping would just stall the page turn.
    if (!fcm->glyphAllocFailed() || attempt > 0) break;
    auto& btMgr = BluetoothHIDManager::getInstance();
    if (!btMgr.isEnabled()) break;
    LOG_INF("ERS", "Glyph buffer alloc failed (free=%lu largest=%u); pausing Bluetooth and re-rendering page",
            (unsigned long)esp_get_free_heap_size(), ESP.getMaxAllocHeap());
    BleMemoryPause blePause;          // flag clears at scope end so auto-restore can re-arm
    if (!blePause.didPause()) break;  // nothing was freed; a second pass would fail identically
    // Without the defer, restore's ~5s retry re-enables into the same tight heap.
    btMgr.deferAutoRestore(BT_GUARD_RESTORE_DEFER_MS);
  }
  // After the prewarm so the advance-width lookups hit the warmed glyph cache.
  computeClippingHighlights(page, orientedMarginLeft, orientedMarginTop);
  computeReadingGuides(page, orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft);
  computePageImageBoxes(page, orientedMarginLeft, orientedMarginTop);
  const uint32_t heapAfter = esp_get_free_heap_size();
  fcm->logStats("prewarm");
  const auto tPrewarm = millis();

  LOG_DBG("ERS", "Heap: before=%lu after=%lu delta=%ld", heapBefore, heapAfter,
          (int32_t)heapAfter - (int32_t)heapBefore);

  // Images want the grayscale planes whether or not TEXT anti-aliasing is on —
  // a photo dithered to pure black and white loses most of its detail, and that
  // is independent of how the reader likes their glyphs rendered.
  //
  // Both are skipped when images are suppressed (e.g. Bluetooth holds the heap):
  // the image area is blank, so the slow blank+double-refresh+gray-cleanup dance
  // would only burn several CPU-bound seconds per page for nothing. That stall is
  // what makes a BLE clicker feel dead on image pages — its one-shot press pulses
  // collapse or debounce away while the render task churns. Blank image => render
  // like plain text, and page turns stay responsive.
  // Also skipped in dark mode: the AA LUT is computed for black-on-white, and the
  // intermediate display + re-render on the inverted framebuffer would cancel out
  // to a blank page (text and background both end up white).
  const bool pageHasImages = page.hasImages();
#if CROSSPOINT_GRAY16_PLANES
  // The 16-level planes draw pictures from their 4-bit .px4, not the .pxc.
  const bool picturesIn4Bit = SETTINGS.textGray16 && display.supportsGray16Planes();
#else
  const bool picturesIn4Bit = false;
#endif
  const bool imagesNeedDecode =
      pageHasImages && !renderer.areImagesSuppressed() && page.hasImagesNeedingDecode(picturesIn4Bit);
  // The cached-pixel RAM slot competes with the decoders for the same heap, and
  // the decoders lose badly (36KB for JPEG, 60KB for PNG, against a slot of up
  // to ~84KB). On a page that still has something to decode, skip the slot and
  // stream from SD as before; by the next visit everything is cached and the
  // slot is free to take.
  ImageBlock::setRenderCacheAllowed(!imagesNeedDecode);
  // Image Grayscale off (globally or for this book): no planes for images, and
  // the B/W pass dithers them instead of drawing the planes' dark base (in
  // dark mode too, where no planes are drawn either way).
  const bool imageGrayscaleWanted = SETTINGS.imageGrayscale != 0;
  renderer.setImagesBwDither(!imageGrayscaleWanted);
  const bool needsImageGrayscale =
      pageHasImages && imageGrayscaleWanted && !SETTINGS.darkMode && !renderer.areImagesSuppressed();
  const bool needsTextGrayscale = SETTINGS.textAntiAliasing && !SETTINGS.darkMode;
  const bool needsAnyGrayscale = needsTextGrayscale || needsImageGrayscale;
  display.setOverlayFullTone(needsImageGrayscale);
  const bool afterPlainPage = std::exchange(greyPassSkipped, false);

  // Absolute planes carry the whole page — background included — instead of
  // masking two intermediate levels over a separately displayed B/W base. That
  // removes the panel's dependence on recovering the base from what is already
  // on screen, which is what makes the overlay path need the blank/double-
  // refresh dance below. Only offered where the controller accepts it.
  const bool absoluteImageGrayscale = needsImageGrayscale && !gpio.deviceIsX3() &&
                                      display.getController() == HalDisplay::Controller::UC8279 &&
                                      renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  // Strip support differs per mode, so ask about the mode actually chosen
  // rather than using the overlay-only supportsStripGrayscale().
  const auto grayCaps = renderer.grayscaleCapabilities(absoluteImageGrayscale ? HalDisplay::GrayscaleMode::Absolute
                                                                              : HalDisplay::GrayscaleMode::Overlay);
  // X3 (UC8253) text pages with a grey pass to follow: the B/W page goes out through the
  // two-call split (triggerDisplay/completeDisplay) so the first grey strip renders while the
  // ~380 ms FAST waveform runs, instead of after it. Strips render into scratch, so the
  // framebuffer the post-waveform DTM1 sync re-reads is untouched. Not with the fading fix,
  // which parks the rails after every refresh (nothing may overlap it), and never on the X4
  // family, where the ordinary blocking call keeps its exact behaviour (its triggerDisplay()
  // completes inline anyway). The image branches above keep their own refresh sequence.
  const bool overlapBwWaveform = needsAnyGrayscale && grayCaps.stripUploads && gpio.deviceIsX3() &&
                                 !SETTINGS.fadingFix && !absoluteImageGrayscale && !needsImageGrayscale;
  bool bwRefreshPending = false;
  // EEGO A4: the B/W page is with the driver, waiting for its greys (displayGrayBaseWithRefreshCycle).
  bool greyBaseOwed = false;

  // What each grayscale plane pass has to draw. With text AA on that is the whole
  // page (glyphs carry the anti-aliasing); with it off only the images do, and
  // re-rendering every glyph per band would pay the full AA cost for no AA.
  // Footnotes are text, so they follow needsTextGrayscale too.
  const auto renderGrayscalePass = [&]() {
    if (absoluteImageGrayscale || needsTextGrayscale) {
      page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
      if (ReaderUtils::footnotesOnPage())
        page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                             SETTINGS.readerTextLayout());
    } else {
      page.renderImages(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    }
    // Absolute planes are the whole image, so anything omitted here renders as
    // the cleared background rather than falling through to the B/W frame.
    if (absoluteImageGrayscale) renderStatusBar();
  };

  // First visit to a page whose images aren't cached yet: show the text with
  // outline boxes where the images go, so the reader gets a readable page
  // immediately instead of the previous one while a multi-second decode runs.
  // Costs one extra FAST_REFRESH, and only until the .pxc exists.
  if (imagesNeedDecode) {
    page.renderWithImagePlaceholders(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
    if (ReaderUtils::footnotesOnPage())
      page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                           SETTINGS.readerTextLayout());
    renderStatusBar();
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    renderer.clearScreen();
  }

#if CROSSPOINT_GRAY16_PLANES
  // UC8253 X3, 16-Level Text on: any page that wants grey (anti-aliased text,
  // pictures) through the two-pass planes, whose base is its own render of the
  // page (levels 8..15 black), so the B/W render below is skipped. Footnote
  // selection keeps the plain fast path. Refused (never on a UC8279-batch X3,
  // or inverted) means the ordinary page below.
  if (SETTINGS.textGray16 && needsAnyGrayscale && footnoteSelectIndex < 0 && display.supportsGray16Planes() &&
      presentGray16PlanesPage(page, orientedMarginLeft, orientedMarginTop, viewportBottom, viewportWidth)) {
    fcm->logStats("gray16_planes");
    return;
  }
#endif

  page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
  if (ReaderUtils::footnotesOnPage())
    page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                         SETTINGS.readerTextLayout());
  drawClippingHighlights();
  drawReadingGuides();
  renderStatusBar();
  fcm->logStats("bw_render");
  const auto tBwRender = millis();

  if (footnoteSelectIndex >= 0) {
    // Footnote selection: the B/W page with one marker inverted, on a fast
    // refresh. No grayscale pass — the highlight moves on every press, and the
    // page gets its normal render back the moment the selection closes.
    drawFootnoteSelection(page, orientedMarginLeft, orientedMarginTop);
    if (SETTINGS.darkMode) renderer.invertScreen();
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }

#if CROSSPOINT_GRAY16_IMAGE
  // The 16-level paths take dark mode too: the page is composed as levels in
  // RAM, so inverting it is a complement of every level (presentGray16Page),
  // unlike the 4-shade passes below, which needsTextGrayscale /
  // needsImageGrayscale keep out of dark mode.
  const bool gray16Able = display.supportsGray16Image();
  const bool text16 = SETTINGS.textGray16 && SETTINGS.textAntiAliasing && gray16Able;
  const bool pictures16 = pageHasImages && imageGrayscaleWanted && !renderer.areImagesSuppressed() && gray16Able;
  // 16-level text: text pages (no images: those keep the planes below)
  // through the panel's 16-level path with non-flashing turns.
  if (text16 && !pageHasImages &&
      presentGray16Page(page, orientedMarginLeft, orientedMarginTop, viewportBottom, viewportWidth)) {
    return;
  }
  // Pictures at the panel's 16 levels (Image Grayscale on), on the
  // non-flashing 16-level text turn.
  if (pictures16 && presentGray16Page(page, orientedMarginLeft, orientedMarginTop, viewportBottom, viewportWidth,
                                      /*withPictures=*/true)) {
    return;
  }
#endif

  if (absoluteImageGrayscale) {
    // No blanking dance: the panel takes the B/W frame as an explicit base and
    // then receives every pixel again in the planes, so there is nothing to
    // recover from what is already on screen.
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute, pagesUntilFullRefresh <= 1
                                                                                ? HalDisplay::HALF_REFRESH
                                                                                : HalDisplay::FAST_REFRESH)) {
      LOG_ERR("ERS", "Absolute grayscale base refused; falling back to B/W");
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
      return;
    }
    pagesUntilFullRefresh = 1;
  } else if (needsImageGrayscale && !display.combinesGrayscaleBase()) {
    // Double FAST_REFRESH with selective image blanking (pablohc's technique):
    // HALF_REFRESH sets particles too firmly for the grayscale LUT to adjust.
    // Instead, blank only the image area and do two fast refreshes.
    // Step 1: Display page with image area blanked (text appears, image area white)
    // Step 2: Re-render with images and display again (images appear clean)
    int16_t imgX, imgY, imgW, imgH;
    if (page.getImageBoundingBox(imgX, imgY, imgW, imgH)) {
      renderer.fillRect(imgX + orientedMarginLeft, imgY + orientedMarginTop, imgW, imgH, false);
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);

      // Re-render page content to restore images into the blanked area
      // Status bar is not re-rendered here to avoid reading stale dynamic values (e.g. battery %)
      // The highlight only adds black pixels, so reapplying it over the re-render is harmless.
      page.render(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, orientedMarginTop);
      if (ReaderUtils::footnotesOnPage())
        page.renderFootnotes(renderer, SETTINGS.getReaderFontId(), orientedMarginLeft, viewportBottom, viewportWidth,
                             SETTINGS.readerTextLayout());
      drawClippingHighlights();
      drawReadingGuides();
      renderStatusBar();
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    } else {
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    }
    // The image's own page is handled above and doesn't count toward the full
    // refresh cadence. But the grayscale pass below leaves gray charge in the
    // image region that a plain fast diff on the *next* page can't clear, so
    // text there ghosts gray (#2190). Force the next ordinary page onto the
    // HALF ghost-cleanup path, which drives every pixel to its target
    // regardless of residue.
    pagesUntilFullRefresh = 1;
  } else {
    if (SETTINGS.darkMode) renderer.invertScreen();
    if (overlapBwWaveform) {
      ReaderUtils::triggerWithRefreshCycle(renderer, pagesUntilFullRefresh);
      bwRefreshPending = true;
    } else if (needsAnyGrayscale && grayCaps.stripUploads && !afterPlainPage) {
      greyBaseOwed = ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
    } else {
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
    }
  }
  const auto tDisplay = millis();
  // Every exit from here on must have waited the split refresh out: the next render writes the
  // framebuffer, which the X3's post-waveform DTM1 sync still has to read. No-op without a split.
  unsigned long waveformWaitMs = 0;
  const auto finishBwRefresh = [&]() {
    if (!bwRefreshPending) return;
    const auto tWait = millis();
    renderer.completeDisplay();
    waveformWaitMs = millis() - tWait;
    bwRefreshPending = false;
  };
  // The grey pass is dropped: the B/W page must be on the panel on its own.
  const auto skipGreyPass = [&]() {
    finishBwRefresh();
    if (greyBaseOwed) renderer.cleanupGrayscaleWithFrameBuffer();
    greyBaseOwed = false;
    greyPassSkipped = true;
  };

  // Tiled grayscale: render each plane band-by-band into a small scratch and
  // stream straight to the controller, leaving the BW framebuffer intact so no
  // full-frame storeBwBuffer is needed; controller RAM is re-synced from the
  // live framebuffer afterward. The page is re-rendered ceil(H/STRIP_ROWS) times
  // per plane, but renderCharImpl culls out-of-band glyphs before decode so the
  // cost stays close to one render. Both text (drawPixel) and images
  // (DirectPixelWriter) honor the active strip target.
  // Runs for anti-aliased text, for images, or both — see needsAnyGrayscale.
  // Flipping does not wait for the grey: the black-and-white page is on the panel, and a turn
  // that arrived while it was drawn (requestPageTurn queues it) wants the next page, not this
  // one's anti-aliasing. The two plane passes are most of a page's render time (1.1 s measured
  // on the X4 Pro), so they are dropped and the page stays plain. Witchhunt-reader's rule.
  if (needsAnyGrayscale && queuedPageTurns.load(std::memory_order_relaxed) != 0) {
    LOG_DBG("ERS", "Grey pass skipped: a page turn is waiting");
    skipGreyPass();
    return;
  }

  if (needsAnyGrayscale && grayCaps.stripUploads) {
    const int gh = renderer.getDisplayHeight();
    const int gwBytes = renderer.getDisplayWidthBytes();

    // A tight or fragmented heap (typical with Bluetooth resident) often can't
    // fit the full 8KB scratch, which used to drop AA for the page. Shorter
    // strips need proportionally more render passes per plane (band culling
    // keeps each pass cheap), so degrade the strip height before giving up.
    int stripRows = 0;
    std::unique_ptr<uint8_t[]> scratch;
    for (const int tryRows : {80, 40, 20}) {
      scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * tryRows);
      if (scratch) {
        stripRows = tryRows;
        break;
      }
    }
    if (!scratch) {
      skipGreyPass();
      LOG_ERR("ERS", "OOM: grayscale strip scratch (even %d bytes); skipping AA this page", gwBytes * 20);
    } else {
      if (stripRows != 80) {
        LOG_INF("ERS", "Grayscale strip scratch degraded to %d rows (%d bytes)", stripRows, gwBytes * stripRows);
      }
      // One band of the current plane into the scratch; the framebuffer is untouched.
      const auto renderStrip = [&](const int y, const int rows) {
        renderer.beginStripTarget(scratch.get(), y, rows);
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderGrayscalePass();
        maskClippingHighlightsInGrayPlane();
        renderer.endStripTarget();
      };
      // A turn that lands while a strip is drawn wants the next page, not this one's grey.
      // Witchhunt-reader checks between its planes; the strips are our finer grain. The pass
      // stops at the next strip boundary, nothing is committed, and the cleanup below rebases
      // the controller on the B/W frame already on the panel.
      const auto turnWaiting = [this]() { return queuedPageTurns.load(std::memory_order_relaxed) != 0; };
      bool aborted = false;
      int stripsDone = 0;

      // Bands may be streamed in any order: X4 windows each via setRamArea, X3
      // via PTL. With the split refresh the first strip renders while the B/W
      // waveform runs; finishBwRefresh() waits the rest out before its upload
      // (the controller cannot take plane data mid-waveform) and is a no-op
      // from the second strip on.
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
      for (int y = 0; y < gh; y += stripRows) {
        if (turnWaiting()) {
          aborted = true;
          break;
        }
        const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
        renderStrip(y, rows);
        finishBwRefresh();
        renderer.writeGrayscalePlaneStrip(true, scratch.get(), y, rows);
        ++stripsDone;
      }
      const auto tGrayLsb = millis();

      // MSB plane.
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
      for (int y = 0; !aborted && y < gh; y += stripRows) {
        if (turnWaiting()) {
          aborted = true;
          break;
        }
        const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
        renderStrip(y, rows);
        renderer.writeGrayscalePlaneStrip(false, scratch.get(), y, rows);
        ++stripsDone;
      }
      const auto tGrayMsb = millis();

      if (aborted) {
        finishBwRefresh();  // aborted before the first upload: the waveform is still owed
        LOG_DBG("ERS", "Grey pass aborted after %d strip(s): a page turn is waiting", stripsDone);
        // Leaving grayscale mode first cancels an armed absolute pass, so the partial planes
        // are dropped rather than committed; the cleanup then re-syncs controller RAM from the
        // intact B/W framebuffer, as it does after a complete pass.
        renderer.setRenderMode(GfxRenderer::BW);
        renderer.cleanupGrayscaleWithFrameBuffer();  // also paints a base still owed
        greyPassSkipped = true;
        return;
      }

      // Commit the planes before leaving grayscale mode. setRenderMode(BW)
      // cancels an armed absolute pass, so doing it first would throw the
      // planes away. Harmless either way for overlay, which displayGrayBuffer()
      // does not consult the render mode for.
      renderer.displayGrayBuffer();
      renderer.setRenderMode(GfxRenderer::BW);
      const auto tGrayDisplay = millis();

      // BW framebuffer is intact; re-sync controller RAM for the next
      // differential page turn directly from it.
      renderer.cleanupGrayscaleWithFrameBuffer();
      const auto tCleanup = millis();

      const auto tEnd = millis();
      // With the split refresh, display= is the trigger alone and gray_lsb= carries the wait
      // for the waveform's remainder; the line below says how much of it the first strip hid.
      LOG_DBG("ERS",
              "Page render (tiled): prewarm=%lums bw_render=%lums display=%lums gray_lsb=%lums "
              "gray_msb=%lums gray_display=%lums cleanup=%lums total=%lums",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayLsb - tDisplay, tGrayMsb - tGrayLsb,
              tGrayDisplay - tGrayMsb, tCleanup - tGrayDisplay, tEnd - t0);
      if (overlapBwWaveform) {
        LOG_DBG("ERS", "Grey pass overlap: first strip drawn under the B/W waveform, waited %lums for its end",
                waveformWaitMs);
      }
    }
  } else {
    // Fallback path for a controller without strip support. grayscale rendering
    // TODO: Only do this if font supports it
    if (needsAnyGrayscale) {
      // Save the BW frame before the grayscale passes overwrite it, restore
      // after. Only needed when grayscale actually renders.
      renderer.storeBwBuffer();
      const auto tBwStore = millis();

      renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
      renderGrayscalePass();
      renderer.copyGrayscaleLsbBuffers();
      const auto tGrayLsb = millis();

      // Render and copy to MSB buffer
      renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
      renderer.setRenderMode(GfxRenderer::GRAYSCALE_MSB);
      renderGrayscalePass();
      renderer.copyGrayscaleMsbBuffers();
      const auto tGrayMsb = millis();

      // display grayscale part
      renderer.displayGrayBuffer();
      const auto tGrayDisplay = millis();
      renderer.setRenderMode(GfxRenderer::BW);
      renderer.restoreBwBuffer();
      const auto tBwRestore = millis();

      const auto tEnd = millis();
      LOG_DBG("ERS",
              "Page render: prewarm=%lums bw_render=%lums display=%lums bw_store=%lums "
              "gray_lsb=%lums gray_msb=%lums gray_display=%lums bw_restore=%lums total=%lums",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tBwStore - tDisplay, tGrayLsb - tBwStore,
              tGrayMsb - tGrayLsb, tGrayDisplay - tGrayMsb, tBwRestore - tGrayDisplay, tEnd - t0);
    } else {
      // No anti-aliasing: BW frame already displayed above, no grayscale to
      // render, so no save/restore.
      const auto tEnd = millis();
      LOG_DBG("ERS", "Page render: prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
              tBwRender - tPrewarm, tDisplay - tBwRender, tEnd - t0);
    }
  }
}

void EpubReaderActivity::renderStatusBar() const {
  using CPS = CrossPointSettings;

  // Hints render in every orientation, but the reserved layout space only lines up in
  // portrait (the widgets draw in portrait coords). In landscape/inverted the hints
  // overlay the edge (read sideways) and no space is reserved.
  const bool hintsActive = SETTINGS.showButtonHints != CPS::BUTTON_HINTS_OFF;

  // Record what the Bluetooth icon now shows, so the idle loop only redraws for a
  // connect the page doesn't already reflect.
  statusBarShowsRemote = BluetoothHIDManager::getInstance().hasConnectedDevice();

  // Master hide (reader shortcut): skip the whole bar — including the
  // auto-page-turn banner it hosts — but keep the footnote/button-hint tail
  // below, which draws independently of the bar.
  if (SETTINGS.statusBarHidden) {
    renderStatusBarTail(hintsActive);
    return;
  }

  // Calculate progress in book
  const int currentPage = section->currentPage + 1;
  const float pageCount = section->pageCount;
  const float sectionChapterProg = (pageCount > 0) ? (static_cast<float>(currentPage) / pageCount) : 0;
  const float bookProgress = epub->calculateProgress(currentSpineIndex, sectionChapterProg) * 100;

  // Auto page-turn banner replaces the titles in the centre cluster while active.
  std::string centerOverride;
  int textYOffset = 0;
  if (automaticPageTurnActive) {
    if (autoPageTurnMode) {
      centerOverride = tr(STR_AUTO_TURN_ENABLED) + std::string("Auto");
    } else {
      centerOverride = tr(STR_AUTO_TURN_ENABLED) + std::to_string(pageTurnDuration / 1000) + "s";
    }

    // Offset the banner text when there is no status/progress-bar strip below it.
    const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
    if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
      textYOffset += UITheme::getStatusBarTextLaneHeight();
    }
  }

  // Book and chapter titles are independent, positionable elements; only build the
  // ones that are actually placed (the chapter lookup touches the TOC).
  std::string bookTitle;
  if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_BOOK_TITLE)) {
    bookTitle = epub->getTitle();
  }
  std::string chapterTitle;
  if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_CHAPTER_TITLE)) {
    chapterTitle = tr(STR_UNNAMED);
    const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
    if (tocIndex != -1) {
      const auto tocItem = epub->getTocItem(tocIndex);
      chapterTitle = tocItem.title;
    }
  }

  // Time-left: chapter and book remaining time are independent elements. Compute
  // each only when it is placed and a reading-speed estimate exists.
  uint32_t chapterTimeLeftSeconds = 0;
  uint32_t bookTimeLeftSeconds = 0;
  if (SETTINGS.readingSpeedSecondsPerPage > 0) {
    if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_CHAPTER_TIME_LEFT)) {
      const int pagesLeft = static_cast<int>(pageCount) - currentPage;
      if (pagesLeft > 0) {
        chapterTimeLeftSeconds = static_cast<uint32_t>(pagesLeft) * SETTINGS.readingSpeedSecondsPerPage;
      }
    }
    if (SETTINGS.statusBarElementPlaced(CPS::SB_ELEM_BOOK_TIME_LEFT)) {
      int pagesLeft = 0;
      if (!spinePageCountCache.empty() && cachedTotalBookPages > 0) {
        // Book: use actual per-chapter page counts from cache
        int pagesBeforeChapter = 0;
        for (int i = 0; i < currentSpineIndex && i < static_cast<int>(spinePageCountCache.size()); i++) {
          pagesBeforeChapter += spinePageCountCache[i];
        }
        pagesLeft = cachedTotalBookPages - pagesBeforeChapter - currentPage;
      } else {
        // Fallback: estimate from current chapter's byte fraction of the book
        const float sectionStart = epub->calculateProgress(currentSpineIndex, 0.0f);
        const float sectionEnd = epub->calculateProgress(currentSpineIndex, 1.0f);
        const float sectionFraction = sectionEnd - sectionStart;
        pagesLeft = (sectionFraction > 0.001f)
                        ? static_cast<int>((1.0f - bookProgress / 100.0f) / sectionFraction * pageCount)
                        : static_cast<int>(pageCount) - currentPage;
      }
      if (pagesLeft > 0) {
        bookTimeLeftSeconds = static_cast<uint32_t>(pagesLeft) * SETTINGS.readingSpeedSecondsPerPage;
      }
    }
  }

#if FREEINK_CAP_TOUCH
  // Touch boards draw no front hint bar and reserve no strip for one
  // (computeOrientedMargins, renderButtonHints), so the status bar stays on
  // the bottom edge; lifting it would float it over empty space.
  const int statusPaddingBottom = 0;
#else
  // When space is reserved for the front hint bar (portrait), lift the status bar above it.
  const bool hintsReserved = hintsActive && SETTINGS.orientation == CPS::PORTRAIT;
  const int statusPaddingBottom = hintsReserved ? UITheme::getInstance().getMetrics().buttonHintsHeight : 0;
#endif
  const bool pageBookmarked = isCurrentPageBookmarked();
  GUI.drawStatusBar(renderer, bookProgress, currentPage, pageCount, bookTitle, chapterTitle, chapterTimeLeftSeconds,
                    bookTimeLeftSeconds, pageBookmarked, statusPaddingBottom, textYOffset, centerOverride);
  // The top bar shows whatever elements were placed on it; the layout already
  // reserved its strip in computeOrientedMargins.
  if (UITheme::getTopStatusBarHeight() > 0) {
    GUI.drawStatusBarSide(renderer, StatusBarSide::Top, StatusBarSide::Top, bookProgress, currentPage, pageCount,
                          bookTitle, chapterTitle, chapterTimeLeftSeconds, bookTimeLeftSeconds, pageBookmarked);
  }

  renderStatusBarTail(hintsActive);
}

// Footnote-return hint / button hints strip below the bar; drawn whether or
// not the status bar itself is shown.
void EpubReaderActivity::renderStatusBarTail(const bool hintsActive) const {
  if (footnoteSelectIndex >= 0) {
    // The footnote-return hint's band (below), saying what the controls do while
    // a marker is highlighted. Sized from the font so the line is not clipped.
    int ot, or_, ob, ol;
    renderer.getOrientedViewableTRBL(&ot, &or_, &ob, &ol);
    const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
    const int hintH = std::max(
        {static_cast<int>(UITheme::getInstance().getStatusBarHeight()), ReaderUtils::FOOTNOTE_HINT_HEIGHT, lineH + 4});
    const int y = renderer.getScreenHeight() - ob - hintH;
    renderer.fillRect(0, y, renderer.getScreenWidth(), hintH, true);
    renderer.drawCenteredText(
        UI_10_FONT_ID, y + (hintH - lineH) / 2,
        mappedInput.hasTouch() ? tr(STR_FOOTNOTE_SELECT_HINT_TOUCH) : tr(STR_FOOTNOTE_SELECT_HINT), false);
  } else if (footnoteDepth > 0) {
    int ot, or_, ob, ol;
    renderer.getOrientedViewableTRBL(&ot, &or_, &ob, &ol);
    const int statusH = UITheme::getInstance().getStatusBarHeight();
    const int hintH = std::max(statusH, ReaderUtils::FOOTNOTE_HINT_HEIGHT);
    const int y = renderer.getScreenHeight() - ob - hintH;
    renderer.fillRect(0, y, renderer.getScreenWidth(), hintH, true);
    renderer.drawCenteredText(UI_10_FONT_ID, y + (hintH - 12) / 2, tr(STR_FOOTNOTE_RETURN), false);
  } else if (hintsActive) {
    // Footnote return hint takes the bottom slot while reading a footnote; otherwise
    // show the button-action hints.
    renderButtonHints();
  }

#if CROSSPOINT_DEBUG_HINT_GRID
  // TEMPORARY hint-placement aid ([env:eego_a4_grid]). Drawn in the PORTRAIT frame, the same
  // one renderButtonHints() uses, so a coordinate read off this grid can go straight into
  // drawSideButtonHints / drawPowerButtonHint. Lines every 50px, bold + labelled every 100px.
  {
    const auto origOrientation = renderer.getOrientation();
    renderer.setOrientation(GfxRenderer::Orientation::Portrait);
    const int w = renderer.getScreenWidth();
    const int h = renderer.getScreenHeight();
    char label[16];  // "768x552" fits; stack, no heap
    for (int x = 0; x < w; x += 50) renderer.drawLine(x, 0, x, h - 1, (x % 100 == 0) ? 3 : 1, true);
    for (int y = 0; y < h; y += 50) renderer.drawLine(0, y, w - 1, y, (y % 100 == 0) ? 3 : 1, true);
    const int textH = renderer.getTextHeight(SMALL_FONT_ID);
    for (int x = 100; x < w; x += 100) {
      for (int y = 100; y < h; y += 100) {
        snprintf(label, sizeof(label), "%d,%d", x, y);
        const int tw = renderer.getTextWidth(SMALL_FONT_ID, label);
        renderer.fillRect(x + 3, y + 3, tw + 4, textH + 4, false);
        renderer.drawText(SMALL_FONT_ID, x + 5, y + 5, label);
      }
    }
    snprintf(label, sizeof(label), "%dx%d", w, h);
    const int tw = renderer.getTextWidth(SMALL_FONT_ID, label);
    renderer.fillRect(w / 2 - tw / 2 - 4, 8, tw + 8, textH + 6, false);
    renderer.drawText(SMALL_FONT_ID, w / 2 - tw / 2, 11, label);
    renderer.setOrientation(origOrientation);
  }
#endif
}

void EpubReaderActivity::renderButtonHints() const {
  using A = CrossPointSettings::READER_ACTION;

  // Long-press modes show each button's long-press action; otherwise its short-press one.
  // Front-only modes show just the front-button bar (no side/power hints).
  const bool longMode = CrossPointSettings::buttonHintsLong(SETTINGS.showButtonHints);
  const bool frontOnly = CrossPointSettings::buttonHintsFrontOnly(SETTINGS.showButtonHints);
  const auto label = [longMode](uint8_t shortField, uint8_t longField) -> const char* {
    return ReaderControlsActivity::actionName(static_cast<A>(longMode ? longField : shortField));
  };

  // The hint widgets are portrait-designed (drawButtonHints force-renders portrait; the side
  // boxes use portrait-fixed coords). Render the whole thing in portrait so coordinates stay
  // valid and in-bounds in every reading orientation — in landscape/inverted the hints just
  // appear sideways along the panel edge.
  const auto origOrientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

#if !FREEINK_CAP_TOUCH
  // Front-button actions -> themed bottom hint bar. mapLabels positions each logical
  // role's label under the physical button it maps to (handles remap + orientation swap).
  //
  // Deliberately absent on the X4 Pro. There the theme's bottom strip is the
  // Full Touch action bar (ActionBar.h) -- tap targets, not labels -- and these
  // four roles are the reader's SWIPE actions, which a tap must not fire. The
  // reader also force-renders these widgets in portrait coords, so publishing
  // tap rects from here would place them in the wrong frame in landscape. The
  // reserved strip is dropped to match, in the viewport code above.
  const auto front = mappedInput.mapLabels(label(SETTINGS.readerShortPressBack, SETTINGS.readerLongPressBack),
                                           label(SETTINGS.readerShortPressConfirm, SETTINGS.readerLongPressConfirm),
                                           label(SETTINGS.readerShortPressLeft, SETTINGS.readerLongPressLeft),
                                           label(SETTINGS.readerShortPressRight, SETTINGS.readerLongPressRight));
  GUI.drawButtonHints(renderer, front.btn1, front.btn2, front.btn3, front.btn4);
#endif

  if (!frontOnly) {
    // Side Up/Down actions -> themed side hint boxes.
    // Side Up/Down actions fire on PageBack/PageForward, which trade physical
    // keys in some orientations: keep each label on the key that fires it.
    const char* sideUpLabel = label(SETTINGS.readerShortPressSideUp, SETTINGS.readerLongPressSideUp);
    const char* sideDownLabel = label(SETTINGS.readerShortPressSideDown, SETTINGS.readerLongPressSideDown);
    if (MappedInputManager::sidePageKeysFollowOrientation()) std::swap(sideUpLabel, sideDownLabel);
    GUI.drawSideButtonHints(renderer, sideUpLabel, sideDownLabel);

    // Power button -> side-mounted hint. Short-press is configurable; long-press is fixed to Sleep.
    const char* powerLabel =
        longMode ? tr(STR_SLEEP) : ReaderControlsActivity::actionName(static_cast<A>(SETTINGS.readerShortPressPower));
    GUI.drawPowerButtonHint(renderer, powerLabel);
  }

  renderer.setOrientation(origOrientation);
}

void EpubReaderActivity::navigateToHref(const std::string& hrefStr, const bool savePosition) {
  if (!epub) return;
  clearQueuedPageTurns();

  // Extract fragment anchor (e.g. "#note1" or "chapter2.xhtml#note1")
  std::string anchor;
  const auto hashPos = hrefStr.find('#');
  if (hashPos != std::string::npos && hashPos + 1 < hrefStr.size()) {
    anchor = hrefStr.substr(hashPos + 1);
  }

  // Check for same-file anchor reference (#anchor only)
  bool sameFile = !hrefStr.empty() && hrefStr[0] == '#';

  int targetSpineIndex;
  if (sameFile) {
    targetSpineIndex = currentSpineIndex;
  } else {
    targetSpineIndex = epub->resolveHrefToSpineIndex(hrefStr);
  }

  if (targetSpineIndex < 0) {
    LOG_DBG("ERS", "Could not resolve href: %s", hrefStr.c_str());
    return;
  }

  {
    RenderLock lock(*this);
    // A link followed from the book's own contents page is a chapter jump, not a
    // footnote: Back must land on the page read before the contents, not on the
    // contents page, so no return position is pushed for it. The check reads the
    // head of the current chapter from the ZIP, hence under the render lock.
    // A failed read keeps today's behaviour (push). CrossInk f5be9eb7eb.
    bool saveReturnPosition = savePosition && section;
    if (saveReturnPosition) {
      bool sourceScanSucceeded = false;
      const bool contentsNavigation = epub->isNavigationDocumentSpine(currentSpineIndex, &sourceScanSucceeded);
      if (!sourceScanSucceeded) {
        LOG_ERR("ERS", "Could not inspect contents source for link: %s", hrefStr.c_str());
      }
      saveReturnPosition = !contentsNavigation;
    }
    if (saveReturnPosition && footnoteDepth < MAX_FOOTNOTE_DEPTH) {
      savedPositions[footnoteDepth] = {currentSpineIndex, section->currentPage};
      footnoteDepth++;
      LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", footnoteDepth, currentSpineIndex, section->currentPage);
    }
    pendingAnchor = std::move(anchor);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    section.reset();
  }
  requestUpdate();
  LOG_DBG("ERS", "Navigated to spine %d for href: %s", targetSpineIndex, hrefStr.c_str());
}

void EpubReaderActivity::restoreSavedPosition() {
  if (footnoteDepth <= 0) return;
  clearQueuedPageTurns();
  footnoteDepth--;
  const auto& pos = savedPositions[footnoteDepth];
  LOG_DBG("ERS", "Restoring position [%d]: spine %d, page %d", footnoteDepth, pos.spineIndex, pos.pageNumber);

  {
    RenderLock lock(*this);
    currentSpineIndex = pos.spineIndex;
    nextPageNumber = pos.pageNumber;
    section.reset();
  }
  requestUpdate();
}

void EpubReaderActivity::openReaderMenu() {
  const int currentPage = section ? section->currentPage + 1 : 0;
  const int totalPages = section ? section->pageCount : 0;
  float bookProgress = 0.0f;
  if (epub->getBookSize() > 0 && section && section->pageCount > 0) {
    const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(section->pageCount);
    bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f;
  }
  const int bookProgressPercent = clampPercent(static_cast<int>(bookProgress + 0.5f));

  uint32_t timeLeftChapter = 0;
  const uint32_t timeLeftBook = computeBookTimeLeftSeconds();
  if (SETTINGS.readingSpeedSecondsPerPage > 0 && section) {
    const int pagesLeftChapter = totalPages - currentPage;
    if (pagesLeftChapter > 0) {
      timeLeftChapter = static_cast<uint32_t>(pagesLeftChapter) * SETTINGS.readingSpeedSecondsPerPage;
    }
  }

  // Which backend a Push/Pull would actually reach for this book. Resolved with
  // the same predicate the SYNC handler branches on (BookFusion
  // sidecar + token, else KOReader credentials) so the menu can never offer a
  // sync row that the handler would silently drop on the floor.
  const auto syncProvider = ProgressAutoSync::providerFor(epub->getPath()).provider;

  auto menuActivity = std::make_unique<EpubReaderMenuActivity>(
      renderer, mappedInput, epub->getTitle(), currentPage, totalPages, bookProgressPercent, SETTINGS.orientation,
      currentPageHasFootnotes, syncProvider, timeLeftChapter, timeLeftBook, publisherPageCount > 0);
  // Chapter under the book title: the same TOC lookup the status bar makes.
  // One short string, owned by the menu and freed with it.
  if (const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex); tocIndex != -1) {
    menuActivity->setChapterTitle(epub->getTocItem(tocIndex).title);
  }
  // This book's last sync, for the menu's "Last sync" line: one small sidecar
  // read, only when the line is shown and the book has a backend.
  if ((SETTINGS.readerMenuInfo & CrossPointSettings::READER_MENU_INFO_LAST_SYNC) &&
      syncProvider != ProgressAutoSync::Provider::None) {
    uint32_t lastSync = 0;
    if (syncProvider == ProgressAutoSync::Provider::BookFusion) {
      char iso[40];
      if (!BookFusionBookIdStore::loadLastSyncAt(epub->getPath().c_str(), iso, sizeof(iso)) ||
          !TimeUtils::parseIsoUtc(iso, lastSync)) {
        lastSync = 0;
      }
    } else {
      int64_t ts = 0;
      if (KOReaderSyncStateStore::loadLastSyncTimestamp(epub->getPath().c_str(), ts) && ts > 0 && ts < UINT32_MAX) {
        lastSync = static_cast<uint32_t>(ts);
      }
    }
    menuActivity->setLastSync(lastSync);
  } else if (syncProvider == ProgressAutoSync::Provider::None && BF_TOKEN_STORE.hasToken()) {
    // A BookFusion account, but this book did not come from it.
    menuActivity->setSyncUnavailable(StrId::STR_SYNC_NOT_LINKED_LINE);
  }
  startActivityForResult(std::move(menuActivity), [this](const ActivityResult& result) {
    const auto& menu = std::get<MenuResult>(result.data);
    applyOrientation(menu.orientation);
    toggleAutoPageTurn(menu.pageTurnOption);
    // The speed picked here is the one the slide switch restarts at. Only the
    // menu records it: the Auto Page Turn action always starts at Auto/60s.
    if (automaticPageTurnActive && menu.pageTurnOption != 0 && SETTINGS.autoPageTurnLast != menu.pageTurnOption) {
      SETTINGS.autoPageTurnLast = menu.pageTurnOption;
      SETTINGS.saveToFile();
    }
    if (menu.buttonHints != SETTINGS.showButtonHints) {
      SETTINGS.showButtonHints = menu.buttonHints;
      SETTINGS.saveToFile();
      reflowCurrentChapter();  // hint reservation changed — repaginate
    }
    // Autosync mode cycles in the menu and applies here on exit. It's a
    // pure setting change — no cache invalidation or reflow needed.
    if (menu.autosyncMode != SETTINGS.autosyncMode) {
      SETTINGS.autosyncMode = menu.autosyncMode;
      SETTINGS.saveToFile();
    }
    // Frontlight was already driven live while cycling; persist the final
    // levels once here so the menu doesn't hit SPIFFS on every step.
    if (menu.frontlightBrightness != SETTINGS.frontlightBrightness ||
        menu.frontlightWarmth != SETTINGS.frontlightWarmth) {
      SETTINGS.frontlightBrightness = menu.frontlightBrightness;
      SETTINGS.frontlightWarmth = menu.frontlightWarmth;
      SETTINGS.saveToFile();
    }
    if (!result.isCancelled) {
      onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
    }
  });
}

bool EpubReaderActivity::executeReaderAction(CrossPointSettings::READER_ACTION action) {
  using A = CrossPointSettings;
  // Anything but a page turn moves the reader somewhere else (a menu, a chapter skip, a
  // sync): turns still queued from the page before must not land on what comes next.
  if (action != A::READER_ACTION_PAGE_FORWARD && action != A::READER_ACTION_PAGE_BACK &&
      action != A::READER_ACTION_NONE) {
    clearQueuedPageTurns();
  }
  switch (action) {
    case A::READER_ACTION_NONE:
      return false;

    case A::READER_ACTION_TOGGLE_BLUETOOTH:
      toggleBluetoothFromReader();
      return true;

    case A::READER_ACTION_PAGE_FORWARD:
      if (currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount()) {
        onGoHome();
        return true;
      }
      if (!section) {
        requestUpdate();
        return false;
      }
      requestPageTurn(true);
      return false;

    case A::READER_ACTION_PAGE_BACK:
      if (currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount()) {
        RenderLock lock(*this);
        currentSpineIndex = epub->getSpineItemsCount() - 1;
        nextPageNumber = 0;
        pendingPageJump = std::numeric_limits<uint16_t>::max();
        section.reset();
        requestUpdate();
        return false;
      }
      if (!section) {
        requestUpdate();
        return false;
      }
      requestPageTurn(false);
      return false;

    case A::READER_ACTION_SKIP_CHAPTER_FORWARD: {
      if (currentSpineIndex >= epub->getSpineItemsCount()) {
        onGoHome();
        return true;
      }
      lastPageTurnTime = millis();
      RenderLock lock(*this);
      nextPageNumber = 0;
      currentSpineIndex++;
      section.reset();
      requestUpdate();
      return false;
    }

    case A::READER_ACTION_SKIP_CHAPTER_BACK: {
      if (currentSpineIndex > 0) {
        lastPageTurnTime = millis();
        RenderLock lock(*this);
        nextPageNumber = 0;
        currentSpineIndex--;
        section.reset();
        requestUpdate();
      }
      return false;
    }

    case A::READER_ACTION_OPEN_MENU:
      openReaderMenu();
      return false;

    case A::READER_ACTION_GO_HOME:
      onGoHome();
      return true;

    case A::READER_ACTION_FILE_BROWSER:
      activityManager.goToFileBrowser(epub ? epub->getPath() : "");
      return true;

    case A::READER_ACTION_SYNC:
      performLongPressSync();
      return false;

    case A::READER_ACTION_BOOKMARK: {
      const auto result = addBookmark();
      if (result != BookmarkToggleResult::None) {
        bookmarkMessageWasRemoval = (result == BookmarkToggleResult::Removed);
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
      }
      return false;
    }

    case A::READER_ACTION_CREATE_CLIPPING:
      startClipSelection();
      return false;

    case A::READER_ACTION_DELETE_PAGE_CLIPPINGS:
      deletePageClippings();
      return false;

    case A::READER_ACTION_VIEW_IMAGES:
      return openImageViewer(0);

    // Menu rows reached straight from the page. Same screens and result
    // handling as the menu. A long press that runs one is still held: the
    // bookmark and clipping lists already swallow a stale Confirm release, and
    // the percent and Font & Layout screens arm a HeldButtonGuard.
    case A::READER_ACTION_BOOKMARK_LIST:
      onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::BOOKMARKS);
      return true;
    case A::READER_ACTION_CLIPPING_LIST:
      onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::VIEW_CLIPPINGS);
      return true;
    case A::READER_ACTION_GO_TO_PERCENT:
      onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT);
      return true;
    case A::READER_ACTION_FONT_LAYOUT:
      onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::FONT_LAYOUT);
      return true;

    case A::READER_ACTION_FORCE_REFRESH: {
      RenderLock lock;
      renderer.displayBuffer(HalDisplay::FULL_REFRESH);
      return false;
    }

    case A::READER_ACTION_DARK_MODE:
      SETTINGS.darkMode = !SETTINGS.darkMode;
      SETTINGS.saveToFile();
      // Every pixel flips polarity; a differential fast refresh would ghost badly.
      pagesUntilFullRefresh = 1;
      requestUpdate();
      return false;

    case A::READER_ACTION_SCREENSHOT: {
      RenderLock lock(*this);
      pendingScreenshot = true;
      requestUpdate();
      return false;
    }

    case A::READER_ACTION_FOOTNOTES:
      openFootnoteSelect();
      return false;

    case A::READER_ACTION_AUTO_PAGE_TURN:
      if (automaticPageTurnActive) {
        toggleAutoPageTurn(0);
      } else if (SETTINGS.readingSpeedSecondsPerPage > 0) {
        toggleAutoPageTurn(1);
      } else {
        toggleAutoPageTurn(2);
      }
      requestUpdate();
      return false;

    case A::READER_ACTION_READING_STATS:
      // Open the stats detail view for *this* book directly (not the full stats
      // overview), pushed on top of the reader via startActivityForResult so
      // Back returns to the book rather than Home — matching how every other
      // reader sub-activity (menu, bookmarks, footnotes, sync) is launched.
      startActivityForResult(
          std::make_unique<ReadingStatsDetailActivity>(renderer, mappedInput, epub->getPath(),
                                                       ReadingStatsDetailContext{.allowOpenBook = false}),
          [this](const ActivityResult&) { requestUpdate(); });
      return false;

    case A::READER_ACTION_BIONIC_READING:
      SETTINGS.bionicReading = !SETTINGS.bionicReading;
      // A book that sets Bionic Reading itself keeps the toggle to itself.
      if (!BookSettings::saveIfOverridden(&CrossPointSettings::bionicReading)) {
        SETTINGS.saveToFile();
      }
      reflowCurrentChapter();  // bionic affects layout — repaginate
      requestUpdate();
      return false;

    case A::READER_ACTION_BUTTON_HINTS:
      // Cycle Off -> Short-press -> Long-press -> Off.
      SETTINGS.showButtonHints = (SETTINGS.showButtonHints + 1) % CrossPointSettings::BUTTON_HINTS_MODE_COUNT;
      SETTINGS.saveToFile();
      reflowCurrentChapter();  // hint bar reserves space — repaginate
      requestUpdate();
      return false;

    case A::READER_ACTION_ROTATE_SCREEN:
      // Cycle Portrait -> Landscape CW -> Inverted -> Landscape CCW -> ...
      applyOrientation((SETTINGS.orientation + 1) % CrossPointSettings::ORIENTATION_COUNT);
      requestUpdate();
      return false;

    case A::READER_ACTION_ROTATE_180:
      applyOrientation(ReaderUtils::flippedOrientation(SETTINGS.orientation));
      requestUpdate();
      return false;

    case A::READER_ACTION_TOGGLE_PAGE_TURN_GESTURES:
      if (CrossPointSettings::isUnavailableReaderAction(action)) return false;
      // Brief popup on the transient-message slot, so the pause is never silent.
      dictionaryMessage = ReaderUtils::togglePageTurnGestures() ? StrId::STR_PAGE_TURN_GESTURES_PAUSED
                                                                : StrId::STR_PAGE_TURN_GESTURES_RESUMED;
      showDictionaryMessage = true;
      dictionaryMessageTime = millis();
      requestUpdate();
      return false;

    case A::READER_ACTION_DICTIONARY:
      openDictionaryLookup();
      return false;

    case A::READER_ACTION_SELECT_CHAPTER:
      // Same list and result handling as the menu row. A long press that runs
      // this is still held: the list's HeldButtonGuard eats its release.
      onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER);
      return true;

    case A::READER_ACTION_LIGHT_PANEL:
#if FREEINK_CAP_FRONTLIGHT
      if (CrossPointSettings::isUnavailableReaderAction(action)) return false;
      // Its Rotate and Bluetooth tiles hand the action back to run here.
      startActivityForResult(std::make_unique<FrontlightPanelActivity>(renderer, mappedInput, /*readerActions=*/true,
                                                                       panelAnchorForSwipe(dispatchingSwipe)),
                             [this](const ActivityResult& result) {
                               if (const auto* picked = std::get_if<ReaderActionResult>(&result.data)) {
                                 executeReaderAction(static_cast<CrossPointSettings::READER_ACTION>(picked->action));
                               }
                               requestUpdate();
                             });
#endif
      return false;

    case A::READER_ACTION_TOGGLE_FRONTLIGHT:
      // No repaint: the page is unchanged, only the light behind it.
      return FrontlightToggle::toggle();

    case A::READER_ACTION_HIDE_STATUS_BAR:
      // No reflow: pagination keeps reserving the bar's strip and the page is
      // merely re-centred at draw time (see computeOrientedMargins), so the
      // section cache and line breaks are untouched.
      SETTINGS.statusBarHidden = !SETTINGS.statusBarHidden;
      SETTINGS.saveToFile();
      // The whole text block shifts vertically; a differential fast refresh
      // would ghost the old position.
      pagesUntilFullRefresh = 1;
      requestUpdate();
      return false;

    default:
      return false;
  }
}

void EpubReaderActivity::performLongPressSync() {
  {
    // The WiFi + TLS bring-up below is where a wedge (loop WDT reboot) would
    // skip onExit(); land the debounced position first.
    RenderLock lock(*this);
    flushProgress();
  }
  const std::string epubPath = epub ? epub->getPath() : std::string();
  const uint32_t bookId = epubPath.empty() ? 0 : BookFusionBookIdStore::loadBookId(epubPath.c_str());

  if (bookId != 0 && BF_TOKEN_STORE.hasToken()) {
    // Keep existing quick-sync behavior for BookFusion-linked books.
    connectWifiForSyncWithPopup([this]() { performBookFusionSync(); });
    return;
  }

  if (KOREADER_STORE.hasCredentials()) {
    // Run KOReader quick sync inline so long-press remains a one-gesture action
    // (same UX pattern as BookFusion quick sync).
    connectWifiForSyncWithPopup([this]() { performKOReaderQuickSync(); }, tr(STR_KOREADER_SYNC));
    return;
  }

  // No sync provider configured for this book/account state: preserve legacy
  // long-press behavior by doing a full refresh.
  RenderLock lock;
  renderer.displayBuffer(HalDisplay::FULL_REFRESH);
}

CrossPointPosition EpubReaderActivity::koSyncLocalPosition(const int currentPage, const int totalPages) const {
  CrossPointPosition pos = {currentSpineIndex, currentPage, totalPages};
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    // The paragraph LUT is keyed one page back: a page usually opens mid-paragraph.
    const uint16_t paragraphPage =
        currentPage > 0 ? static_cast<uint16_t>(currentPage - 1) : static_cast<uint16_t>(currentPage);
    if (const auto pIdx = section->getParagraphIndexForPage(paragraphPage)) {
      pos.paragraphIndex = *pIdx;
      pos.hasParagraphIndex = true;
    }
    if (const auto offset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(currentPage))) {
      pos.visibleTextOffset = *offset;
      pos.hasVisibleTextOffset = true;
    }
  }
  return pos;
}

void EpubReaderActivity::performKOReaderQuickSync() {
  if (!epub || !KOREADER_STORE.hasCredentials()) {
    LOG_DBG("KRS", "KOReader quick sync unavailable, performing refresh instead");
    RenderLock lock;
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    return;
  }

  const std::string epubPath = epub->getPath();
  std::string documentHash;
  if (KOREADER_STORE.getMatchMethod() == DocumentMatchMethod::FILENAME) {
    documentHash = KOReaderDocumentId::calculateFromFilename(epubPath);
  } else {
    documentHash = KOReaderDocumentId::calculate(epubPath);
  }
  if (documentHash.empty()) {
    LOG_DBG("KRS", "Failed to compute KOReader document hash, performing refresh instead");
    RenderLock lock;
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    return;
  }

  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;
  const CrossPointPosition localPos = koSyncLocalPosition(currentPage, totalPages);
  const KOReaderPosition localKoPos = ProgressMapper::toKOReader(epub, localPos);

  // Local position (with paragraph precision) is captured; free the chapter
  // layout before the TLS session starts — see performBookFusionSync.
  {
    RenderLock lock(*this);
    if (section) {
      nextPageNumber = section->currentPage;
      cachedChapterTotalPageCount = section->pageCount;
      section.reset();
    }
  }

  int64_t lastSyncTimestamp = 0;
  const bool hasLastSyncTimestamp = KOReaderSyncStateStore::loadLastSyncTimestamp(epubPath.c_str(), lastSyncTimestamp);
  KOReaderStoredPosition lastSyncedPosition;
  const bool hasLastSyncedPosition =
      KOReaderSyncStateStore::loadLastSyncedPosition(epubPath.c_str(), lastSyncedPosition);

  // connectWifiForSyncWithPopup already made this boot's NTP attempt (under its
  // "Checking the time..." popup); a second one here only repeated the wait.
  const bool internetTimeSynced = TimeUtils::isClockValid();

  {
    RenderLock lock(*this);
    showSyncPopup(tr(STR_KOREADER_SYNC), tr(STR_FETCH_PROGRESS));
  }

  KOReaderProgress remoteProgress;
  const auto downloadResult = KOReaderSyncClient::getProgress(documentHash, remoteProgress);

  bool shouldUploadProgress = true;
  bool appliedRemoteProgress = false;
  bool alreadyUpToDate = false;
  if (downloadResult == KOReaderSyncClient::OK) {
    const bool canCompareTimestamp = hasLastSyncTimestamp && remoteProgress.timestamp > 0;
    const bool canCompareSyncState = canCompareTimestamp && hasLastSyncedPosition;
    const bool remoteIsNewer = canCompareTimestamp && remoteProgress.timestamp > lastSyncTimestamp;
    const bool remoteIsFurtherAhead = remoteProgress.percentage > localKoPos.percentage + 0.01f;
    const bool localIsFurtherAhead = localKoPos.percentage > remoteProgress.percentage + 0.01f;
    const bool localChangedSinceLastSync =
        hasLastSyncedPosition &&
        !sameKOReaderPosition(lastSyncedPosition, localKoPos, currentSpineIndex, currentPage, totalPages);

    if (canCompareSyncState) {
      LOG_DBG("KRS", "Last sync ts=%lld; remote ts=%lld; local changed=%d; localAhead=%d",
              static_cast<long long>(lastSyncTimestamp), static_cast<long long>(remoteProgress.timestamp),
              localChangedSinceLastSync ? 1 : 0, localIsFurtherAhead ? 1 : 0);
    } else if (canCompareTimestamp) {
      LOG_DBG("KRS", "Have sync timestamp but no stored sync position; falling back to furthest-ahead rule");
    } else {
      LOG_DBG("KRS", "No comparable sync timestamp; falling back to furthest-ahead rule");
    }

    const bool shouldApplyRemote =
        !localIsFurtherAhead && ((canCompareSyncState && remoteIsNewer && !localChangedSinceLastSync) ||
                                 (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync &&
                                  !internetTimeSynced && remoteIsFurtherAhead) ||
                                 (!canCompareSyncState && remoteIsFurtherAhead));

    if (shouldApplyRemote) {
      KOReaderPosition remoteKoPos = {remoteProgress.progress, remoteProgress.percentage};
      CrossPointPosition remotePos =
          ProgressMapper::toCrossPoint(epub, remoteKoPos, currentSpineIndex, std::max(1, totalPages));
      ProgressMapper::refinePageFromLayout(epub, renderer, remotePos);

      {
        RenderLock lock(*this);
        char msg[72];
        snprintf(msg, sizeof(msg), "Applying remote progress (%.0f%%)...", remoteProgress.percentage * 100.0f);
        showSyncPopup(tr(STR_KOREADER_SYNC), msg);
      }

      currentSpineIndex = remotePos.spineIndex;
      nextPageNumber = std::max(0, remotePos.pageNumber);
      cachedChapterTotalPageCount = 0;
      pendingPageJump.reset();
      section.reset();
      shouldUploadProgress = false;
      appliedRemoteProgress = true;
      if (remoteProgress.timestamp > 0) {
        KOReaderSyncStateStore::saveLastSyncTimestamp(epubPath.c_str(), remoteProgress.timestamp);
      } else if (internetTimeSynced) {
        int64_t localTs = 0;
        if (localEpochSeconds(localTs)) {
          KOReaderSyncStateStore::saveLastSyncTimestamp(epubPath.c_str(), localTs);
        }
      }
      KOReaderStoredPosition stored;
      stored.percentage = remoteProgress.percentage;
      stored.spineIndex = remotePos.spineIndex;
      stored.pageNumber = remotePos.pageNumber;
      stored.totalPages = 0;
      KOReaderSyncStateStore::saveLastSyncedPosition(epubPath.c_str(), stored);
    } else if (canCompareSyncState && !remoteIsNewer && !localChangedSinceLastSync) {
      shouldUploadProgress = false;
      alreadyUpToDate = true;
    } else if (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync && internetTimeSynced) {
      LOG_DBG("KRS", "Local position changed; uploading local progress with synced device time");
    } else if (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync) {
      LOG_DBG("KRS", "Local and remote changed without internet time; using furthest-ahead fallback");
    } else if (localIsFurtherAhead && remoteIsNewer) {
      LOG_DBG("KRS", "Remote timestamp is newer but remote position is behind local; uploading local");
    }
  } else if (downloadResult == KOReaderSyncClient::NOT_FOUND) {
    LOG_DBG("KRS", "No remote KOReader progress found, uploading local position");
  } else {
    LOG_DBG("KRS", "Failed to fetch KOReader progress: %s", KOReaderSyncClient::errorString(downloadResult));
  }

  KOReaderSyncClient::Error uploadResult = KOReaderSyncClient::OK;
  if (shouldUploadProgress) {
    {
      RenderLock lock(*this);
      showSyncPopup(tr(STR_KOREADER_SYNC), tr(STR_UPLOAD_PROGRESS));
    }

    KOReaderProgress uploadProgress;
    uploadProgress.document = documentHash;
    uploadProgress.progress = localKoPos.xpath;
    uploadProgress.percentage = localKoPos.percentage;
    uploadProgress.progressIsGuess = !localKoPos.structural;
    uploadProgress.position = ProgressMapper::toRichPosition(localPos, localKoPos);
    uploadProgress.metadata = KOReaderMetadata::fromBook(*epub);
    uploadResult = KOReaderSyncClient::updateProgress(uploadProgress);
    if (uploadResult == KOReaderSyncClient::OK) {
      if (internetTimeSynced) {
        int64_t localTs = 0;
        if (localEpochSeconds(localTs)) {
          KOReaderSyncStateStore::saveLastSyncTimestamp(epubPath.c_str(), localTs);
        }
      }
      KOReaderStoredPosition stored;
      stored.percentage = localKoPos.percentage;
      stored.spineIndex = currentSpineIndex;
      stored.pageNumber = currentPage;
      stored.totalPages = totalPages;
      KOReaderSyncStateStore::saveLastSyncedPosition(epubPath.c_str(), stored);
    }
  }

  {
    RenderLock lock(*this);
    if (appliedRemoteProgress) {
      showSyncPopup(tr(STR_KOREADER_SYNC), "Pulled remote progress to device");
    } else if (alreadyUpToDate) {
      showSyncPopup(tr(STR_KOREADER_SYNC), "Progress already up to date.");
    } else if (uploadResult == KOReaderSyncClient::OK) {
      showSyncPopup(tr(STR_KOREADER_SYNC), "Pushed local progress to server");
    } else {
      char errorMsg[96];
      snprintf(errorMsg, sizeof(errorMsg), "%s:\n%s", tr(STR_SYNC_FAILED_MSG),
               KOReaderSyncClient::errorString(uploadResult));
      showSyncPopup(tr(STR_KOREADER_SYNC), errorMsg);
    }
  }

  vTaskDelay(1200 / portTICK_PERIOD_MS);

  BookFusionSyncClient::closeConnection();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  delay(100);
  // Start the BLE re-init settle clock: the WiFi->BT controller handoff freezes
  // this chip if it happens too soon. Auto-restore honours BLE_WIFI_SETTLE_MS.
  BluetoothHIDManager::getInstance().noteWifiActivity();

  pagesUntilFullRefresh = 1;
  requestUpdateAndWait();
}

void EpubReaderActivity::showSyncPopup(const char* title, const char* message) {
  UITheme::drawSyncProgressPopup(renderer, title, message, SETTINGS.darkMode != 0);
  renderer.displayBuffer();
}

void EpubReaderActivity::connectWifiForSyncWithPopup(std::function<void()> onSuccess, const char* syncTitle) {
  const char* title = (syncTitle && syncTitle[0] != '\0') ? syncTitle : "BookFusion Sync";
  // Show connecting popup
  {
    RenderLock lock(*this);
    showSyncPopup(title, "Connecting to WiFi...");
  }

  // Load WiFi credentials
  WIFI_STORE.loadFromFile();

  // Try to auto-connect to the last known network
  const std::string lastSsid = WIFI_STORE.getLastConnectedSsid();
  if (lastSsid.empty()) {
    // No saved networks, show error popup
    {
      RenderLock lock(*this);
      showSyncPopup(title, "No WiFi networks configured.\nPlease set up WiFi in Settings first.");
    }
    vTaskDelay(2000 / portTICK_PERIOD_MS);
    return;
  }

  const auto* cred = WIFI_STORE.findCredential(lastSsid);
  if (!cred) {
    // Network found but no credentials
    {
      RenderLock lock(*this);
      showSyncPopup(title, "WiFi credentials not found.\nPlease reconnect in Settings.");
    }
    vTaskDelay(2000 / portTICK_PERIOD_MS);
    return;
  }

  // Attempt connection
  LOG_DBG("BFS", "Attempting to connect to WiFi: %s", lastSsid.c_str());

  // BLE and WiFi share the radio; hand it to WiFi cleanly for the sync. The
  // user re-enables Bluetooth afterwards (reader menu / bound button); an
  // automatic restore was tried and froze the device — BT controller init
  // right after a WiFi session is unreliable on this chip.
  auto& btMgrSync = BluetoothHIDManager::getInstance();
  if (btMgrSync.isEnabled()) {
    LOG_INF("BT", "Disabling Bluetooth for WiFi sync");
    btMgrSync.disable();
  }
  // Give the TLS handshake as much headroom as we can. wolfSSL needs far less
  // than the old mbedTLS (~45-50KB), but dropping the cached font glyphs is
  // cheap insurance; they re-warm on the next page render.
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }

  HardcoverSync::preempt();
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);

  if (cred->password.empty()) {
    WiFi.begin(cred->ssid.c_str());
  } else {
    WiFi.begin(cred->ssid.c_str(), cred->password.c_str());
  }

  // Wait for connection with timeout
  int attempts = 0;
  const int maxAttempts = 100;  // 10 seconds

  while (WiFi.status() != WL_CONNECTED && attempts < maxAttempts) {
    vTaskDelay(100 / portTICK_PERIOD_MS);
    attempts++;

    // Update popup every second
    if (attempts % 10 == 0) {
      RenderLock lock(*this);
      char statusMsg[64];
      snprintf(statusMsg, sizeof(statusMsg), "Connecting to WiFi...\n(%d/%d)", attempts / 10, maxAttempts / 10);
      showSyncPopup(title, statusMsg);
    }
  }

  if (WiFi.status() == WL_CONNECTED) {
    LOG_DBG("BFS", "WiFi connected successfully");

    // Catch the NTP sync at the earliest possible moment after the connect, so
    // quick-syncs that fail mid-flow still leave us with a fresh wall-clock for
    // the rest of the boot. This is the ONE blocking attempt of the flow (up to
    // ~9 s on a network that drops NTP); the sync bodies only read the clock.
    // A no-op once the clock is valid this boot, so the popup is usually gone
    // before the panel finishes drawing it.
    {
      RenderLock lock(*this);
      showSyncPopup(title, tr(STR_BF_CHECKING_TIME));
    }
    WifiTimeSync::attemptIfStale();

    // Proceed with sync
    onSuccess();

    // The sync bodies drop the radio on their normal exit. Their early exits
    // (nothing to send, reload failure) used to return with WiFi still up and
    // draining the battery until the next sleep; make the teardown unconditional.
    if (WiFi.getMode() != WIFI_OFF) {
      LOG_DBG("BFS", "Sync returned with WiFi up; tearing it down");
      BookFusionSyncClient::closeConnection();
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      delay(100);
      BluetoothHIDManager::getInstance().noteWifiActivity();
    }
  } else {
    LOG_DBG("BFS", "WiFi connection failed");

    // Show failure popup
    {
      RenderLock lock(*this);
      showSyncPopup(title, "WiFi connection failed.\nPlease check your settings.");
    }
    vTaskDelay(2000 / portTICK_PERIOD_MS);
  }
}

namespace {
constexpr int BF_QUICK_SYNC_STEPS = 4;

// "Step 2 of 5\n<text>" for the Quick Sync popup.
void formatSyncStep(char* out, const size_t size, const int step, const char* text) {
  char label[32];
  snprintf(label, sizeof(label), tr(STR_SYNC_STEP_FORMAT), step, BF_QUICK_SYNC_STEPS);
  snprintf(out, size, "%s\n%s", label, text);
}
}  // namespace

void EpubReaderActivity::performBookFusionSync() {
  // Check if this is a BookFusion book
  // The book in hand, not APP_STATE.openEpubPath: that is only written once a
  // page has rendered, and is cleared while another open is in flight.
  const std::string epubPath = epub ? epub->getPath() : APP_STATE.openEpubPath;
  uint32_t bookId = BookFusionBookIdStore::loadBookId(epubPath.c_str());

  if (bookId == 0) {
    // Not a BookFusion book, fall back to refresh
    LOG_DBG("BFS", "Not a BookFusion book, performing refresh instead");
    RenderLock lock;
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    return;
  }

  // Check if we have a BookFusion token
  if (!BF_TOKEN_STORE.hasToken()) {
    // No token, fall back to refresh
    LOG_DBG("BFS", "No BookFusion token, performing refresh instead");
    RenderLock lock;
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    return;
  }

  // Perform bi-directional sync
  LOG_DBG("BFS", "Starting BookFusion sync for book %u", bookId);

  // connectWifiForSyncWithPopup already made this boot's NTP attempt (under its
  // "Checking the time..." popup); a second one here only repeated the wait.
  const bool internetTimeSynced = TimeUtils::isClockValid();
  // Hardcover reads the stats record, so bring it up to this page first.
  recordStatsProgress();

  // Get current local position. section->currentPage is zero-based, which is
  // the coordinate system used by the reader and the sync mappers.
  const int currentPage = section ? section->currentPage : nextPageNumber;
  const int totalPages = section ? section->pageCount : cachedChapterTotalPageCount;

  BookFusionBookmarkPush bookmarkPush;
  int pendingBookmarks = 0;

  // Convert local position to BookFusion format
  BookFusionPosition localBfPos;
  if (!makeBookFusionPosition(epub, currentSpineIndex, currentPage, totalPages, localBfPos)) {
    LOG_ERR("BFS", "Could not build local BookFusion position (spine %d of %d)", currentSpineIndex,
            epub ? epub->getSpineItemsCount() : -1);
    {
      RenderLock lock(*this);
      showSyncPopup(tr(STR_BF_SYNC), tr(STR_SYNC_FAILED_MSG));
    }
    vTaskDelay(1500 / portTICK_PERIOD_MS);
    pagesUntilFullRefresh = 1;
    requestUpdate();
    return;  // connectWifiForSyncWithPopup drops the radio
  }
  // Local position is captured; free the chapter layout AND the book metadata
  // before the TLS session starts. Under the old mbedTLS transport the
  // handshake spike (2x16KB contiguous record buffers + X509/RSA work) was
  // measured to need everything we could free (MinFree hit 184 bytes with only
  // the section released). wolfSSL's X25519 handshake is far leaner, but this
  // release stays until the new headroom is measured on-device with BLE up.
  // The section reloads from its cache file, and the epub is reloaded right
  // after the first request (the connection is reused afterwards, so later
  // requests have no handshake spike).
  {
    RenderLock lock(*this);
    // Anchor any new clippings for the highlight push while the book is still
    // loaded and before TLS starts. The popups below draw over whatever is in
    // the framebuffer, so wipe the inflate scratch it held; the page is
    // repainted in full when the sync ends.
    if (SETTINGS.bookfusionSyncHighlights && resolveBookFusionHighlightOffsets(renderer, epub)) {
      renderer.clearScreen(SETTINGS.darkMode ? 0x00 : 0xFF);  // the page's background, in dark mode too
    }
    // Bookmarks likewise: read the file and map positions while the book is loaded.
    pendingBookmarks = bookmarkPush.prepare(epub);
    if (section) {
      nextPageNumber = section->currentPage;
      cachedChapterTotalPageCount = section->pageCount;
      section.reset();
    }
    epub.reset();
  }

  char lastSyncAt[40] = {};
  const bool hasLastSyncAt = BookFusionBookIdStore::loadLastSyncAt(epubPath.c_str(), lastSyncAt, sizeof(lastSyncAt));
  BookFusionStoredPosition lastSyncedPosition;
  const bool hasLastSyncedPosition =
      BookFusionBookIdStore::loadLastSyncedPosition(epubPath.c_str(), lastSyncedPosition);

  {
    RenderLock lock(*this);
    char msg[96];
    formatSyncStep(msg, sizeof(msg), 1, tr(STR_BF_DOWNLOADING_PROGRESS));
    showSyncPopup(tr(STR_BF_SYNC), msg);
  }

  // First, try to fetch remote progress from BookFusion
  BookFusionPosition remoteBfPos;
  auto downloadResult = BookFusionSyncClient::getProgress(bookId, remoteBfPos);

  // Reload the book metadata released above — the handshake is behind us and
  // the rest of this flow (position resolution, rendering) needs it.
  {
    RenderLock lock(*this);
    epub = std::make_shared<Epub>(epubPath, "/.crosspoint");
    // Framebuffer-leased inflate dictionary: this reload runs right after a WiFi/TLS
    // session, when the heap is at its most fragmented (see ReaderActivity::loadEpub).
    InflateScratchLease scratch(renderer.getFrameBuffer(), renderer.getBufferSize());
    if (!epub->load(true, SETTINGS.embeddedStyle == 0)) {
      LOG_ERR("BFS", "Failed to reload epub after sync request");
      onGoHome();
      return;
    }
  }

  bool shouldUploadProgress = true;
  bool appliedRemoteProgress = false;
  bool alreadyUpToDate = false;
  bool skippedUploadForReread = false;
  if (downloadResult == BookFusionSyncClient::OK) {
    LOG_DBG("BFS", "Remote progress: %.2f%%, Local progress: %.2f%%", remoteBfPos.percentage, localBfPos.percentage);

    const bool canCompareUpdatedAt = hasLastSyncAt && remoteBfPos.updatedAt[0] != '\0';
    const bool canCompareSyncState = canCompareUpdatedAt && hasLastSyncedPosition;
    const bool remoteIsNewer = canCompareUpdatedAt && strcmp(remoteBfPos.updatedAt, lastSyncAt) > 0;
    const bool remoteIsFurtherAhead = remoteBfPos.percentage > localBfPos.percentage + 1.0f;
    // Symmetric guard so a remote write that left the position behind local
    // (e.g. another device briefly opened the book and re-synced without
    // advancing) doesn't drag us backward just because its updated_at is later.
    const bool localIsFurtherAhead = localBfPos.percentage > remoteBfPos.percentage + 1.0f;
    const bool localChangedSinceLastSync =
        hasLastSyncedPosition && !sameBookFusionPosition(lastSyncedPosition, localBfPos, currentPage, totalPages);
    // True when the user deliberately navigated backward on this device since
    // the last sync — e.g. returning to the start of a chapter to re-read.
    // We preserve local and leave the server unchanged so the other device's
    // further-ahead position remains as a bookmark for when the re-read ends.
    const bool localWentBackIntentionally =
        hasLastSyncedPosition && lastSyncedPosition.percentage > localBfPos.percentage + 1.0f;

    if (canCompareSyncState) {
      LOG_DBG("BFS", "Last synced at %s; remote updated_at=%s; local changed=%d; localAhead=%d; wentBack=%d",
              lastSyncAt, remoteBfPos.updatedAt, localChangedSinceLastSync ? 1 : 0, localIsFurtherAhead ? 1 : 0,
              localWentBackIntentionally ? 1 : 0);
    } else if (canCompareUpdatedAt) {
      LOG_DBG("BFS", "Have sync timestamp but no stored sync position; falling back to furthest-ahead rule");
    } else {
      LOG_DBG("BFS", "No comparable sync timestamp; falling back to furthest-ahead rule");
    }

    // Never drag local backward: if local is meaningfully ahead of remote, keep
    // local and upload. This overrides the "remote newer wins" rule because a
    // newer timestamp on a behind-position is most often a stale write from
    // another device that opened the book without advancing.
    // Also skip when the user intentionally went back (re-read): the NTP flag
    // was previously gating remote-apply here, but that incorrectly suppressed
    // it even when remote was further ahead.
    const bool shouldApplyRemote =
        !localIsFurtherAhead && !localWentBackIntentionally &&
        ((canCompareSyncState && remoteIsNewer && !localChangedSinceLastSync) ||
         (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync && remoteIsFurtherAhead) ||
         (!canCompareSyncState && remoteIsFurtherAhead));

    if (shouldApplyRemote) {
      if (canCompareSyncState && remoteIsNewer && !localChangedSinceLastSync) {
        LOG_DBG("BFS", "Remote progress is newer and local is unchanged, updating local position");
      } else if (canCompareSyncState) {
        LOG_DBG("BFS", "Remote is further ahead; applying remote position");
      } else {
        LOG_DBG("BFS", "Remote progress ahead, updating local position");
      }

      // Show direction-clear popup so the user can see we're pulling FROM
      // BookFusion (rather than the opposite).
      {
        RenderLock lock(*this);
        char text[72];
        snprintf(text, sizeof(text), tr(STR_BF_APPLYING_PROGRESS_FORMAT), remoteBfPos.percentage);
        char msg[112];
        formatSyncStep(msg, sizeof(msg), 2, text);
        showSyncPopup(tr(STR_BF_SYNC), msg);
      }

      int remoteSpineIndex = 0;
      float remoteSpineProgress = 0.0f;
      if (resolveBookFusionPosition(epub, remoteBfPos, remoteSpineIndex, remoteSpineProgress)) {
        currentSpineIndex = remoteSpineIndex;
        nextPageNumber = 0;
        cachedChapterTotalPageCount = 0;
        pendingPageJump.reset();
        pendingSpineProgress = remoteSpineProgress;
        pendingPercentJump = true;
        section.reset();
        shouldUploadProgress = false;
        appliedRemoteProgress = true;
        if (remoteBfPos.updatedAt[0] != '\0') {
          BookFusionBookIdStore::saveLastSyncAt(epubPath.c_str(), remoteBfPos.updatedAt);
        } else if (internetTimeSynced) {
          // Fall back to local NTP-synced clock so the next sync has a baseline
          // to compare against and won't drop into "furthest-ahead wins".
          char localTs[40];
          if (formatLocalSyncTimestamp(localTs, sizeof(localTs))) {
            BookFusionBookIdStore::saveLastSyncAt(epubPath.c_str(), localTs);
            LOG_DBG("BFS", "Recorded local sync timestamp %s (remote omitted updated_at)", localTs);
          }
        }
        BookFusionBookIdStore::saveLastSyncedPosition(epubPath.c_str(), storedPositionFromBookFusion(remoteBfPos));
        LOG_DBG("BFS", "Applied remote BookFusion position: chapter %d, intra %.2f%%", remoteSpineIndex,
                remoteSpineProgress * 100.0f);
      } else {
        LOG_DBG("BFS", "Remote BookFusion position could not be resolved, keeping local position");
      }
    } else if (canCompareSyncState && !remoteIsNewer && !localChangedSinceLastSync) {
      shouldUploadProgress = false;
      alreadyUpToDate = true;
      LOG_DBG("BFS", "BookFusion progress already up to date");
    } else if (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync && internetTimeSynced) {
      LOG_DBG("BFS", "Local changed; remote not further ahead; uploading local");
    } else if (canCompareSyncState && remoteIsNewer && localChangedSinceLastSync) {
      LOG_DBG("BFS", "Local and remote both changed; remote not further ahead; uploading local");
    } else if (localIsFurtherAhead && remoteIsNewer) {
      LOG_DBG("BFS", "Remote updated_at is newer but remote position is behind local; uploading local");
    }

    if (localWentBackIntentionally && !shouldApplyRemote && !alreadyUpToDate) {
      shouldUploadProgress = false;
      skippedUploadForReread = true;
      LOG_DBG("BFS",
              "Local went back %.1f%% since last sync; preserving re-read position locally, leaving server unchanged",
              lastSyncedPosition.percentage - localBfPos.percentage);
    }
  } else if (downloadResult == BookFusionSyncClient::NOT_FOUND) {
    LOG_DBG("BFS", "No remote progress found, will upload current position");
  } else {
    LOG_DBG("BFS", "Failed to fetch remote progress: %s", BookFusionSyncClient::errorString(downloadResult));
  }

  BookFusionSyncClient::Error uploadResult = BookFusionSyncClient::OK;
  if (shouldUploadProgress) {
    // Show direction-clear popup so the user can see we're pushing TO BookFusion.
    {
      RenderLock lock(*this);
      char text[72];
      snprintf(text, sizeof(text), tr(STR_BF_UPLOADING_PROGRESS_FORMAT), localBfPos.percentage);
      char msg[112];
      formatSyncStep(msg, sizeof(msg), 2, text);
      showSyncPopup(tr(STR_BF_SYNC), msg);
    }

    BookFusionPosition uploadedBfPos = localBfPos;
    uploadResult = BookFusionSyncClient::setProgress(bookId, localBfPos, &uploadedBfPos);
    if (uploadResult == BookFusionSyncClient::OK) {
      if (uploadedBfPos.updatedAt[0] != '\0') {
        BookFusionBookIdStore::saveLastSyncAt(epubPath.c_str(), uploadedBfPos.updatedAt, true);
      } else if (internetTimeSynced) {
        char localTs[40];
        if (formatLocalSyncTimestamp(localTs, sizeof(localTs))) {
          BookFusionBookIdStore::saveLastSyncAt(epubPath.c_str(), localTs, true);
          LOG_DBG("BFS", "Recorded local sync timestamp %s (upload omitted updated_at)", localTs);
        }
      }
      BookFusionStoredPosition stored = storedPositionFromBookFusion(uploadedBfPos);
      // Capture exact page coordinates so the next sync's
      // localChangedSinceLastSync check is integer-exact instead of falling
      // through to the float epsilon (which can hide a small advance).
      stored.pageNumber = currentPage;
      stored.totalPages = totalPages;
      BookFusionBookIdStore::saveLastSyncedPosition(epubPath.c_str(), stored);
    }
  }

  // Clippings not yet on BookFusion go up as highlights on the same
  // connection, then bookmarks. Skipped when the progress fetch couldn't reach
  // the server — every request would fail the same way.
  int highlightsPushed = 0;
  int bookmarksPushed = 0;
  if (downloadResult == BookFusionSyncClient::OK || downloadResult == BookFusionSyncClient::NOT_FOUND) {
    if (pendingBookmarks > 0) {
      RenderLock lock(*this);
      char text[56];
      if (pendingBookmarks == 1) {
        strlcpy(text, tr(STR_BF_SYNCING_BOOKMARK_ONE), sizeof(text));
      } else {
        snprintf(text, sizeof(text), tr(STR_BF_SYNCING_BOOKMARKS_FORMAT), pendingBookmarks);
      }
      char msg[96];
      formatSyncStep(msg, sizeof(msg), 3, text);
      showSyncPopup(tr(STR_BF_SYNC), msg);
    }
    bookmarksPushed = bookmarkPush.push(bookId);
    if (SETTINGS.bookfusionSyncHighlights) {
      highlightsPushed = pushBookFusionHighlights(
          epub, bookId,
          [](void* ctx, const int current, const int total) {
            auto* self = static_cast<EpubReaderActivity*>(ctx);
            RenderLock lock(*self);
            char text[56];
            snprintf(text, sizeof(text), tr(STR_BF_SYNCING_HIGHLIGHT_FORMAT), current, total);
            char msg[96];
            formatSyncStep(msg, sizeof(msg), 3, text);
            self->showSyncPopup(tr(STR_BF_SYNC), msg);
          },
          this);
    }
  }
  bookmarkPush.commit();

  // Quick sync is push-only for highlights: new clippings go up (above), but
  // highlights made elsewhere are NOT pulled here. The pull is a list request
  // plus a chapter-XHTML search per pulled highlight to anchor it, which made
  // the one-gesture sync noticeably long; the reader menu's Sync row
  // (BookFusionSyncActivity, "Highlights only" or Apply) is where the pull and
  // the deletion journal are processed.

  // Hardcover, when it is set up: same progress, its own server. The BookFusion
  // session is closed first so the two never hold TLS buffers at once.
  const int hardcoverState = hardcoverPushState(epub);
  int hardcoverResult = -1;  // pushOpenBookToHardcover()'s return; -1 = not attempted
  if (hardcoverState == 3) {
    {
      RenderLock lock(*this);
      char msg[96];
      formatSyncStep(msg, sizeof(msg), 4, tr(STR_HARDCOVER_UPDATING));
      showSyncPopup(tr(STR_BF_SYNC), msg);
    }
    BookFusionSyncClient::closeConnection();
    bool lentFramebuffer = false;
    {
      TlsFramebufferBorrow borrow(renderer);
      lentFramebuffer = borrow.active();
      hardcoverResult = pushOpenBookToHardcover(epub);
    }
    if (lentFramebuffer) {
      // wolfSSL used the framebuffer as heap; the popup below draws over
      // whatever is there, and the page is repainted in full when the sync ends.
      RenderLock lock(*this);
      renderer.clearScreen(SETTINGS.darkMode ? 0x00 : 0xFF);
    }
  }

  // Appended to every completion message below, a line per extra thing synced
  // (the popup breaks on '\n'). Heap: one short string for the popup's lifetime,
  // kept off the loop task's stack.
  std::string extraLines;
  extraLines.reserve(224);
  {
    const auto appendLine = [&](const char* text) {
      extraLines += '\n';
      extraLines += text;
    };
    char line[56];
    if (highlightsPushed == 1) {
      appendLine(tr(STR_BF_CLIPPING_PUSHED_ONE));
    } else if (highlightsPushed > 1) {
      snprintf(line, sizeof(line), tr(STR_BF_CLIPPINGS_PUSHED_FORMAT), highlightsPushed);
      appendLine(line);
    }
    if (bookmarksPushed == 1) {
      appendLine(tr(STR_BF_BOOKMARK_SYNCED_ONE));
    } else if (bookmarksPushed > 1) {
      snprintf(line, sizeof(line), tr(STR_BF_BOOKMARKS_SYNCED_FORMAT), bookmarksPushed);
      appendLine(line);
    }
    // Always said when Hardcover is set up, including when there was nothing to send.
    if (const char* hardcoverLine = hardcoverStatusText(hardcoverState, hardcoverResult)) {
      appendLine(hardcoverLine);
    }
  }

  // Show completion popup
  {
    RenderLock lock(*this);
    std::string msg;
    msg.reserve(96 + extraLines.size());
    char detail[64];
    if (appliedRemoteProgress) {
      snprintf(detail, sizeof(detail), tr(STR_BF_APPLIED_FORMAT), remoteBfPos.percentage);
      msg = std::string(tr(STR_BF_PULLED)) + '\n' + detail + extraLines;
    } else if (alreadyUpToDate) {
      msg = std::string(tr(STR_BF_UP_TO_DATE)) + extraLines;
    } else if (skippedUploadForReread) {
      msg = std::string(tr(STR_BF_REREAD_DETECTED)) + '\n' + tr(STR_BF_REREAD_KEPT) + extraLines;
    } else if (uploadResult == BookFusionSyncClient::OK) {
      LOG_DBG("BFS", "Progress uploaded successfully");
      snprintf(detail, sizeof(detail), tr(STR_BF_UPLOADED_FORMAT), localBfPos.percentage);
      msg = std::string(tr(STR_BF_PUSHED)) + '\n' + detail + extraLines;
    } else {
      LOG_DBG("BFS", "Upload failed: %s", BookFusionSyncClient::errorString(uploadResult));
      msg = std::string(tr(STR_SYNC_FAILED_MSG)) + '\n' + BookFusionSyncClient::errorString(uploadResult);
    }
    showSyncPopup(tr(STR_BF_SYNC), msg.c_str());
  }

  // Wait briefly to show the completion message, then redraw the page so
  // the user can continue reading.
  vTaskDelay(1500 / portTICK_PERIOD_MS);

  // Drop WiFi before redrawing. TLS/HTTP buffers and the LWIP control blocks
  // hold tens of KB of heap; if we leave them up the grayscale render's
  // storeBwBuffer() (six 8 KB chunks) can fail to find a contiguous block,
  // leaving the screen in a half-grayscale state — that's the post-sync
  // ghosting we saw in the field.
  BookFusionSyncClient::closeConnection();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  delay(100);
  // Start the BLE re-init settle clock: the WiFi->BT controller handoff freezes
  // this chip if it happens too soon. Auto-restore honours BLE_WIFI_SETTLE_MS.
  BluetoothHIDManager::getInstance().noteWifiActivity();

  // Force a full refresh on the next render to clear residue from the popup
  // sequence (4× fast refresh in the sync flow above) and any grayscale
  // half-frame.
  pagesUntilFullRefresh = 1;
  requestUpdateAndWait();
}

ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Epub;
  if (epub) {
    snprintf(info.title, sizeof(info.title), "%s", epub->getTitle().c_str());
    info.spineIndex = currentSpineIndex;
  }
  if (section) {
    info.currentPage = section->currentPage + 1;
    info.totalPages = section->pageCount;
    if (epub && epub->getBookSize() > 0 && section->pageCount > 0) {
      const float chapterProgress = static_cast<float>(section->currentPage) / static_cast<float>(section->pageCount);
      int pct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f + 0.5f);
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      info.progressPercent = pct;
      // Bottom of the page, rounded down, and 100 only on the last page of the
      // last chapter: rounding must not report a long book finished early.
      const bool lastPage =
          currentSpineIndex == epub->getSpineItemsCount() - 1 && section->currentPage + 1 >= section->pageCount;
      const float chapterEnd = static_cast<float>(section->currentPage + 1) / static_cast<float>(section->pageCount);
      const int endPct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f);
      info.endProgressPercent = lastPage ? 100 : std::clamp(endPct, 0, 99);
    }
  }
  return info;
}
