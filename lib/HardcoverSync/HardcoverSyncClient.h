#pragma once

#include <cstddef>
#include <cstdint>

/** A day's reading, replayed to Hardcover as a progress update dated that day. */
struct HardcoverDayProgress {
  uint32_t dayOrdinal = 0;  // local day number (TimeUtils day ordinal)
  char date[11] = {};       // the same day as YYYY-MM-DD
  uint8_t percent = 0;      // book progress at the end of that day's last session
};

/**
 * One local book, as the Hardcover push sees it. Plain pointers: the caller
 * keeps the strings and the days array alive for the duration of the call.
 */
struct HardcoverBookInfo {
  const char* epubPath = nullptr;  // sidecar key
  const char* isbnPath = nullptr;  // Epub::getIsbnPath(); the file may not exist
  const char* title = nullptr;
  const char* author = nullptr;
  // Per-day history, ascending by dayOrdinal. Days Hardcover hasn't had yet are
  // replayed (oldest first, a bounded number per push) before the current
  // position. todayOrdinal 0 = clock unknown: every listed day is a replay.
  const HardcoverDayProgress* days = nullptr;
  size_t dayCount = 0;
  uint32_t todayOrdinal = 0;
  // Hardcover already has the book as Read: start a new read (a re-read) and
  // push into that, instead of stopping so a stale position cannot reopen a
  // finished book. Set by Force Sync on the link screen.
  bool reread = false;
};

/** One Hardcover book as the link screen lists it: the linked one, or a search result. */
struct HardcoverCandidate {
  int32_t bookId = 0;
  int32_t editionId = 0;  // default ebook edition; 0 = none
  int32_t pages = 0;
  char title[80] = {};
  char author[48] = {};  // first contributor
  char isbn13[14] = {};  // the edition's ISBN-13; empty when it has none
};

/** What a successful push left on Hardcover, for the result screen. */
struct HardcoverPushResult {
  int32_t pages = 0;       // page reported; 0 when the edition has no page count
  int32_t totalPages = 0;  // 0 when unknown
  bool markedRead = false;
};

/**
 * Client for the Hardcover.app GraphQL API (https://api.hardcover.app/v1/graphql).
 *
 * Authentication is the user's personal token as a Bearer header. The query and
 * mutation shapes follow the KOReader plugin (Billiam/hardcoverapp.koplugin),
 * which is the long-running reference for driving this API from an e-reader.
 *
 * A push is:
 *   1. Link the book once: edition by ISBN-13/10, else a title search whose
 *      result must match the EPUB title. Misses are cached for a week so an
 *      unknown book doesn't cost a search on every sync.
 *   2. Find the user's copy (user_book) and its open read; add the book as
 *      Currently Reading and start a read when either is missing.
 *   3. Replay each day Hardcover hasn't had (dated progress updates), then
 *      write the current progress_pages; on finish, set the book to Read.
 * After the first push only step 3 hits the network.
 *
 * Every call opens and closes its own connection, so nothing wolfSSL allocated
 * outlives it — required inside a TlsFramebufferBorrow, and it keeps the
 * background worker free of state shared with the main task.
 */
class HardcoverSyncClient {
 public:
  enum Error {
    OK = 0,
    NO_TOKEN,
    NETWORK_ERROR,
    AUTH_FAILED,   // token rejected or expired
    RATE_LIMITED,  // 429; the API allows 60 requests per minute
    SERVER_ERROR,
    JSON_ERROR,
    NOT_FOUND,  // no Hardcover book matched this EPUB
  };

  // Push progress for one book. percent is 0-100; finished marks the book Read.
  // todayIso ("YYYY-MM-DD") dates a newly started read; null leaves it unset.
  static Error pushProgress(const HardcoverBookInfo& book, float percent, bool finished, const char* todayIso,
                            HardcoverPushResult* out = nullptr);

  // True when there is nothing to push (per the sidecar): Hardcover already
  // holds this position, or the book recently failed to match. Lets a caller
  // skip bringing WiFi up at all. SD read only, no network.
  static bool isUpToDate(const char* epubPath, float percent, bool finished);

  // End-of-book rating prompt. shouldAskForRating: a token is saved and this
  // book has neither a rating nor a "Not now" recorded. queueRating stores the
  // choice (1-5; 0 = declined) in the book's sidecar; the next push sends it,
  // so it works with no connection at the time of asking.
  static bool shouldAskForRating(const char* epubPath);
  static void queueRating(const char* epubPath, uint8_t rating);
  // The stored rating (1-5, 0 = none); *pending = true while it is still queued.
  static uint8_t currentRating(const char* epubPath, bool* pending = nullptr);

  // Forget what this book last sent (position, finished, replayed days, the
  // user's copy and read ids, a cached miss) so the next push re-sends it all
  // and looks the book up on Hardcover again. For when the data was deleted on
  // the website. The book/edition link survives — it doesn't depend on the
  // account's data. SD only, no network.
  static void forgetSyncState(const char* epubPath);

  static const char* errorString(Error error);

  // The link screen (Dev Mode, book context menu > Hardcover). WiFi must be up.
  // The Hardcover book this EPUB is linked to; NOT_FOUND when it has no link.
  static Error describeLink(const char* epubPath, HardcoverCandidate& out);
  // Up to `max` search results for "title author", in Hardcover's rank order,
  // unfiltered: the user picks, so companions and other authors are listed too.
  static Error searchCandidates(const char* title, const char* author, HardcoverCandidate* out, size_t max,
                                size_t& count);
  // Link the EPUB to `pick`, marked verified, and forget everything on the
  // account's side so the next push starts the book afresh there. SD only.
  static bool linkTo(const char* epubPath, const HardcoverCandidate& pick);
};
