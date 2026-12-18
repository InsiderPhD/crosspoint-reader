#pragma once
#include <BluetoothHIDManager.h>
#include <Epub.h>
#include <Epub/FootnoteEntry.h>
#include <Epub/Section.h>

#include <array>
#include <atomic>
#include <optional>
#include <vector>

#include "BookLoadingFeedback.h"
#include "BookmarkEntry.h"
#include "CrossPointPosition.h"
#include "CrossPointSettings.h"
#include "EpubReaderMenuActivity.h"
#include "ReaderActivity.h"
#include "activities/Activity.h"
#include "platform/Gray16Support.h"
#include "util/DictionaryLookup.h"
#include "util/ProgressAutoSync.h"
#include "util/ReaderCombos.h"

class EpubReaderActivity final : public Activity {
  std::shared_ptr<Epub> epub;
  std::unique_ptr<Section> section = nullptr;
  int currentSpineIndex = 0;
  int nextPageNumber = 0;
  std::optional<uint16_t> pendingPageJump;
  // Set when navigating to a footnote href with a fragment (e.g. #note1).
  // Cleared on the next render after the new section loads and resolves it to a page.
  std::string pendingAnchor;
  int pagesUntilFullRefresh = 0;
#if CROSSPOINT_GRAY16_IMAGE
  // 16-level text (SETTINGS.textGray16): the page's 4 bpp levels followed by a
  // copy of its B/W frame (what menus and overlays draw over afterwards).
  // PSRAM, allocated on the first 16-level page, freed in onExit.
  uint8_t* gray16Buffer = nullptr;
  // Shows the page through the 16-level path; false = not taken, the caller
  // carries on with the normal display.
  // withPictures: a page with pictures (jpirnay's approach, witchhunt-reader
  // ReaderGrayCanvas): the text's levels, each picture's own grays over its box
  // (decoded again in 8 bits, ordered-dithered), up on the 16-level text turn
  // (Picco), or as one clean 16-level image draw on a panel whose driver has
  // only displayGray16Image (UC8179 X4 Pro: gray16DeepLevels() == 0).
  bool presentGray16Page(Page& page, int orientedMarginLeft, int orientedMarginTop, int viewportBottom,
                         int viewportWidth, bool withPictures = false);
#endif
#if CROSSPOINT_GRAY16_PLANES
  // UC8253 X3 (SETTINGS.textGray16): the page through the two-pass 16-level
  // planes, rendered once per plane into the one framebuffer (no page buffer).
  // Text and the cached 2-bit pictures together. True once the page is on the
  // panel; false = not taken, the caller carries on with the normal display.
  bool presentGray16PlanesPage(Page& page, int orientedMarginLeft, int orientedMarginTop, int viewportBottom,
                               int viewportWidth);
#endif
  // Late "Loading" popup for a cached open that turns out slow (see the class).
  // Checked between onEnter()'s stages and the first render()'s; finished by
  // whatever that first render() puts on the panel.
  BookLoadingFeedback openingFeedback;
  int cachedSpineIndex = 0;
  int cachedChapterTotalPageCount = 0;
  // progress.bin + Recent Books write debounce. render() notes the position on
  // every page; it reaches the SD card on a chapter change, every
  // PROGRESS_FLUSH_PAGES positions, after PROGRESS_FLUSH_MS, and in onExit().
  // A crash or power loss can lose at most PROGRESS_FLUSH_PAGES - 1 pages.
  static constexpr uint8_t PROGRESS_FLUSH_PAGES = 10;
  static constexpr unsigned long PROGRESS_FLUSH_MS = 5UL * 60UL * 1000UL;
  int pendingProgressSpine = -1;
  int pendingProgressPage = 0;
  int pendingProgressCount = 0;
  int lastSavedProgressSpine = -1;
  bool progressDirty = false;
  uint8_t positionsSinceProgressFlush = 0;
  unsigned long lastProgressFlushMs = 0UL;
  unsigned long lastPageTurnTime = 0UL;
  // Page turns asked for while a page was still rendering, as a signed net count: positive
  // is forward, negative is back, one unit per press. A counter rather than a list of
  // requests because a net count applied in one direction lands on exactly the page the
  // presses would have reached one by one, and cannot be replayed out of order. Bounded by
  // MAX_QUEUED_PAGE_TURNS. Main task only. See requestPageTurn().
  // Atomic for one reader on the render task: renderContents skips the grey pass when a turn
  // is already waiting (see "flipping does not wait for the grey").
  std::atomic<int8_t> queuedPageTurns{0};
  // The page on the panel went out without its grey pass. Render task only. On the EEGO A4 the next
  // page then paints its B/W base on its own: handed over with its greys it would follow a B/W
  // screen, which the driver flashes clean, and skimming would end in a flash.
  bool greyPassSkipped = false;
  // True while the current section is being built (build-while-you-read below). Set by
  // render() on the render task when it starts the build, cleared by the main task when the
  // build ends. loop() steps the build while it is set; main.cpp keeps the CPU at full
  // speed and the loop delay short (skipLoopDelay / preventAutoSleep).
  std::atomic<bool> sectionBuildActive{false};

  // ── Build-while-you-read ─────────────────────────────────────────────────
  // The shape of witchhunt-reader's Background-C. On a cache miss render() starts the section
  // build and returns at once; stepCurrentSectionBuild() advances it in BUILD_SLICE_MS slices
  // from loop() (main task, under the RenderLock), and the render task draws the page the
  // reader is waiting on straight from the half-built cache file as soon as that page exists,
  // the "Indexing" popup until then. A page turn made during the build moves
  // section->currentPage optimistically: the page shows once the build reaches it.
  static constexpr uint32_t BUILD_SLICE_MS = 40;
  // The page target was consumed when the build started (section->currentPage); a target
  // that needs the final page count (last page, percent, a position scaled from an old
  // count) or an anchor the parser has not reached waits for completion.
  bool buildTargetIsPage = true;
  // Page drawn from the in-progress build, or given up on: the step stops nudging the render
  // task about it. -1 while none.
  int buildDisplayedPage = -1;
  bool buildPopupShown = false;
  // The parser asked for the Indexing popup (set from its first slice on the main task); it
  // is painted only once the build has outlived that slice. See stepCurrentSectionBuild().
  bool buildPopupWanted = false;
  // The build failed outright: render() shows the Index Failed popup once instead of
  // starting another build.
  bool buildFailed = false;
  // Held for the whole build when it did not fit beside the BLE stack (see render()).
  std::optional<BleMemoryPause> buildBlePause;
  unsigned long buildStartMs = 0UL;
  // One slice of the current section's build, from loop(). Draws nothing itself.
  void stepCurrentSectionBuild();
  // The render pass while a build is live: the requested page from the half-built file, or
  // the indexing popup.
  void renderSectionBuildingPass(int orientedMarginTop, int orientedMarginRight, int orientedMarginBottom,
                                 int orientedMarginLeft);
  // A plain black-and-white draw of a mid-build page: images as placeholders, no
  // grayscale pass, glyph slots handed back afterwards so the build keeps its heap.
  void drawBuildPage(Page& page, int orientedMarginTop, int orientedMarginRight, int orientedMarginBottom,
                     int orientedMarginLeft);
  // Bookkeeping common to every end of a build (done, failed, abandoned).
  void finishSectionBuild();
  // Records the loaded section's page count in the book's per-spine table.
  void noteSectionPageCount();
  // Lands the pending navigation (page jump, anchor, percent, scaled position) on the
  // loaded section. keepCurrentPage: a page target already consumed by a build is kept
  // (only clamped) instead of being replaced by nextPageNumber.
  void applyPendingPosition(bool keepCurrentPage);
  void drawIndexFailed();
  // Whether the last drawn status bar showed the remote as connected. Written by
  // the (const) renderStatusBar(), hence mutable.
  mutable bool statusBarShowsRemote = false;
  unsigned long readingSpeedLastTurnMs = 0UL;
  uint16_t readingSpeedAtEnter = 0;  // saveReadingSpeedIfChanged() compares against this on exit
  unsigned long readingSessionStartMs = 0UL;
  uint32_t sessionPageTurns = 0;
  bool bookFinishedRecorded = false;
  // End-of-book Hardcover rating prompt: due once the finish is recorded, asked
  // from loop() when no render is in flight, never twice in a session.
  bool hardcoverRatingDue = false;
  bool hardcoverRatingAsked = false;
  void maybeAskHardcoverRating();
  // Set by onEnter for a "Sync Book" open; loop() runs the Sync action once.
  bool syncOnFirstPage = false;
  // Set by onEnter when Sync on Open applies to this open; loop() runs the pull
  // once the first page is up and the boot clock sync has let go of the radio.
  bool openPullPending = false;
  // Set by onEnter; loop() starts the reading-stats session once the first page is up.
  bool statsSessionPending = false;
  // Remembers this book as the one to wake into, once a page has rendered.
  RenderedBookGate openGate;
  // renderLockHeld: true from onExit(), which already runs under the RenderLock.
  void rememberBookOnceRendered(bool renderLockHeld);
  unsigned long pageTurnDuration = 0UL;
  // Signals that the next render should reposition within the newly loaded section
  // based on a cross-book percentage jump.
  bool pendingPercentJump = false;
  // Normalized 0.0-1.0 progress within the target spine item, computed from book percentage.
  float pendingSpineProgress = 0.0f;
  bool pendingScreenshot = false;
  bool skipNextButtonCheck = false;  // Skip button processing for one frame after subactivity exit
  bool automaticPageTurnActive = false;
  bool autoPageTurnMode = false;  // True when using calibrated reading speed
  // Custom combos (chords). Runs ahead of the per-button dispatch below and
  // swallows the chord's keys, so a combo never also fires the single-button
  // bindings its own keys carry.
  ReaderCombos readerCombos;
  bool longPressFeedbackShown = false;
  bool longPressBackFired = false;
  bool longPressLeftFired = false;
  bool longPressRightFired = false;
  bool longPressPageBackFired = false;
  bool longPressPageForwardFired = false;
#if FREEINK_CAP_TOUCH
  // Hold Action = Look Up & Highlight's drag-to-clip (see handleDragClip).
  // Idle: no contact. Tracking: a contact that may still become a clip, first
  // seen at dragClipStart. Spent: this contact already had its one try (or is
  // a swipe) and stays what it is until the finger lifts.
  enum class DragClip : uint8_t { Idle, Tracking, Spent };
  DragClip dragClip = DragClip::Idle;
  int16_t dragClipStartX = 0;
  int16_t dragClipStartY = 0;
#endif
  bool showBookmarkMessage = false;
  bool bookmarkMessageWasRemoval = false;
  unsigned long bookmarkMessageTime = 0UL;

  // Transient dictionary popup ("Not found", "No dictionary set", a named
  // failure), also used by the Sync row on a book with no sync backend. Reuses the bookmark message's expiry timing
  // rather than adding a second popup lifetime to keep in step. One-shot "Damaged font file" popup: glyphs of a corrupt
  // .cpfont draw blank.
  bool showFontDamagedMessage = false;
  unsigned long fontDamagedMessageTime = 0UL;
  bool showDictionaryMessage = false;
  StrId dictionaryMessage = StrId::STR_DICT_NOT_FOUND;
  unsigned long dictionaryMessageTime = 0UL;
  // One-shot: draw the dictionary popup over whatever is already in the
  // framebuffer instead of repainting the page under it. Set only by the
  // pre-lookup busy popup, where the page on the panel is already correct and
  // the alternative is a full page render (with both AA grayscale passes) that
  // is thrown away a second later. Cleared by the render it triggers.
  bool dictionaryPopupOverlayOnly = false;
  // Opened lazily on the first lookup and kept for the visit, so a second word
  // costs a lookup rather than another open + sidecar validate.
  DictionaryLookup dictionaryLookup;

  // In-memory copy of this book's bookmarks so the status-bar indicator can be
  // computed per render without touching the SD card. Reloaded on entry and
  // whenever a toggle or the bookmark list may have changed the file.
  std::vector<BookmarkEntry> cachedBookmarks;
  void reloadBookmarkCache();
  bool isCurrentPageBookmarked() const;

  enum class BookmarkToggleResult { None, Added, Removed };

  // Footnote support: taken from the page by move once its render is done, so the
  // footnotes menu can list them without holding the Page alive.
  std::vector<FootnoteEntry> currentPageFootnotes;
  // The status bar is drawn mid-render, before that move lands, so its footnote
  // indicator reads this instead of the vector.
  bool currentPageHasFootnotes = false;
  // Entries in the book's publisher page list (PageList.h), read once in
  // onEnter(); 0 for a book without one, which hides Go to Page.
  uint16_t publisherPageCount = 0;
  // Choosing a footnote on the page itself (EpubReaderFootnoteSelect.cpp). This is
  // the feature's entire resident state: where each marker is drawn is re-derived
  // from the page on every render, never stored.
  //   footnoteMarkerMask   bit i = currentPageFootnotes[i] has a marker on this page
  //   footnoteSelectIndex  highlighted entry, or -1 when not selecting
  //   footnoteSelectHeld   buttons still down from the press that opened it
  uint16_t footnoteMarkerMask = 0;
  int8_t footnoteSelectIndex = -1;
  uint8_t footnoteSelectHeld = 0;
  struct SavedPosition {
    int spineIndex;
    int pageNumber;
  };
  static constexpr int MAX_FOOTNOTE_DEPTH = 3;
  SavedPosition savedPositions[MAX_FOOTNOTE_DEPTH] = {};
  int footnoteDepth = 0;

  // Per-spine estimated page counts, built once on onEnter from cached section files.
  // Uncached spines are estimated via pages-per-byte from known spines.
  std::vector<uint16_t> spinePageCountCache;
  int cachedTotalBookPages = 0;

  void buildBookPageCache();
  // Book time-left in seconds: pages left in the book × persisted reading pace.
  // Uses the per-spine page cache when built, else the byte-fraction fallback.
  // Returns 0 when it can't estimate (no section/pace). Shared by the reader
  // menu and the onExit stash the sleep screen displays.
  uint32_t computeBookTimeLeftSeconds() const;

  // Renders `page` in place: the caller keeps ownership so it can move the page's
  // footnotes out afterwards instead of copying them before the render (see the
  // call site — the copy doubled peak heap on footnote-heavy pages).
  void renderContents(Page& page, int orientedMarginTop, int orientedMarginRight, int orientedMarginBottom,
                      int orientedMarginLeft);

  // Saved-clipping highlights for the page being rendered: one rect per run of consecutive
  // clipped words on a line. Rebuilt once per page in renderContents and reused across the BW
  // and grayscale passes; a fixed member array so the render path never allocates.
  struct ClipHighlightRect {
    int16_t x, y, w, h;
    uint8_t clip;  // index into CLIPPINGS of the clipping drawn here
  };
  static constexpr int MAX_CLIP_HIGHLIGHT_RECTS = 48;
  std::array<ClipHighlightRect, MAX_CLIP_HIGHLIGHT_RECTS> clipHighlightRects{};
  int clipHighlightRectCount = 0;
  // Reading guide lines (SETTINGS.readingGuideLines) for the current page, in screen
  // coordinates. Rebuilt with the clipping highlights and redrawn in every pass that draws
  // them; a fixed member array (128 B) so the render path never allocates.
  static constexpr int MAX_GUIDE_LINES = 64;
  std::array<int16_t, MAX_GUIDE_LINES> guideLineY{};
  int guideLineCount = 0;
  int16_t guideLeft = 0, guideRight = 0, guideTop = 0, guideBottom = 0;
  // Pictures on the current page, in screen coordinates, with the extracted source file each was
  // decoded from: a tap hit-tests these, and the View Images action opens them all. Rebuilt per
  // page in renderContents (cleared at the start of every render); at most a few per page, so a
  // fixed array, plus one short path string per picture on picture pages only.
  static constexpr int MAX_PAGE_IMAGES = 4;
  struct PageImageBox {
    int16_t x, y, w, h;
  };
  std::array<PageImageBox, MAX_PAGE_IMAGES> pageImageBoxes{};
  std::array<std::string, MAX_PAGE_IMAGES> pageImagePaths;
  int pageImageCount = 0;
  void computePageImageBoxes(const Page& page, int orientedMarginLeft, int orientedMarginTop);
  // Index into pageImageBoxes of the picture under a screen point, or -1.
  int pageImageAt(int x, int y) const;
  // Full-screen viewer over the page's pictures, starting at `startIndex`. False when there is none.
  bool openImageViewer(int startIndex);
  // A clipping's word span on the current page. byVisibleOrdinal: from/to count every
  // non-blank word on the page (an offset re-anchor); otherwise they count the words
  // startClipSelection numbers (non-blank and positive advance), the saved indices.
  struct ClipWordRange {
    uint16_t from, to;
    bool byVisibleOrdinal;
    uint8_t clip;  // index into CLIPPINGS
  };
  void computeClippingHighlights(const Page& page, int orientedMarginLeft, int orientedMarginTop);
  // Places the clippings of this chapter whose page/word anchors belong to another layout by
  // their visible-text offsets: the page's start offsets come from the section cache LUT and
  // the words in between are positioned by their codepoint counts, scaled to the page's span.
  // Appends at most `capacity` ranges to `out`; returns how many.
  int anchorClippingsByOffset(const Page& page, uint16_t pageNum, ClipWordRange* out, int capacity) const;
  // BW framebuffer pass: a light grey background behind each highlight rect.
  void drawClippingHighlights() const;
  void computeReadingGuides(const Page& page, int orientedMarginTop, int orientedMarginRight, int orientedMarginBottom,
                            int orientedMarginLeft);
  // Dotted guide rules; only sets pixels black, so like the highlights it goes on top of the text.
  void drawReadingGuides() const;
  // Grayscale-plane pass: drops AA inside highlights so the BW highlight shows through intact.
  void maskClippingHighlightsInGrayPlane() const;
  void renderStatusBar() const;
  // Footnote-return hint / button-hint strip; drawn even when the bar is hidden.
  void renderStatusBarTail(bool hintsActive) const;
  // Draws the optional button hints (themed front-button bar + Up/Down side boxes) showing
  // each button's mapped reader action, when SETTINGS.showButtonHints is enabled.
  void renderButtonHints() const;
  void silentIndexNextChapterIfNeeded(uint16_t viewportWidth, uint16_t viewportHeight);
  // Immediate write (also records stats progress when on the main task). Use on
  // paths that hand the position to something outside this activity.
  void saveProgress(int spineIndex, int currentPage, int pageCount);
  // Debounced write for render(); see PROGRESS_FLUSH_PAGES.
  void noteProgress(int spineIndex, int currentPage, int pageCount);
  // Writes the pending position, if any. Caller must be on the render task,
  // hold the RenderLock, or be in onExit() (which runs under it).
  void flushProgress();
  BookmarkToggleResult addBookmark();
  // Record reading-stats progress from the current section. MUST be called on the main task
  // only (never render()): see ActivityManager::isOnRenderTask. The SD write is debounced
  // inside READING_STATS.updateProgress().
  void recordStatsProgress();
  // Snapshot everything a background progress push needs while epub/section are
  // still alive. Main task only. Returns nullptr when the position can't be
  // built or the allocation fails.
  std::unique_ptr<ProgressAutoSync::Payload> buildAutosyncPayload(const ProgressAutoSync::Trigger& trigger);
  // Arm on a threshold crossing, report a fire on the 2nd page of a chapter.
  // Cheap and network-free: it decides *whether* to push, never pushes. Called
  // from pageTurn() (main task only — never from render()).
  bool autosyncDueThisTurn();
  // Blocking push. On a tight-heap board it releases the section and Epub first
  // and reloads them after; see ProgressAutoSync.h for why. Takes the reader
  // unresponsive for a few seconds either way.
  // Returns false when the reader was torn down (epub reload failed -> Home).
  bool runAutosyncNow();
  // Tight-heap boards (no-ops elsewhere): drop the chapter layout and the book
  // metadata before a TLS session, and load the book back after it. The section
  // reloads from its cache file on the next render. reload returns false when
  // the book could not be loaded (the caller must leave the reader).
  void releaseBookForTls();
  bool reloadBookAfterTls(const std::string& epubPath);
  // Sync on Open: one silent pull (KOReader / CrossPoint Sync or BookFusion)
  // after the book opens (a wake into it included), then a "Jump to page X?"
  // prompt when another device saved a newer position.
  // A newer remote position, as the prompt shows it and its answer records it.
  struct OpenPullRemote {
    ProgressAutoSync::Provider provider = ProgressAutoSync::Provider::None;
    int spine = 0;
    int page = 0;          // in-chapter page; an estimate for BookFusion
    float intra = 0.0f;    // BookFusion: fraction into the chapter, what the jump uses
    int percent = 0;       // 0-100, for the prompt
    char device[32] = {};  // KOReader device name; empty for BookFusion
    float koPercentage = 0.0f;
    int64_t koTimestamp = 0;
    BookFusionPosition bf;  // the record, kept for the BookFusion baseline
  };
  enum class OpenPull : uint8_t {
    Skipped,  // nothing released, nothing fetched
    Nothing,  // fetched; nothing newer (or the fetch failed)
    Ask,      // fetched a newer position: ask
    Left,     // the book could not be reloaded; the reader is going Home
  };
  void runOpenPull();
  // Flush, BLE down, book released; false when the heap still cannot take TLS.
  bool beginOpenPullTls(std::optional<BleMemoryPause>& blePause);
  OpenPull openPullKOReader(const std::string& epubPath, OpenPullRemote& out);
  OpenPull openPullBookFusion(const std::string& epubPath, uint32_t bookId, OpenPullRemote& out);
  void askJumpToRemote(const OpenPullRemote& remote);
  // Jump to a percentage of the book (0-100), mapping it to spine and page.
  void jumpToPercent(int percent);
  // Open the Go to Page popup, and jump to entry `index` of the page list.
  void openPageSelection();
  void jumpToPublisherPage(uint16_t index);
  void toggleBluetoothFromReader();
  // Called from the idle loop: if Bluetooth is wanted but the stack is down (e.g.
  // a section build tore it out), and the page has settled, free the chapter
  // layout + Epub + glyph cache and re-enable the stack — the same heap-freeing
  // the manual toggle does, which is the only way to get the controller's
  // contiguous block back with a book open on X3. Silent; the page reloads from
  // cache.
  void maybeAutoRestoreBluetooth();
  // Idle loop: when the remote connects, redraw so the status bar's Bluetooth
  // icon updates now instead of on the next page turn.
  void maybeRefreshForRemoteConnect();
  // Reload the Epub released before a Bluetooth enable(). Failing here leaves
  // the reader with no book, so it bails to Home; returns false in that case
  // and the caller must return immediately.
  bool reloadEpubAfterBluetooth(const std::string& epubPath);
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);
  void applyOrientation(uint8_t orientation);
  // Drops the cached section so the current chapter re-paginates on the next render,
  // preserving the reading position. Used after a setting change (bionic, button hints)
  // that alters layout while staying in the reader.
  void reflowCurrentChapter();
  void toggleAutoPageTurn(uint8_t selectedPageTurnOption);
  // Picco slide switch bound to Bluetooth or Auto Page Turn: sets that state to
  // the switch position on entry and on each move (see main.cpp handleSlideSwitch
  // for the actions that apply everywhere).
  void applySlideSwitch();
  // Last binding/position applySlideSwitch carried out; -1 = not yet this visit.
  int16_t slideSwitchAppliedAction = -1;
  int8_t slideSwitchAppliedOn = -1;
  void pageTurn(bool isForwardTurn);
  // A page-turn press from any source (buttons, tap zones, tilt, the Bluetooth remote).
  // Turns at once on a settled page; while a render is in flight the press is counted in
  // queuedPageTurns and applied by drainQueuedPageTurns() once the page is up.
  void requestPageTurn(bool isForwardTurn);
  // Applies queued turns from loop(). Returns true when it turned a page.
  bool drainQueuedPageTurns();
  void clearQueuedPageTurns() { queuedPageTurns = 0; }

  // Footnote navigation
  void navigateToHref(const std::string& href, bool savePosition = false);
  void restoreSavedPosition();
  // Footnotes entry point (reader action and reader menu): follows the page's only
  // footnote directly, otherwise highlights its markers for the reader to step
  // through, falling back to the list when not every reference could be located.
  void openFootnoteSelect();
  void openFootnoteList();
  // Runs the selection's input while it is up. True = the frame is spent.
  bool handleFootnoteSelectInput();
  void stepFootnoteSelect(int direction);
  void followSelectedFootnote();
  void cancelFootnoteSelect();
  // Marker under a tap (logical screen coordinates), or -1.
  int8_t footnoteMarkerAt(int x, int y);
  // Inverts the selected marker in the freshly rendered B/W frame.
  void drawFootnoteSelection(const Page& page, int marginLeft, int marginTop) const;

  // Dispatch a reader action (from the per-button settings) to its implementation.
  // Returns true if the action was terminal (i.e. the activity is exiting and the
  // caller should return immediately).
  bool executeReaderAction(CrossPointSettings::READER_ACTION action);
  // The READER_SWIPE slot whose action executeReaderAction() is running, or
  // READER_SWIPE_COUNT when it was not a swipe. Lets the light panel drop in
  // from the edge the finger came from.
  uint8_t dispatchingSwipe = CrossPointSettings::READER_SWIPE_COUNT;

  // Clipping/highlight capture. startClipSelection builds the current page's word geometry and
  // opens the selection overlay; on confirm it persists the clipping and exports it. handleClippingJump
  // navigates to a saved clipping picked from the list. computeOrientedMargins returns the reading
  // viewport margins (shared with render() so the selection overlay uses the same text origin).
  // anchorX/anchorY (logical frame, -1 = unset): the Kindle-style tap-and-hold entry
  // point — the overlay opens with the word under that point selected and anchored.
  // forLookup swaps the range selection for a one-word pick feeding the
  // dictionary (see ClipSelectionActivity's lookupMode). The word geometry
  // build is identical, which is the whole reason this is a mode rather than a
  // second copy of it.
  // liveContact (X4 Pro Hold Action modes): the finger holding the anchor point
  // is still down and is handed to the overlay to continue as a drag, so the
  // overlay opens ONLY if a word is under that point (and, for a lookup, the
  // lookup is allowed). Returns true when the overlay was opened; on false with
  // liveContact the caller still owns the contact and must suppress it.
  // selectMode: Hold Action = Select Text -- handles plus a Look Up / Clip
  // toolbar, so the result may be either a lookup or a clipping.
  // dragEntry (with liveContact): Look Up & Highlight's drag. Like a hold's
  // live contact, but only when the point is ON a word (not the nearest one),
  // and the overlay cancels rather than waits if the drag never reached a
  // second word. False when the point misses the text: the contact stays a
  // swipe.
  // clipOnDrag (with forLookup and liveContact): Look Up & Highlight's hold.
  // Lifting on the held word looks it up; a drag across other words saves
  // them as a clipping instead (ClipSelectionActivity::setClipOnDrag).
  bool startClipSelection(int anchorX = -1, int anchorY = -1, bool forLookup = false, bool liveContact = false,
                          bool selectMode = false, bool dragEntry = false, bool clipOnDrag = false);
#if FREEINK_CAP_TOUCH
  // Hold Action = Look Up & Highlight: a contact that lands on a word and moves
  // a swipe's distance becomes a clip drag (start word -> finger, lift saves)
  // instead of a swipe. True when the selector opened and loop() must return.
  bool handleDragClip();
  // Hold Action = Ask: the hold at (holdX, holdY) has been released and
  // suppressed; list Look Up / Clip / Select Text and open the chosen mode on
  // the word under that point.
  void askHoldAction(int holdX, int holdY);
  // The clipping highlighted under (x, y) on the page as last drawn: its index
  // into CLIPPINGS, or -1 when the point is not on a highlighted word.
  int clippingAtPoint(int x, int y) const;
#endif
  // A hold on a highlighted word: ask, then delete that clipping. Its BookFusion
  // highlight and crosspoint-sync copy go on the next sync (ClippingStore journals).
  void confirmDeleteClippingAt(size_t index);
  // READER_ACTION_DELETE_PAGE_CLIPPINGS: ask, then delete every clipping
  // highlighted on the page as last drawn (one at a time goes through
  // confirmDeleteClippingAt). Says so when the page has none.
  void deletePageClippings();
  // Stores a finished selection as a clipping and shows the saved/failed popup.
  void saveClipping(const ClippingResult& clip, const std::string& bookTitle, const std::string& author,
                    const std::string& chapterTitle);
  // True when a lookup can run now; otherwise raises the on-page message saying
  // why not (no dictionary set, or Bluetooth holding the heap a lookup needs).
  bool dictionaryLookupAllowed();
  // Open the word picker for a lookup, or show "No dictionary set" when none is
  // configured — there is nothing to pick a word for otherwise.
  void openDictionaryLookup();
  // Run the lookup for a picked word and open the definition viewer, or raise
  // the popup naming why it could not.
  void performDictionaryLookup(const std::string& word);
  void handleClippingJump(const ClippingJumpResult& jump);
  void computeOrientedMargins(int& orientedMarginTop, int& orientedMarginRight, int& orientedMarginBottom,
                              int& orientedMarginLeft) const;

  // Helper: open the reader menu (the full complex sub-activity launch).
  void openReaderMenu();

  // BookFusion sync — bidirectional auto-merge used by the long-press Confirm
  // "quick sync". The reader-menu Push/Pull entries use BookFusionSyncActivity
  // instead (full-screen flow), not this method.
  void armHeldButtons();
  void performLongPressSync();
  void performKOReaderQuickSync();
  // Position handed to KOReader sync: the page plus the paragraph and content
  // offset the open section knows for it.
  CrossPointPosition koSyncLocalPosition(int currentPage, int totalPages) const;
  void performBookFusionSync();
  void connectWifiForSyncWithPopup(std::function<void()> onSuccess, const char* syncTitle = "BookFusion Sync");
  // One quick-sync status popup, drawn over the page and pushed to the panel.
  // Caller holds the RenderLock. In dark mode the popup is drawn in dark
  // colours on the already-inverted page; nothing here inverts the buffer.
  void showSyncPopup(const char* title, const char* message);

 public:
  explicit EpubReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::unique_ptr<Epub> epub,
                              const BookLoadingFeedback openingFeedback = {})
      : Activity("EpubReader", renderer, mappedInput), epub(std::move(epub)), openingFeedback(openingFeedback) {}
  void onEnter() override;
  void onExit() override;
  void onResume() override;
  void loop() override;
  void render(RenderLock&& lock) override;
  bool isReaderActivity() const override { return true; }
  // A build in slices wants the loop back as soon as possible, at full clock, and must not
  // be cut short by the idle sleep.
  bool skipLoopDelay() override { return sectionBuildActive.load(std::memory_order_relaxed); }
  bool preventAutoSleep() override { return sectionBuildActive.load(std::memory_order_relaxed); }
  // Dispatches tap zones and home-key actions itself (X4 Pro).
  bool consumesTouchInput() const override { return true; }
  // Runs Reader Controls' swipe and edge-swipe bindings (X4 Pro / Picco).
  bool dispatchesReaderSwipes() const override { return true; }
  // Hold Action = Look Up & Highlight: a drag on the text clips (handleDragClip).
  bool dragsHighlight() const override;
  ScreenshotInfo getScreenshotInfo() const override;
};
