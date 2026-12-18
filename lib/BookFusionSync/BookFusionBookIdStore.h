#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

struct BookFusionStoredPosition {
  float percentage = 0.0f;
  float pagePositionInBook = 0.0f;
  int chapterIndex = 0;
  // Exact page coordinates from the moment we synced. Used for an integer-
  // exact "did local advance?" check that doesn't fall through to the
  // floating-point epsilon, which can hide a 2-page advance in books with
  // many chapters. -1/0 mean the sidecar predates this field or was written
  // by an apply-remote (where local pageNumber isn't known yet).
  int pageNumber = -1;
  int totalPages = 0;
};

/**
 * Per-book sidecar for BookFusion book IDs.
 *
 * Each EPUB that was downloaded from BookFusion has an associated sidecar file
 * at /.crosspoint/bookfusion_<md5_of_epub_path>.json containing its numeric book_id.
 *
 * Returns 0 from loadBookId() when no sidecar exists — 0 is never a valid BookFusion ID.
 */
class BookFusionBookIdStore {
 public:
  // Load book_id for the given epub path. Returns 0 if not a BookFusion book.
  static uint32_t loadBookId(const char* epubPath);

  // Cheap "is this a BookFusion book?" check — sidecar existence only, no parse.
  static bool hasBookId(const char* epubPath);

  // Save book_id for an epub path. Returns false on I/O error or if id == 0.
  static bool saveBookId(const char* epubPath, uint32_t bookId);

  // Link an EPUB that was not downloaded from BookFusion (sideloaded, or from
  // another store) to BookFusion book bookId. Unlike saveBookId this replaces
  // the sidecar outright: sync state from an earlier link (last_sync_at, the
  // last synced position) belongs to a different book and would make the first
  // sync skip or misread the server position. The path is also recorded in the
  // moved-book list, since a sideloaded file rarely has the name a download
  // would give it, so the BookFusion browser finds it by id. coverUrl may be
  // empty. False on I/O error or if bookId == 0.
  static bool link(const char* epubPath, uint32_t bookId, const char* coverUrl);
  // Remove the link (the whole sidecar). The moved-book entry is left: lookups
  // check the path still carries the id, which it no longer does. True when
  // there was no link.
  static bool unlink(const char* epubPath);

  // Load/save the API cover URL seen when the book was downloaded or last
  // found in a search. The API has no get-by-id endpoint, so without this a
  // cover refresh has to search the whole library for the book. loadCoverUrl
  // returns false (out left empty) when none is stored. saveCoverUrl skips the
  // write when the stored URL is already the same.
  static bool loadCoverUrl(const char* epubPath, char* out, size_t maxLen);
  static bool saveCoverUrl(const char* epubPath, const char* coverUrl);

  // Load/save the last server reading_position updated_at seen for this EPUB.
  // pushedByThisDevice records whether that server position was written by an
  // upload from this device (true) or merely read from the server (false); the
  // API names no device, so this is the only way to tell "ours" from "theirs".
  static bool loadLastSyncAt(const char* epubPath, char* out, size_t maxLen, bool* pushedByThisDevice = nullptr);
  static bool saveLastSyncAt(const char* epubPath, const char* updatedAt, bool pushedByThisDevice = false);

  // Sync on Open: the server updated_at of a position the user was offered and
  // declined ("open_declined_at"), so the same record is not offered again.
  // Kept apart from last_sync_at, which a push's reply can overwrite.
  static bool loadOpenDeclinedAt(const char* epubPath, char* out, size_t maxLen);
  static bool saveOpenDeclinedAt(const char* epubPath, const char* updatedAt);

  // Load/save the BookFusion position associated with last_sync_at.
  static bool loadLastSyncedPosition(const char* epubPath, BookFusionStoredPosition& out);
  static bool saveLastSyncedPosition(const char* epubPath, const BookFusionStoredPosition& position);

  // Track how many milliseconds of reading time have already been pushed to
  // the BookFusion reading-time endpoint. Stored as whole seconds in the sidecar
  // under "synced_reading_s"; returned as milliseconds for direct comparison
  // with ReadingBookStats::totalReadingMs. Returns 0 if nothing has been sent yet.
  static uint64_t loadLastSyncedReadingMs(const char* epubPath);
  static bool saveLastSyncedReadingMs(const char* epubPath, uint64_t totalReadingMs);

  // The EPUB was renamed or moved: re-key its sidecar (the file name is a hash
  // of the path) so the book stays linked. True when there was nothing to move.
  // The move is also noted in the moved-book list (below).
  static bool movePath(const char* oldEpubPath, const char* newEpubPath);

  // Reverse lookup for a book that has been renamed or moved on the device. The
  // sidecar name is a one-way hash of the path, so "is book_id N on the card,
  // and where?" cannot be answered from the sidecars; movePath() therefore
  // records id -> current path in /.crosspoint/bookfusion_moved.json. Only moved
  // books are listed, so the file stays a few entries long. False when the book
  // was never moved. The caller checks the path still holds that book.
  static bool loadMovedPath(uint32_t bookId, std::string& outPath);

 private:
  // Derives /.crosspoint/bookfusion_<32hexchars>.json from the epub path.
  static void buildSidecarPath(const char* epubPath, char* outPath, size_t maxLen);
  static bool saveMovedPath(uint32_t bookId, const char* epubPath);
};
