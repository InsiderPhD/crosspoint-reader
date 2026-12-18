#pragma once
#include <Epub/TextLayoutOptions.h>
#include <HalStorage.h>

#include <cstdint>
#include <iosfwd>

class CrossPointSettings {
 private:
  // Private constructor for singleton
  CrossPointSettings() = default;

  // Static instance
  static CrossPointSettings instance;

 public:
  // Delete copy constructor and assignment
  CrossPointSettings(const CrossPointSettings&) = delete;
  CrossPointSettings& operator=(const CrossPointSettings&) = delete;

  // RETIRED: the sleep screen used to be one of these modes; it is always a
  // theme now (sleepTheme). Values of the old "sleepScreen" / binary-settings
  // field, read only to pick the matching store theme (legacySleepThemeFor).
  enum LEGACY_SLEEP_SCREEN_MODE {
    LEGACY_SLEEP_DARK = 0,
    LEGACY_SLEEP_LIGHT = 1,
    LEGACY_SLEEP_CUSTOM = 2,
    LEGACY_SLEEP_COVER = 3,
    LEGACY_SLEEP_BLANK = 4,
    LEGACY_SLEEP_COVER_CUSTOM = 5,
    LEGACY_SLEEP_OVERLAY = 6,
    LEGACY_SLEEP_THEME = 7,
  };

  // Status bar enum - legacy
  enum STATUS_BAR_MODE {
    NONE = 0,
    NO_PROGRESS = 1,
    FULL = 2,
    BOOK_PROGRESS_BAR = 3,
    ONLY_BOOK_PROGRESS_BAR = 4,
    CHAPTER_PROGRESS_BAR = 5,
    STATUS_BAR_MODE_COUNT
  };
  enum STATUS_BAR_PROGRESS_BAR {
    BOOK_PROGRESS = 0,
    CHAPTER_PROGRESS = 1,
    HIDE_PROGRESS = 2,
    STATUS_BAR_PROGRESS_BAR_COUNT
  };
  enum STATUS_BAR_PROGRESS_BAR_THICKNESS {
    PROGRESS_BAR_THIN = 0,
    PROGRESS_BAR_NORMAL = 1,
    PROGRESS_BAR_THICK = 2,
    STATUS_BAR_PROGRESS_BAR_THICKNESS_COUNT
  };
  enum STATUS_BAR_TITLE { BOOK_TITLE = 0, CHAPTER_TITLE = 1, HIDE_TITLE = 2, STATUS_BAR_TITLE_COUNT };
  enum STATUS_BAR_TIME_LEFT {
    TIME_LEFT_HIDE = 0,
    TIME_LEFT_CHAPTER = 1,
    TIME_LEFT_BOOK = 2,
    STATUS_BAR_TIME_LEFT_COUNT
  };
  // XTC pages are pre-rendered full-screen, so the bars are overlays and the
  // reader needs telling which to paint. BOTTOM/TOP predate the top bar: TOP
  // paints the *bottom* bar's elements along the top edge (kept so an existing
  // setting keeps looking the same). BOTH paints each bar where it belongs.
  enum XTC_STATUS_BAR_MODE {
    XTC_STATUS_BAR_HIDE = 0,
    XTC_STATUS_BAR_BOTTOM = 1,
    XTC_STATUS_BAR_TOP = 2,
    XTC_STATUS_BAR_BOTH = 3,
    XTC_STATUS_BAR_MODE_COUNT
  };
  // Where an element sits on a status bar: hidden, or in the Left / Middle /
  // Right cluster. Every element carries one of these per bar (statusBar*Pos
  // for the bottom bar, statusBarTop*Pos for the top bar), so the two bars are
  // laid out independently and the same element may appear on both.
  enum STATUS_BAR_POS : uint8_t {
    SB_POS_HIDE = 0,
    SB_POS_LEFT = 1,
    SB_POS_MIDDLE = 2,
    SB_POS_RIGHT = 3,
    STATUS_BAR_POS_COUNT
  };
  // The positionable status-bar elements, for the statusBarPos() lookups.
  enum STATUS_BAR_ELEMENT : uint8_t {
    SB_ELEM_BATTERY = 0,
    SB_ELEM_BOOK_TITLE,
    SB_ELEM_CHAPTER_TITLE,
    SB_ELEM_BOOK_PERCENT,
    SB_ELEM_CHAPTER_PAGE,
    SB_ELEM_BOOK_TIME_LEFT,
    SB_ELEM_CHAPTER_TIME_LEFT,
    SB_ELEM_CLOCK,
    SB_ELEM_BOOKMARK,
    SB_ELEM_BLUETOOTH,
    SB_ELEM_DATE,             // every bar (reader bars since 2026-11)
    SB_ELEM_CHAPTER_PERCENT,  // reader bars only: progress through this chapter
    STATUS_BAR_ELEMENT_COUNT
  };
  // The three configurable bars. BOTTOM and TOP are the reader's; HEADER is the
  // strip along the top of every non-reader screen ("Outside Reader"). The
  // values 0 / 1 match the older `bool topBar` lookups. Append only.
  enum STATUS_BAR_ID : uint8_t { SB_BAR_BOTTOM = 0, SB_BAR_TOP = 1, SB_BAR_HEADER = 2, STATUS_BAR_ID_COUNT };
  // Decimal places shown after a book-progress percentage: 10% / 10.1% / 10.12%.
  // The value doubles as the printf precision.
  enum STATUS_BAR_PERCENTAGE_FORMAT : uint8_t {
    PERCENTAGE_WHOLE = 0,
    PERCENTAGE_ONE_DECIMAL = 1,
    PERCENTAGE_TWO_DECIMALS = 2,
    STATUS_BAR_PERCENTAGE_FORMAT_COUNT
  };

  // How a bar's Battery element renders. One choice per bar. Persisted: append only.
  enum STATUS_BAR_BATTERY_STYLE : uint8_t {
    SB_BATTERY_ICON_AND_PERCENT = 0,
    SB_BATTERY_ICON_ONLY = 1,
    SB_BATTERY_PERCENT_ONLY = 2,
    STATUS_BAR_BATTERY_STYLE_COUNT
  };
  // How a reader bar lays its elements out. CLUSTERS is the classic Left /
  // Center / Right placement; the CENTER_* values draw every placed element as
  // one centred row (Left elements first, then Center, then Right) joined by
  // the named separator. One choice per bar. Persisted: append only.
  enum STATUS_BAR_LAYOUT : uint8_t {
    SB_LAYOUT_CLUSTERS = 0,
    SB_LAYOUT_CENTER_BULLET = 1,  // U+2022
    SB_LAYOUT_CENTER_DOT = 2,     // U+00B7
    SB_LAYOUT_CENTER_DASH = 3,    // U+2013
    SB_LAYOUT_CENTER_PIPE = 4,    // |
    STATUS_BAR_LAYOUT_COUNT
  };
  // Font of both reader status bars: Noto Sans 8 / Ubuntu 10 / Ubuntu 12, the
  // three UI fonts that are always resident. Persisted: append only.
  enum STATUS_BAR_TEXT_SIZE : uint8_t {
    SB_TEXT_SMALL = 0,
    SB_TEXT_MEDIUM = 1,
    SB_TEXT_LARGE = 2,
    STATUS_BAR_TEXT_SIZE_COUNT
  };

  enum ORIENTATION {
    PORTRAIT = 0,       // 480x800 logical coordinates (current default)
    LANDSCAPE_CW = 1,   // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    INVERTED = 2,       // 480x800 logical coordinates, inverted
    LANDSCAPE_CCW = 3,  // 800x480 logical coordinates, native panel orientation
    ORIENTATION_COUNT
  };

  // Front button layout options (legacy)
  // Default: Back, Confirm, Left, Right
  // Swapped: Left, Right, Back, Confirm
  enum FRONT_BUTTON_LAYOUT {
    BACK_CONFIRM_LEFT_RIGHT = 0,
    LEFT_RIGHT_BACK_CONFIRM = 1,
    LEFT_BACK_CONFIRM_RIGHT = 2,
    BACK_CONFIRM_RIGHT_LEFT = 3,
    FRONT_BUTTON_LAYOUT_COUNT
  };

  // Front button hardware identifiers (for remapping)
  enum FRONT_BUTTON_HARDWARE {
    FRONT_HW_BACK = 0,
    FRONT_HW_CONFIRM = 1,
    FRONT_HW_LEFT = 2,
    FRONT_HW_RIGHT = 3,
    FRONT_BUTTON_HARDWARE_COUNT
  };

  // Side button layout options
  // Default: Previous, Next
  // Swapped: Next, Previous
  enum SIDE_BUTTON_LAYOUT { PREV_NEXT = 0, NEXT_PREV = 1, SIDE_BUTTON_LAYOUT_COUNT };

  // X4 Pro reader screen tap zones: which axis the three zones are cut along.
  // SIDES splits the screen into left/middle/right columns (the original
  // layout); TOP_BOTTOM splits it into top/middle/bottom bands for a reader
  // whose hands rest at the bottom of the panel. The three action slots
  // (readerTap*/readerHold*) are the same either way -- see the note there.
  enum TAP_ZONE_LAYOUT { TAP_ZONES_SIDES = 0, TAP_ZONES_TOP_BOTTOM = 1, TAP_ZONE_LAYOUT_COUNT };

  // X4 Pro reading page: what a touch-and-hold does.
  //   SHORTCUT    the three per-zone actions (readerHold*) -- the original behaviour
  //   DICTIONARY  hold a word to look it up; keep the finger down and drag to
  //               extend to a phrase; lifting runs the lookup
  //   HIGHLIGHT   hold a word to anchor a clipping there; drag to extend; lifting
  //               after a drag saves it, exactly as a drag inside the selector does
  //   SELECT      hold a word to select it, drag to extend; lifting leaves the
  //               range with drag handles and a Look Up / Clip toolbar (CrossInk)
  //   LOOKUP_HIGHLIGHT  a TAP on a word looks it up; a hold works as HIGHLIGHT.
  //               Taps off the text (margins, blank space, images) and every tap
  //               while no dictionary is set still use the tap zones.
  //   ASK         hold a word, lift, and a small list asks: Look Up (when a
  //               dictionary is set), Clip, or Select Text (the toolbar). The
  //               pick then opens as the matching mode would (CrossInk a3ec3f4582).
  // Outside SHORTCUT the readerHold* values are ignored but kept as stored.
  // Persisted: append only, never renumber.
  enum READER_HOLD_MODE {
    READER_HOLD_SHORTCUT = 0,
    READER_HOLD_DICTIONARY = 1,
    READER_HOLD_HIGHLIGHT = 2,
    READER_HOLD_SELECT = 3,
    READER_HOLD_LOOKUP_HIGHLIGHT = 4,
    READER_HOLD_ASK = 5,
    READER_HOLD_MODE_COUNT
  };

  // Built-in font families: Bookerly only (every other family is an SD font named by
  // sdFontFamilyName). Persisted: a settings file from a build that still had Inter /
  // OpenDyslexic / Monospace at 1..3 falls back to Bookerly through the range check.
  enum FONT_FAMILY { BOOKERLY = 0, FONT_FAMILY_COUNT };
  static constexpr uint8_t BUILTIN_FONT_COUNT = FONT_FAMILY_COUNT;
  // Font size options: Bookerly 8/10/12/14 pt. An SD .cpfont family maps the four slots onto
  // its own sizes by rank; a vector font uses the same point sizes (SdCardFontSystem).
  enum FONT_SIZE { SMALL = 0, MEDIUM = 1, LARGE = 2, EXTRA_LARGE = 3, FONT_SIZE_COUNT };
  // Line spacing: distance between baselines as a percentage of the font size, CrossPoint
  // 2.0's 7-step table and numbering (JSON key "lineHeight"). Persisted: append only.
  // Builds before this stored Tight / Normal / Wide (0..2) under "lineSpacing"; those load
  // one step up (Tight -> +10%), CrossPoint's own migration of the same three values.
  enum LINE_COMPRESSION {
    LINE_SPACING_100 = 0,
    LINE_SPACING_110 = 1,
    LINE_SPACING_120 = 2,
    LINE_SPACING_130 = 3,
    LINE_SPACING_145 = 4,
    LINE_SPACING_160 = 5,
    LINE_SPACING_175 = 6,
    LINE_COMPRESSION_COUNT
  };
  static constexpr uint8_t LEGACY_LINE_SPACING_COUNT = 3;  // Tight / Normal / Wide
  enum PARAGRAPH_ALIGNMENT {
    JUSTIFIED = 0,
    LEFT_ALIGN = 1,
    CENTER_ALIGN = 2,
    RIGHT_ALIGN = 3,
    BOOK_STYLE = 4,
    PARAGRAPH_ALIGNMENT_COUNT
  };

  // Auto-sleep timeout options (in minutes). Indices match the Time to Sleep
  // labels and upstream CrossPoint / CrossInk's persisted "sleepTimeout".
  enum SLEEP_TIMEOUT {
    SLEEP_1_MIN = 0,
    SLEEP_5_MIN = 1,
    SLEEP_10_MIN = 2,
    SLEEP_15_MIN = 3,
    SLEEP_30_MIN = 4,
    SLEEP_TIMEOUT_COUNT
  };

  // E-ink refresh frequency (pages between full refreshes)
  enum REFRESH_FREQUENCY {
    REFRESH_1 = 0,
    REFRESH_5 = 1,
    REFRESH_10 = 2,
    REFRESH_15 = 3,
    REFRESH_30 = 4,
    REFRESH_FREQUENCY_COUNT
  };

  // Short power button press actions (reader scope only — outside the reader Power
  // short-press opens the sort menu unconditionally).
  enum SHORT_PWRBTN {
    PAGE_TURN = 0,
    SLEEP = 1,
    FORCE_REFRESH = 2,
    SHORT_PWRBTN_SYNC = 3,
    SHORT_PWRBTN_BOOKMARK = 4,
    SHORT_PWRBTN_COUNT
  };

  // Hide battery percentage
  enum HIDE_BATTERY_PERCENTAGE { HIDE_NEVER = 0, HIDE_READER = 1, HIDE_ALWAYS = 2, HIDE_BATTERY_PERCENTAGE_COUNT };

  // UI Theme. Values are persisted. LYRA_LIBRARY is retired (Library became a
  // home menu row on every theme) and loads as LYRA_3_COVERS; its number stays
  // reserved so the themes after it keep theirs across firmware versions.
  enum UI_THEME {
    CLASSIC = 0,
    LYRA = 1,
    LYRA_3_COVERS = 2,
    LYRA_LIBRARY = 3,
    LYRA_CAROUSEL = 4,
    DASHBOARD = 5,
    BOOKSHELF = 6,
    LICORICE = 7,
    BOOKFUSION = 8,
    UI_THEME_COUNT
  };

  // Image rendering in EPUB reader
  enum IMAGE_RENDERING { IMAGES_DISPLAY = 0, IMAGES_PLACEHOLDER = 1, IMAGES_SUPPRESS = 2, IMAGE_RENDERING_COUNT };
  enum FOOTNOTE_DISPLAY { FOOTNOTE_ON_PAGE = 0, FOOTNOTE_IN_MENU = 1, FOOTNOTE_DISPLAY_COUNT };

  // Dark mode (inverts entire UI except images)
  enum DARK_MODE { DARK_MODE_OFF = 0, DARK_MODE_ON = 1, DARK_MODE_COUNT };

  // "Browse Files" view mode
  enum FOLDER_VIEW {
    FOLDER_VIEW_FOLDERS = 0,
    FOLDER_VIEW_TAGS = 1,
    FOLDER_VIEW_AUTHORS = 2,
    FOLDER_VIEW_SERIES = 3,
    FOLDER_VIEW_COUNT
  };

  // Long press confirm button action
  enum LONG_PRESS_ACTION {
    LONG_PRESS_REFRESH = 0,
    LONG_PRESS_SYNC = 1,
    LONG_PRESS_NONE = 2,
    LONG_PRESS_BOOKMARK = 3,
    LONG_PRESS_PAGE_TURN = 4,
    LONG_PRESS_SLEEP = 5,
    LONG_PRESS_ACTION_COUNT
  };

  // Daily reading goal
  enum DAILY_GOAL {
    DAILY_GOAL_5_MIN = 0,
    DAILY_GOAL_10_MIN = 1,
    DAILY_GOAL_15_MIN = 2,
    DAILY_GOAL_30_MIN = 3,
    DAILY_GOAL_60_MIN = 4,
    DAILY_GOAL_COUNT
  };

  // Minimum session length before it counts toward stats
  enum MIN_SESSION { MIN_SESSION_1_MIN = 0, MIN_SESSION_3_MIN = 1, MIN_SESSION_5_MIN = 2, MIN_SESSION_COUNT };

  enum SEAMLESS_SLEEP_SCREEN {
    SEAMLESS_NEVER = 0,
    SEAMLESS_AFTER_TIMEOUT = 1,
    SEAMLESS_ALWAYS = 2,
    SEAMLESS_SLEEP_SCREEN_COUNT
  };

  // Folder a book is moved into once it's finished (see FinishedBookMover).
  enum FINISHED_BOOK_FOLDER {
    FINISHED_FOLDER_OFF = 0,
    FINISHED_FOLDER_READ = 1,
    FINISHED_FOLDER_COMPLETED = 2,
    FINISHED_BOOK_FOLDER_COUNT
  };

  // Where a BookFusion download is saved on the card: the folder and the file
  // name are chosen separately (BookFusionDownload::expectedFilename).
  enum BOOKFUSION_FOLDER : uint8_t {
    BF_FOLDER_ROOT = 0,               // "/"
    BF_FOLDER_AUTHOR = 1,             // "/Author/" (first author)
    BF_FOLDER_BOOKFUSION = 2,         // "/BookFusion/"
    BF_FOLDER_BOOKFUSION_AUTHOR = 3,  // "/BookFusion/Author/"
    BOOKFUSION_FOLDER_COUNT
  };
  enum BOOKFUSION_FILE_NAME : uint8_t {
    BF_NAME_TITLE_AUTHOR = 0,  // "Title - Author.epub"
    BF_NAME_TITLE = 1,         // "Title.epub"
    BOOKFUSION_FILE_NAME_COUNT
  };

  enum TILT_PAGE_TURN { TILT_OFF = 0, TILT_NORMAL = 1, TILT_NVERTED = 2, TILT_PAGE_TURN_COUNT };
  // Same numbering as CrossInk's tiltSensitivity and the HAL's
  // CrossPointTiltSensitivity, so the value is passed straight through.
  enum TILT_SENSITIVITY {
    TILT_SENSITIVITY_LOW = 0,
    TILT_SENSITIVITY_NORMAL = 1,
    TILT_SENSITIVITY_HIGH = 2,
    TILT_SENSITIVITY_COUNT
  };

  // Silent progress push while reading (BookFusion or KOReader). Percent modes
  // fire once the book progress has advanced that many percentage points since
  // the last successful push; ON_EXIT pushes once when leaving the book
  // instead. Only active when the boot NTP check succeeded — that's the
  // firmware's proof that WiFi works this session.
  //
  // There is deliberately no 1% option: the push has to release the chapter
  // layout and take the reader unresponsive for a few seconds (see
  // ProgressAutoSync.h), and on a large omnibus 1% can land every page or two.
  enum AUTOSYNC : uint8_t {
    AUTOSYNC_OFF = 0,
    AUTOSYNC_EVERY_CHAPTER = 1,
    AUTOSYNC_EVERY_5_PERCENT = 2,
    AUTOSYNC_EVERY_10_PERCENT = 3,
    AUTOSYNC_ON_EXIT = 4,
    AUTOSYNC_COUNT
  };

  // Reader button action — assignable to any button/press-type in the reader context.
  enum READER_ACTION : uint8_t {
    READER_ACTION_NONE = 0,
    READER_ACTION_PAGE_FORWARD = 1,
    READER_ACTION_PAGE_BACK = 2,
    READER_ACTION_SKIP_CHAPTER_FORWARD = 3,
    READER_ACTION_SKIP_CHAPTER_BACK = 4,
    READER_ACTION_OPEN_MENU = 5,
    READER_ACTION_GO_HOME = 6,
    READER_ACTION_FILE_BROWSER = 7,
    // 8 retired (was Sleep — the power long-press is hard-wired to it anyway).
    READER_ACTION_SYNC = 9,
    READER_ACTION_BOOKMARK = 10,
    READER_ACTION_FORCE_REFRESH = 11,
    READER_ACTION_DARK_MODE = 12,
    READER_ACTION_SCREENSHOT = 13,
    // 14 retired (was Mark Finished — still available as Mark as Read in the
    // Book Options popup).
    READER_ACTION_FOOTNOTES = 15,
    READER_ACTION_AUTO_PAGE_TURN = 16,
    READER_ACTION_READING_STATS = 17,
    READER_ACTION_BIONIC_READING = 18,
    READER_ACTION_BUTTON_HINTS = 19,
    READER_ACTION_ROTATE_SCREEN = 20,
    READER_ACTION_CREATE_CLIPPING = 21,
    READER_ACTION_TOGGLE_BLUETOOTH = 22,
    READER_ACTION_HIDE_STATUS_BAR = 23,
    READER_ACTION_DICTIONARY = 24,
    // 25 was READER_ACTION_HEAP_REPORT (the on-screen heap report), retired
    // 2026-09-24 in favour of the heaptrace build (docs/heap-trace.md). The
    // POWER + Confirm chord in main.cpp still takes a reading on any screen.
    // Light off, or back on at frontlightLastBrightness. Offered only on boards
    // with a frontlight (isUnavailableReaderAction).
    READER_ACTION_TOGGLE_FRONTLIGHT = 26,
    // Opens the chapter list straight from the page (EPUB contents, XTC
    // chapters) without going through the reader menu.
    READER_ACTION_SELECT_CHAPTER = 27,
    // Turns the page upside down: Portrait <-> Inverted, Landscape CW <-> CCW
    // (Rotate Screen cycles through all four instead). EPUB only, like Rotate.
    READER_ACTION_ROTATE_180 = 28,
    // Touch boards: pause / resume the page-turn taps and swipes (see
    // disablePageTurnGestures). Unavailable without a digitizer.
    READER_ACTION_TOGGLE_PAGE_TURN_GESTURES = 29,
    // Opens the light panel (brightness + warmth sliders, on/off) over the page.
    // Offered only on boards with a frontlight (isUnavailableReaderAction).
    READER_ACTION_LIGHT_PANEL = 30,
    // Deletes every clipping highlighted on the page being shown (after a
    // confirmation). Their BookFusion highlights and crosspoint-sync copies go
    // on the next sync. The button boards' way to delete a clip from the page;
    // touch boards can also hold on the highlight.
    READER_ACTION_DELETE_PAGE_CLIPPINGS = 31,
    // Opens the pictures on the page full screen, with zoom and pan (EpubImageViewerActivity).
    // The button boards' way in; touch boards can also tap the picture. EPUB only.
    READER_ACTION_VIEW_IMAGES = 32,
    // Straight-from-the-page shortcuts to reader menu rows, so a button,
    // tap zone or swipe can skip the menu. EPUB only; no-ops in XTC.
    READER_ACTION_BOOKMARK_LIST = 33,
    READER_ACTION_CLIPPING_LIST = 34,
    READER_ACTION_GO_TO_PERCENT = 35,
    READER_ACTION_FONT_LAYOUT = 36,
    READER_ACTION_COUNT
  };

  // Values 8, 14 and 25 were dropped from the picker but stay reserved so a
  // settings.json written by an older firmware keeps its numbering for every
  // other action. Never reuse them; a stored slot holding one is rewritten to
  // READER_ACTION_NONE by sanitizeReaderActions() on load.
  static constexpr bool isRetiredReaderAction(const uint8_t action) {
    return action == 8 || action == 14 || action == 25;
  }

  // Actions offered only while Dev Mode is on: they draw straight to the
  // framebuffer for diagnostics and do not belong in a reading session by
  // accident. A slot already holding one still shows up in the picker, so a
  // binding made in a Dev session can be seen and changed without turning Dev
  // Mode back on. Single predicate because the picker and the X3/X4 row cycling
  // both filter on it and must not drift.
  static constexpr bool isDeveloperReaderAction(const uint8_t action) { return action == READER_ACTION_SCREENSHOT; }

  // Actions this board has no hardware for. Filtered like the developer
  // actions: hidden from the picker unless a slot already holds one (a
  // settings.json carried over from another device), and a no-op when run.
  static bool isUnavailableReaderAction(uint8_t action);
  // Actions that get the reader out of the page: the book menu (whose rows
  // include Home) or straight out of the book.
  static constexpr bool isReaderEscapeAction(const uint8_t action) {
    return action == READER_ACTION_OPEN_MENU || action == READER_ACTION_GO_HOME || action == READER_ACTION_FILE_BROWSER;
  }
  // True when at least one reader control REACHABLE ON THIS BOARD (button,
  // tap zone, hold, home key or bottom-edge swipe, Power, a defined combo) is
  // bound to an escape action, so no mapping can trap the user inside a book.
  bool hasReaderEscape() const;
  // Restores an escape when hasReaderEscape() is false, on the control that is
  // always reachable on this board. Returns true when it changed a setting.
  bool ensureReaderEscape();
  // Actions that are a persistent on/off state the slide switch can SET rather
  // than flip. Frontlight, dark mode, status bar and page-turn gestures apply
  // from any screen (main.cpp handleSlideSwitch). Bluetooth (heap/radio policy)
  // and Auto Page Turn (reader-owned timer) only the EPUB reader can carry out,
  // so the reader applies those itself (EpubReaderActivity::applySlideSwitch).
  // Bionic Reading is left out: it repaginates the open chapter.
  static constexpr bool isSwitchableReaderAction(const uint8_t action) {
    return action == READER_ACTION_NONE || action == READER_ACTION_TOGGLE_FRONTLIGHT ||
           action == READER_ACTION_DARK_MODE || action == READER_ACTION_HIDE_STATUS_BAR ||
           action == READER_ACTION_TOGGLE_PAGE_TURN_GESTURES || action == READER_ACTION_TOGGLE_BLUETOOTH ||
           action == READER_ACTION_AUTO_PAGE_TURN;
  }
  // True for the switchable actions only the EPUB reader can carry out.
  static constexpr bool isReaderOnlySwitchAction(const uint8_t action) {
    return action == READER_ACTION_TOGGLE_BLUETOOTH || action == READER_ACTION_AUTO_PAGE_TURN;
  }

  // Reader button-hint bar mode. Cycles Off -> Short -> Long -> Front-only Short -> Front-only Long.
  // The FRONT_* modes show only the front-button bar (no side/power hints).
  enum BUTTON_HINTS_MODE : uint8_t {
    BUTTON_HINTS_OFF = 0,
    BUTTON_HINTS_SHORT = 1,
    BUTTON_HINTS_LONG = 2,
    BUTTON_HINTS_FRONT_SHORT = 3,
    BUTTON_HINTS_FRONT_LONG = 4,
    BUTTON_HINTS_MODE_COUNT
  };
  // True when the mode shows long-press labels.
  static constexpr bool buttonHintsLong(uint8_t m) { return m == BUTTON_HINTS_LONG || m == BUTTON_HINTS_FRONT_LONG; }
  // True when the mode shows only the front-button bar (no side/power hints).
  static constexpr bool buttonHintsFrontOnly(uint8_t m) {
    return m == BUTTON_HINTS_FRONT_SHORT || m == BUTTON_HINTS_FRONT_LONG;
  }

  // Frontlight (X4 Pro warm/cool PWM pair; single-channel on other frontlight
  // boards). Brightness 0-100% of total light output, 0 = off. Warmth 0-100%
  // splits that total between the cool and warm LED strings (0 = fully cool,
  // 100 = fully warm); ignored on single-channel boards.
  uint8_t frontlightBrightness = 0;
  uint8_t frontlightWarmth = 50;
  // Last non-zero brightness, which READER_ACTION_TOGGLE_FRONTLIGHT turns the
  // light back on at. Captured in saveToFile() because every brightness setter
  // (reader menu, Settings, web UI) ends in a save; mutable so that stays const.
  mutable uint8_t frontlightLastBrightness = 0;
  // Touch + frontlight boards, any screen: drag up/down along the left edge
  // to set brightness, along the right edge to set warmth (MappedInputManager::
  // edgeLightDrag, applied in main.cpp). Off by default: the edge bands overlap
  // the page-turn tap zones and vertical swipes. Present on every
  // build so settings.json round-trips; only touch + frontlight boards list it.
  uint8_t edgeLightGestures = 0;
  // Frontlight schedules ("night shift"): while the local clock is inside a
  // slot's window the light is switched to that slot's brightness/warmth, and
  // when the window ends it returns to whatever it was before. A window whose
  // end is at or before its start crosses midnight (21:00 -> 07:00). Fields
  // exist on every build so settings.json round-trips between devices; the UI
  // is only offered on frontlight boards. See util/FrontlightScheduler.h.
  static constexpr uint8_t FRONTLIGHT_SCHEDULE_SLOTS = 4;
  struct FrontlightSchedule {
    uint8_t enabled = 0;
    uint16_t startMinutes = 21 * 60;  // minutes since local midnight, 0-1439
    uint16_t endMinutes = 7 * 60;
    uint8_t brightness = 10;  // 0-100, same scale as frontlightBrightness
    uint8_t warmth = 80;      // 0-100, same scale as frontlightWarmth
    uint8_t darkMode = 0;     // 1 = force dark mode on inside the window
  };
  FrontlightSchedule frontlightSchedules[FRONTLIGHT_SCHEDULE_SLOTS];
  // Scheduler state. Persisted because deep sleep is a reboot on this hardware:
  // waking inside a window must not re-capture the schedule's own level as the
  // "previous" one, and waking after the window must still restore the
  // daytime level. 0 = no window active, otherwise slot index + 1.
  uint8_t frontlightScheduleActive = 0;
  uint8_t frontlightScheduleRestoreBrightness = 0;
  uint8_t frontlightScheduleRestoreWarmth = 50;
  uint8_t frontlightScheduleRestoreDarkMode = 0;
  // Orientation of the built-in sleep screen (themes carry their own).
  uint8_t sleepScreenOrientation = PORTRAIT;
  // The sleep screen: a theme folder under /sleep-themes/. Empty or missing
  // (not installed yet) shows the built-in logo screen, which "light" and
  // "dark" are the store's versions of, so the default needs no download.
  char sleepTheme[32] = "light";
  // Master switch for reading statistics. Off: no session is opened, so nothing
  // is recorded, saved or pushed (ReadingStatsStore::beginSession), and the
  // surfaces that would show a frozen "today" hide their stats. History is
  // kept. The reading-speed pace behind Time Left is independent of this.
  uint8_t trackReadingStats = 1;
  // Keep CrossInk's stats files (global_stats.bin, stats_v5.bin) in step, so a card
  // moved to CrossInk shows the history read here and its reading comes back. Off by
  // default: the copy costs ~500 ms of SD writes per stats save. When on it is written
  // at sleep, not on every save (ReadingStatsStore::flushCrossInkMirror).
  uint8_t crossInkStatsSync = 0;
  // Contact (e.g. phone number) for "if found" sleep themes (device.contact). Empty = unset.
  char returnContact[32] = "";
  // Status bar settings.
  // The legacy toggle/enum fields below (statusBar, statusBarChapterPageCount,
  // statusBarBookProgressPercentage, statusBarTitle, statusBarBattery,
  // statusBarTimeLeft) are retained for one-time migration only — the live
  // layout is driven by the per-element statusBar*Pos fields further down. See
  // migrateStatusBarPositions().
  uint8_t statusBar = FULL;
  uint8_t statusBarChapterPageCount = 1;
  uint8_t statusBarBookProgressPercentage = 1;
  uint8_t statusBarProgressBar = HIDE_PROGRESS;
  uint8_t statusBarProgressBarThickness = PROGRESS_BAR_NORMAL;
  // The top bar's own fill bar, drawn along the top edge above its text lane.
  uint8_t statusBarTopProgressBar = HIDE_PROGRESS;
  uint8_t statusBarTopProgressBarThickness = PROGRESS_BAR_NORMAL;
  // STATUS_BAR_PERCENTAGE_FORMAT, shared by both bars' Book Progress % element.
  uint8_t statusBarPercentageFormat = PERCENTAGE_WHOLE;
  uint8_t statusBarTitle = CHAPTER_TITLE;
  uint8_t statusBarBattery = 1;
  uint8_t statusBarTimeLeft = TIME_LEFT_HIDE;
  uint8_t xtcStatusBarMode = XTC_STATUS_BAR_HIDE;
  // Bottom bar: per-element cluster positions (STATUS_BAR_POS). Defaults
  // reproduce the classic layout: battery + bookmark on the left, chapter title
  // centred, chapter page count and book percentage on the right.
  uint8_t statusBarBatteryPos = SB_POS_LEFT;
  uint8_t statusBarBookTitlePos = SB_POS_HIDE;
  uint8_t statusBarChapterTitlePos = SB_POS_HIDE;
  uint8_t statusBarBookPercentPos = SB_POS_RIGHT;
  uint8_t statusBarChapterPagePos = SB_POS_HIDE;
  uint8_t statusBarBookTimeLeftPos = SB_POS_HIDE;
  uint8_t statusBarChapterTimeLeftPos = SB_POS_HIDE;
  uint8_t statusBarClockPos = SB_POS_HIDE;
  // Bookmark indicator: shows only on pages that carry a bookmark.
  uint8_t statusBarBookmarkPos = SB_POS_LEFT;
  // Bluetooth remote state: reports Down (stack off) / Up (on, no remote linked)
  // / Connected. Hidden by default — opt-in for page-turner users.
  uint8_t statusBarBluetoothPos = SB_POS_HIDE;
  // Chapter progress % and the date, both opt-in.
  uint8_t statusBarChapterPercentPos = SB_POS_HIDE;
  uint8_t statusBarDatePos = SB_POS_HIDE;
  // Top bar: the same elements, placed independently. Empty by default so the
  // top strip is only reserved once something is put there.
  uint8_t statusBarTopBatteryPos = SB_POS_HIDE;
  uint8_t statusBarTopBookTitlePos = SB_POS_HIDE;
  uint8_t statusBarTopChapterTitlePos = SB_POS_HIDE;
  uint8_t statusBarTopBookPercentPos = SB_POS_HIDE;
  uint8_t statusBarTopChapterPagePos = SB_POS_HIDE;
  uint8_t statusBarTopBookTimeLeftPos = SB_POS_HIDE;
  uint8_t statusBarTopChapterTimeLeftPos = SB_POS_HIDE;
  uint8_t statusBarTopClockPos = SB_POS_HIDE;
  uint8_t statusBarTopBookmarkPos = SB_POS_HIDE;
  uint8_t statusBarTopBluetoothPos = SB_POS_HIDE;
  uint8_t statusBarTopChapterPercentPos = SB_POS_HIDE;
  uint8_t statusBarTopDatePos = SB_POS_HIDE;
  // Battery element style per bar (STATUS_BAR_BATTERY_STYLE). These replace the
  // global Hide Battery % setting: a file without them is migrated from it on
  // load (migrateStatusBarBatteryStyles), so existing screens do not change.
  uint8_t statusBarBatteryStyle = SB_BATTERY_ICON_AND_PERCENT;
  uint8_t statusBarTopBatteryStyle = SB_BATTERY_ICON_AND_PERCENT;
  // Per-bar STATUS_BAR_LAYOUT (Center Status Bar + its separator).
  uint8_t statusBarLayout = SB_LAYOUT_CLUSTERS;
  uint8_t statusBarTopLayout = SB_LAYOUT_CLUSTERS;
  // Outside Reader bar: the strip the themes draw along the top of every
  // non-reader screen. Its own position set, parallel to the two reader bars,
  // for the elements that make sense without a book (no Bluetooth: the remote
  // link only exists inside the reader). Defaults are the classic
  // header: date on the left, battery on the right. Persisted by hand in
  // JsonSettingsIO (not in the resident SettingsList).
  uint8_t statusBarHeaderDatePos = SB_POS_LEFT;
  uint8_t statusBarHeaderClockPos = SB_POS_HIDE;
  uint8_t statusBarHeaderBatteryPos = SB_POS_RIGHT;
  uint8_t statusBarHeaderBatteryStyle = SB_BATTERY_ICON_AND_PERCENT;
  // Text size of both reader status bars (STATUS_BAR_TEXT_SIZE). Feeds
  // UITheme::getStatusBarHeight(), so a change moves the reader viewport and
  // the section caches rebuild through their viewport-size header check.
  uint8_t statusBarTextSize = SB_TEXT_SMALL;
  // Master hide toggled by READER_ACTION_HIDE_STATUS_BAR. Layout still reserves
  // the bar's strip so the section cache stays valid; readers skip drawing the
  // bar and the EPUB reader re-centres the page in the freed space at draw time.
  uint8_t statusBarHidden = 0;
  // Extra empty pixels reserved above the status bar (between body text and the
  // bar). 0 = classic layout; capped at STATUS_BAR_TOP_MARGIN_MAX.
  static constexpr uint8_t STATUS_BAR_TOP_MARGIN_MAX = 20;
  static constexpr uint8_t STATUS_BAR_TOP_MARGIN_STEP = 4;

  // Every reader-menu row visible, including bits no row has claimed yet.
  static constexpr uint32_t READER_MENU_VISIBLE_ALL = 0xFFFFFFFFu;
  // Fresh-install default: every row except Footnotes (1), Button Hints (3),
  // Frontlight Brightness (5), Frontlight Warmth (6), Show Page QR (19), Nearby
  // Position Sync (20), Book Settings (26) and Go to Page (27). Bit numbers are
  // ReaderMenuVisibility::kRows' (static_assert there). Unclaimed bits stay set
  // so a row added later still shows without a migration. Upgraded files keep
  // whatever mask they carry; Show All still sets READER_MENU_VISIBLE_ALL.
  static constexpr uint32_t READER_MENU_VISIBLE_DEFAULT =
      READER_MENU_VISIBLE_ALL &
      ~((1u << 1) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 19) | (1u << 20) | (1u << 26) | (1u << 27));
  // Info lines under the reader menu's title and chapter (readerMenuInfo bits).
  enum READER_MENU_INFO : uint8_t {
    READER_MENU_INFO_PROGRESS = 1u << 0,   // chapter pages and book %
    READER_MENU_INFO_LAST_SYNC = 1u << 1,  // this book's last BookFusion / KOReader sync
    READER_MENU_INFO_CLOCK = 1u << 2,      // time and date
    READER_MENU_INFO_GOAL = 1u << 3,       // today's reading against the daily goal
    READER_MENU_INFO_CHAPTER = 1u << 4,    // the chapter title
    READER_MENU_INFO_TIME_LEFT = 1u << 5,  // time left in the chapter and the book
    READER_MENU_INFO_SPEED = 1u << 6,      // reading speed (seconds per page)
  };
  // Everything but the clock: what the menu showed before the lines were optional.
  static constexpr uint8_t READER_MENU_INFO_DEFAULT = READER_MENU_INFO_CHAPTER | READER_MENU_INFO_PROGRESS |
                                                      READER_MENU_INFO_TIME_LEFT | READER_MENU_INFO_SPEED |
                                                      READER_MENU_INFO_LAST_SYNC | READER_MENU_INFO_GOAL;
  uint8_t statusBarTopMargin = 0;
  // Clock display in status bar (X3 only, requires DS3231 RTC)
  uint8_t statusBarClock = 0;
  // RETIRED: superseded by statusBarHeaderClockPos (the Outside Reader bar).
  // Read once to migrate an older file, and written back mirrored from the new
  // field so settings.json still makes sense to older firmware.
  uint8_t showClockOutsideReader = 0;
  // RETIRED, kept so settings.json round-trips to older firmware and so an
  // un-migrated file still resolves to the same local time: the status-bar
  // clock's UTC offset in quarter-hour steps, biased by 48 (48 = UTC+0,
  // 0 = UTC-12:00, 104 = UTC+14:00). Read only by TimeZoneRegistry::resolve().
  uint8_t clockUtcOffsetQ = 48;
  // Time zone for every clock on the device: an index into TimeZoneRegistry's
  // table, or 255 (TimeZoneRegistry::NOT_CHOSEN) to derive it from the retired
  // clockUtcOffsetQ / timeZonePreset. Applied via TimeUtils::configureTimezone().
  uint8_t clockTimezone = 255;
  // Daylight saving (TimeZoneRegistry::DstMode): 0 = follow the zone's rule,
  // 1 = forced on (standard + 1h), 2 = forced off (standard time all year).
  uint8_t clockDst = 0;
  // Numeric date order everywhere a date is printed as digits (status bar,
  // stats, Set Date): 0 = day/month/year (default), 1 = month/day/year (US).
  enum DATE_FORMAT : uint8_t { DATE_DAY_MONTH = 0, DATE_MONTH_DAY = 1 };
  uint8_t dateFormat = DATE_DAY_MONTH;
  bool monthFirst() const { return dateFormat == DATE_MONTH_DAY; }
  // Clock display format: 0 = 24-hour, 1 = 12-hour
  uint8_t clockFormat = 0;
  // Set once an NTP sync succeeds. Used to skip re-syncing on every WiFi connect.
  // Resetting to 0 (e.g. via the web UI) forces a re-sync on next WiFi connect.
  uint8_t clockHasBeenSynced = 0;
  uint16_t readingSpeedSecondsPerPage = 0;  // 0 = uncalibrated; updated by EMA on each page turn
  // Text rendering settings
  uint8_t extraParagraphSpacing = 1;
  uint8_t textAntiAliasing = 1;
  // Text Darkness (textDarkness::NORMAL / DARK / DARKER in lib/GfxRenderer):
  // render-time remap of anti-aliased edge tones, no effect on layout or the
  // caches. Same key and numbering as CrossInk's.
  uint8_t textDarkness = 0;
  // Picco SE0400NQW47: book pages through the panel's 16-level path (TrueType
  // fonts keep 16 coverage levels). Present on every build so settings.json
  // round-trips; only the Picco lists it.
  uint8_t textGray16 = 0;
  // Short power button click behaviour (reader scope only)
  uint8_t shortPwrBtn = PAGE_TURN;
  // Last-chosen sort order in list activities (Library / Recents / FileBrowser).
  // Stored as a SortMode value; defaults to AlphabeticAsc on first run.
  uint8_t sortMode = 0;
  // Last-chosen sort order in the grouped (Tags/Authors/Series) browse view. Kept separate
  // from `sortMode` because the grouped view offers a different mode set and Series defaults
  // to series order. Sentinel 0xFF = "unset" → GroupBrowserActivity picks the per-mode
  // default (Series order for Series, else Name A-Z). Any real SortMode overrides it.
  uint8_t groupSortMode = 0xFF;
  // EPUB reading orientation settings
  // 0 = portrait (default), 1 = landscape clockwise, 2 = inverted, 3 = landscape counter-clockwise
  uint8_t orientation = PORTRAIT;
  // Button layouts (front layout retained for migration only)
  uint8_t frontButtonLayout = BACK_CONFIRM_LEFT_RIGHT;
  uint8_t sideButtonLayout = PREV_NEXT;
  uint8_t frontButtonFollowOrientation = 0;
  // Front button remap (logical -> hardware)
  // Used by MappedInputManager to translate logical buttons into physical front buttons.
  uint8_t frontButtonBack = FRONT_HW_BACK;
  uint8_t frontButtonConfirm = FRONT_HW_CONFIRM;
  uint8_t frontButtonLeft = FRONT_HW_LEFT;
  uint8_t frontButtonRight = FRONT_HW_RIGHT;
  // Reader font settings
  uint8_t fontFamily = BOOKERLY;
  // SD card font family name. Non-empty value overrides fontFamily.
  char sdFontFamilyName[32] = "";

  // Folder name under /dictionaries (or /.dictionaries) holding the StarDict
  // dictionary used for reader lookups; empty disables lookups. Stored by name
  // rather than by index so adding or removing a dictionary folder cannot
  // silently repoint the setting at a different one.
  char dictionaryName[32] = "";
  // How a looked-up word reaches the Vocabulary list (Clippings > Vocabulary):
  // Manual = the definition screen offers Save; Automatic = every definition
  // opened is saved (no duplicates). Off the reader's hot path: one SD append.
  enum VOCAB_SAVE_MODE : uint8_t { VOCAB_SAVE_MANUAL = 0, VOCAB_SAVE_AUTO = 1, VOCAB_SAVE_MODE_COUNT };
  uint8_t vocabSaveMode = VOCAB_SAVE_MANUAL;
  // SD font resolver: returns the font ID for (sdFontFamilyName, fontSize), or 0 if not loaded.
  // Set by SdCardFontSystem::begin() so getReaderFontId() can route to SD fonts without
  // a hard link from CrossPointSettings (which is also built into web/tests).
  int (*sdFontIdResolver)(void* ctx, const char* familyName, uint8_t fontSizeEnum) = nullptr;
  // Fills the loaded SD family's size ladder (font ids + point sizes, smallest first, unused
  // slots 0) for headings and CSS font-size. Set by SdCardFontSystem, like sdFontIdResolver.
  void (*sdFontLadderResolver)(void* ctx, int* fontIds, uint8_t* points) = nullptr;
  void* sdFontResolverCtx = nullptr;
  uint8_t fontSize = MEDIUM;
  uint8_t lineSpacing = LINE_SPACING_120;
  // Gap between words as a percentage of the font's own space advance. 100 = the font's
  // spacing, i.e. the layout every book had before this setting existed.
  static constexpr uint8_t WORD_SPACING_MIN = 50;
  static constexpr uint8_t WORD_SPACING_MAX = 200;
  static constexpr uint8_t WORD_SPACING_STEP = 25;
  uint8_t wordSpacing = 100;
  // Letter spacing as an index into half-pixel steps: 0..6 means -1.5 .. +1.5 px, so the
  // default CHARACTER_SPACING_ZERO is "none". Persisted, so the mapping must not move.
  static constexpr uint8_t CHARACTER_SPACING_ZERO = 3;
  static constexpr uint8_t CHARACTER_SPACING_COUNT = 7;
  uint8_t characterSpacing = CHARACTER_SPACING_ZERO;
  // First-line paragraph indent, a TextLayoutOptions::PARAGRAPH_INDENT_* value: 0 = the
  // book's own indent (the layout before this setting existed), 1 = none, 2..5 = 1..4
  // word spaces. Persisted, so the mapping must not move.
  uint8_t paragraphIndent = TextLayoutOptions::PARAGRAPH_INDENT_BOOK;
  uint8_t paragraphAlignment = JUSTIFIED;
  // Auto-sleep timeout setting (default 10 minutes)
  uint8_t sleepTimeout = SLEEP_10_MIN;
  // WiFi transmit power ceiling. ESP-IDF's unit is quarter-dBm: 60 = 15 dBm,
  // 34 = 8.5 dBm, 20 = 5 dBm, 8 = 2 dBm; 0 leaves the driver ceiling alone.
  // Same rungs as CrossInk.
  static constexpr uint8_t WIFI_TX_POWER_DEFAULT = 0;
  static constexpr uint8_t WIFI_TX_POWER_LEVELS[] = {0, 60, 34, 20, 8};
  static constexpr uint8_t WIFI_TX_POWER_COUNT = sizeof(WIFI_TX_POWER_LEVELS) / sizeof(WIFI_TX_POWER_LEVELS[0]);
  // Index into WIFI_TX_POWER_LEVELS (0 = the radio's default). Applied by the
  // esp_wifi_start linker wrap (src/platform/WifiTransmitPower.cpp) on every
  // WiFi start, so a change takes effect the next time the radio comes up.
  // Lower power shortens range but trims the transmit current spikes.
  uint8_t wifiTransmitPower = WIFI_TX_POWER_DEFAULT;
  // Silent NTP attempt against the last-used network on every boot (and every
  // wake, since deep sleep reboots). 1 = on (default). Off skips the ~40KB WiFi
  // stack and radio time during the first seconds after boot; the clock then
  // stays unset until WiFi is used for something else, so the date reads "?"
  // and reading recorded in between lands on the last known day.
  uint8_t bootClockSync = 1;
  // Boot logo on a wake that resumes the book. 0 = off (default): main.cpp's
  // silentReaderResume paints nothing before the page, which takes the first refresh.
  // On (Dev tab) paints the logo first and the page pays a second full refresh after
  // it -- 1.7 to 1.8 s on every board measured on 2026-12-01.
  uint8_t bootSplashOnWake = 0;
  // Sleep-screen cover at the panel's 16 levels where the panel has them (Picco,
  // UC8179 X4 Pro; SleepGray16). 1 = on (default). Off keeps the 4-shade cover, whose
  // wake owes the panel nothing (~1.5 s less on the first page's base frame). Present
  // on every build so settings.json round-trips; only 16-level boards list it.
  uint8_t gray16SleepCover = 1;
  // E-ink refresh frequency (default 15 pages)
  uint8_t refreshFrequency = REFRESH_15;
  uint8_t hyphenationEnabled = 0;

  // Reader screen margin settings
  uint8_t screenMargin = 5;
  // OPDS browser settings
  char opdsServerUrl[128] = "";
  char opdsUsername[64] = "";
  char opdsPassword[64] = "";
  // Shared OPDS download folder, normalised ("/Books"); empty = SD root. A
  // catalog can override it (OpdsServer::downloadFolder). Upstream's key.
  char opdsDownloadFolder[64] = "";
  // Save an OPDS download under the name the server sends (Content-Disposition)
  // instead of "Author - Title.epub". Falls back to the generated name when the
  // server sends none or the name is not safe on FAT.
  uint8_t opdsUseServerFilename = 0;
  // RETIRED: superseded by the three per-bar battery styles. Read once to
  // migrate an older file, and written back mirrored from them (see
  // legacyHideBatteryPercentage) for older firmware. Never renumber.
  uint8_t hideBatteryPercentage = HIDE_NEVER;
  // Long-press chapter skip on side buttons
  uint8_t longPressChapterSkip = 1;
  // UI Theme
  uint8_t uiTheme = LYRA;
  // Sunlight fading compensation
  uint8_t fadingFix = 0;
  // Use book's embedded CSS styles for EPUB rendering (1 = enabled, 0 = disabled)
  uint8_t embeddedStyle = 0;
  // Show hidden files/directories (starting with '.') in the file browser (0 = hidden, 1 = show)
  uint8_t showHiddenFiles = 0;
  // Move a book to /Read or /Completed when a reading session finishes it (FINISHED_BOOK_FOLDER)
  uint8_t finishedBookFolder = FINISHED_FOLDER_OFF;
  // Folder and file name for BookFusion downloads (BOOKFUSION_FOLDER / BOOKFUSION_FILE_NAME)
  uint8_t bookfusionFolder = BF_FOLDER_ROOT;
  uint8_t bookfusionFileName = BF_NAME_TITLE_AUTHOR;
  // BookFusion push extras: clippings go up as highlights, and the unsent
  // reading-time delta is tracked. Off keeps either on the device only.
  uint8_t bookfusionSyncHighlights = 1;
  uint8_t bookfusionSyncReadingTime = 1;
  // Sync on Open for BookFusion-linked books (the KOReader / CrossPoint Sync
  // switch lives in koreader.json): show the saved page, then offer the
  // server's position when it is newer. See EpubReaderActivity::runOpenPull.
  uint8_t bookfusionSyncOnOpen = 0;
  // BLE bonded remote identity, so the firmware can auto-reconnect after reboot
  char bleBondedDeviceAddr[18] = "";
  char bleBondedDeviceName[32] = "";
  uint8_t bleBondedDeviceAddrType = 0;
  // Learned two-button mapping for the bonded remote: the HID report byte index
  // and value that identify each button's press (see BluetoothHIDManager's
  // structural press detector). Index 0xFF = unmapped, meaning every press pages
  // forward. Taught by the mapping wizard in Bluetooth settings.
  uint8_t bleBackSigIndex = 0xFF;
  uint8_t bleBackSigValue = 0;
  uint8_t bleFwdSigIndex = 0xFF;
  uint8_t bleFwdSigValue = 0;
  // NOTE: the user's standing "I am using a remote" intent is deliberately NOT a
  // setting. Bluetooth is off on every boot and every wake from sleep; the intent
  // lives only in BluetoothHIDManager's RAM for the current session.
  // "Browse Files" view: FOLDERS = the SD directory tree (default), TAGS = whole-library
  // tag folders (each book tag presented as a folder).
  uint8_t folderView = FOLDER_VIEW_FOLDERS;
  // Developer mode: surfaces testing-only book actions (Reset Progress, Delete Book
  // Cache, Regenerate Cover) in the book context menus. Off by default.
  uint8_t devMode = 0;
  // Pre-release OTA channel (Dev tab). Off = "Check for updates" reads
  // /releases/latest, which GitHub defines to skip prereleases. On = it reads
  // the release list and offers the newest entry carrying this build's asset,
  // beta/rc included. Only OtaUpdater reads this; the field exists on every
  // build so settings.json round-trips.
  uint8_t allowPreReleases = 0;
  // Library backing store (Dev tab). On = the Library and the Tags/Authors/Series
  // browser read the CLX1 index (/.crosspoint/library.clx, lib/LibraryIndex):
  // titles, authors, tags and sort orders come from one file by seeks, with no
  // per-book strings held in RAM. Off = the original in-RAM path list and
  // per-book book.bin reads. Any index failure falls back to that path anyway;
  // the switch exists so the old behaviour can be compared on hardware.
  uint8_t libraryUseIndex = 1;
  // Library: leave finished books (completed in the reader, or set to 100% by
  // "Mark as Read") out of the grid. They stay on the card and in the file
  // browser. Off by default.
  uint8_t libraryHideFinished = 0;
  // SD-card plugins master switch (upstream CrossPoint #3877, same key and
  // meaning). Off on a fresh install; a settings file without the key gets it
  // switched on when plugin folders are already on the card (JsonSettingsIO),
  // so an upgrade never silently disables an existing setup. Off hides every
  // plugin (discovery, the web host endpoints, events) without touching the
  // files. Exists on every build so settings.json round-trips; the UI only on
  // the boards that build plugins (CROSSPOINT_SD_PLUGINS).
  uint8_t pluginsEnabled = 0;
  // 1 = the Plugins list no longer offers to install the Plugin Hub (the user
  // held the row and hid it). Same key and meaning as upstream CrossPoint's;
  // persisted on every build, with no Settings row of its own.
  uint8_t pluginHubPromptHidden = 0;
  // Full Touch (X4 Pro): taps hit-test the drawn UI directly (tap a row to
  // select and activate it) and every screen draws the tappable action bar. No
  // longer a choice -- the X4 Pro has no front buttons, so it is always on
  // there, and always off on the button boards (whose layouts must not reserve
  // the bar). Compile-time so a settings.json carried between devices cannot
  // switch it; the old "fullTouchUi" key is ignored on load.
#if FREEINK_CAP_TOUCH
  static constexpr bool FULL_TOUCH_UI = true;
#else
  static constexpr bool FULL_TOUCH_UI = false;
#endif
  // Yolo Selection (Full Touch only): a single tap activates the row/tile/option
  // under the finger instead of the default two-tap model (first tap moves the
  // cursor, second tap on the selected item activates). Read only through
  // TouchListNav::tapActivates().
  uint8_t yoloSelection = 0;
  // Image rendering mode in EPUB reader
  uint8_t imageRendering = IMAGES_DISPLAY;
  // Book images in four gray levels (1, the default) or dithered to pure black and
  // white (0). Off skips the grayscale passes and their extra panel refresh on
  // every image page. Drawing only: the image and section caches are the same
  // either way. Per-book overridable (BookSettings).
  uint8_t imageGrayscale = 1;
  // Footnote display mode (0 = render at bottom of page, 1 = show in popup menu)
  uint8_t footnoteDisplay = FOOTNOTE_ON_PAGE;
  // Bionic Reading: bold the first ~43% of each word's letters to guide the eye (0 = off, 1 = on)
  uint8_t bionicReading = 0;
  // Reading guide lines (READING_GUIDE_LINES): a dotted overlay that leads the eye along
  // (under each text line) or across (two column rules at thirds) the page. Drawing only --
  // the section cache and pagination are identical either way, so changing it never reflows.
  enum READING_GUIDE_LINES : uint8_t { GUIDE_LINES_OFF = 0, GUIDE_LINES_UNDER = 1, GUIDE_LINES_COLUMNS = 2 };
  uint8_t readingGuideLines = GUIDE_LINES_OFF;
  // Reader button-hint bar mode (BUTTON_HINTS_MODE): Off / Short-press / Long-press labels.
  // Reserves layout space, so changing it reflows the current chapter. Reader-only.
  uint8_t showButtonHints = BUTTON_HINTS_OFF;
  // Reader-menu entry visibility: one bit per row, 1 = shown. Bit positions are
  // owned by ReaderMenuVisibility::kRows and are PERSISTED -- never renumber
  // them. Defaulting every bit (not just the assigned ones) means a row added in
  // a later firmware shows up without a migration.
  uint32_t readerMenuVisible = READER_MENU_VISIBLE_DEFAULT;
  // Which info lines the reader menu shows (READER_MENU_INFO bits). Managed by
  // ReaderMenuSettingsActivity alongside the row visibility.
  uint8_t readerMenuInfo = READER_MENU_INFO_DEFAULT;
  // Silent background progress sync while reading (AUTOSYNC enum).
  uint8_t autosyncMode = AUTOSYNC_OFF;
  // Long press confirm button action (0 = refresh, 1 = sync, 2 = none, 3 = bookmark)
  uint8_t longPressAction = LONG_PRESS_REFRESH;
  // Dark mode (inverts entire UI except images)
  uint8_t darkMode = DARK_MODE_OFF;
  // Daily reading goal (index into DAILY_GOAL enum; default 30 min)
  uint8_t dailyReadingGoal = DAILY_GOAL_30_MIN;
  // Minimum reading session length before it counts toward stats (index into MIN_SESSION enum; default 3 min)
  uint8_t minSessionMinutes = MIN_SESSION_3_MIN;
  // RETIRED, kept for the same reasons as clockUtcOffsetQ: index into the old
  // 29-zone list. Superseded by clockTimezone.
  uint8_t timeZonePreset = 0;
  // Seamless sleep: keep current content visible with moon icon instead of showing sleep screen
  uint8_t seamlessSleepScreen = SEAMLESS_NEVER;
  // Full refresh before sleep: show "Entering sleep" on a full (GC) flash that
  // scrubs reading residue before the sleep screen paints. Off: no popup, the
  // sleep screen's own full refresh is the only one (about a second faster).
  uint8_t sleepFullRefresh = 0;
  // Tilt-based page turning (X3 only — requires QMI8658 IMU)
  uint8_t tiltPageTurn = TILT_OFF;
  // Tilt "Next Page Only": either tilt direction advances, so the device can be
  // flicked one way without paging back by accident. Same key as CrossInk's.
  uint8_t tiltNextPageOnly = 0;
  // How hard a flick must be to turn a page (TILT_SENSITIVITY); Normal keeps
  // the board's original threshold. Same key and numbering as CrossInk's.
  uint8_t tiltSensitivity = TILT_SENSITIVITY_NORMAL;
  // Page-turn gestures paused by READER_ACTION_TOGGLE_PAGE_TURN_GESTURES: on the
  // reading page, tap zones bound to Next/Previous Page and the vertical
  // (page-turn) swipes do nothing. Menus, the Back swipe, holds, the home key
  // and tap zones bound to anything else keep working. Persisted, like
  // CrossInk's key of the same name, so a pause survives sleep.
  uint8_t disablePageTurnGestures = 0;
  // What the Picco's slide switch controls, as a READER_ACTION_* restricted to
  // isSwitchableReaderAction(): the switch's position SETS that function's state
  // (on = the action's thing is on), at boot and on each move (main.cpp
  // handleSlideSwitch). Remapped in Reader Controls. Present on every build so
  // settings.json round-trips; only the Picco shows it. Deliberately not
  // upstream's "slideSwitchAction" key, whose 0/1/2 values are not reader actions.
  uint8_t readerSlideSwitch = READER_ACTION_TOGGLE_FRONTLIGHT;
  // Last auto page-turn option started from the reader menu (menu index:
  // 1 = Auto from reading speed, 2+ = fixed durations; 0 = none yet). The slide
  // switch, bound to Auto Page Turn, restarts at this speed. Written only when
  // it changes (EpubReaderActivity's reader-menu result handler).
  uint8_t autoPageTurnLast = 0;

  // Per-button reader actions (short and long press for each logical button).
  // Defaults match legacy hard-coded behaviour so existing users see no change.
  uint8_t readerShortPressBack = READER_ACTION_GO_HOME;
  uint8_t readerLongPressBack = READER_ACTION_FILE_BROWSER;
  uint8_t readerShortPressConfirm = READER_ACTION_OPEN_MENU;
  uint8_t readerLongPressConfirm = READER_ACTION_FORCE_REFRESH;
  uint8_t readerShortPressLeft = READER_ACTION_PAGE_BACK;
  uint8_t readerLongPressLeft = READER_ACTION_NONE;
  uint8_t readerShortPressRight = READER_ACTION_PAGE_FORWARD;
  uint8_t readerLongPressRight = READER_ACTION_NONE;
  uint8_t readerShortPressSideUp = READER_ACTION_PAGE_BACK;
  uint8_t readerLongPressSideUp = READER_ACTION_SKIP_CHAPTER_BACK;
  uint8_t readerShortPressSideDown = READER_ACTION_PAGE_FORWARD;
  uint8_t readerLongPressSideDown = READER_ACTION_SKIP_CHAPTER_FORWARD;
#if FREEINK_DEVICE_PICCO
  // No home key and no front buttons: a Power tap opens the book menu, the way
  // out of a book (its Home row) and to everything else.
  static constexpr uint8_t DEFAULT_READER_SHORT_PRESS_POWER = READER_ACTION_OPEN_MENU;
#else
  static constexpr uint8_t DEFAULT_READER_SHORT_PRESS_POWER = READER_ACTION_SYNC;
#endif
  uint8_t readerShortPressPower = DEFAULT_READER_SHORT_PRESS_POWER;
  // X4 Pro touch: screen tap zones (thirds of the screen) and the capacitive
  // home key. Fields exist on every build for settings.json round-trip; only
  // the X4 Pro reader dispatches them.
  //
  // The Left/Right names follow readerTapZoneLayout's SIDES layout. Under
  // TAP_ZONES_TOP_BOTTOM the same two slots become the TOP and BOTTOM bands
  // (Left = top, Right = bottom), so the defaults still read "back before,
  // forward after" and switching layout never silently rebinds an action.
  uint8_t readerTapLeft = READER_ACTION_PAGE_BACK;
  uint8_t readerTapMiddle = READER_ACTION_OPEN_MENU;
  uint8_t readerTapRight = READER_ACTION_PAGE_FORWARD;
  // Touch hold (long-press) zone actions. Default Clip everywhere so the
  // historical "hold anywhere starts a clipping" gesture is preserved.
  uint8_t readerHoldLeft = READER_ACTION_CREATE_CLIPPING;
  uint8_t readerHoldMiddle = READER_ACTION_CREATE_CLIPPING;
  uint8_t readerHoldRight = READER_ACTION_CREATE_CLIPPING;
  // READER_HOLD_MODE: whether the three slots above apply at all.
  uint8_t readerHoldMode = READER_HOLD_LOOKUP_HIGHLIGHT;
  // The Hold Action (a word gesture, never Shortcut) a hold goes back to when
  // Hold Zones is switched off; remembered while the
  // zones' own hold actions are in use (readerHoldMode == Shortcut).
  uint8_t readerHoldWordMode = READER_HOLD_LOOKUP_HIGHLIGHT;
  // Hold Zones: on, a hold runs its zone's own action.
  bool holdZonesOn() const { return readerHoldMode == READER_HOLD_SHORTCUT; }
  uint8_t holdWordMode() const {
    const uint8_t mode = holdZonesOn() ? readerHoldWordMode : readerHoldMode;
    return mode > READER_HOLD_SHORTCUT && mode < READER_HOLD_MODE_COUNT
               ? mode
               : static_cast<uint8_t>(READER_HOLD_LOOKUP_HIGHLIGHT);
  }
  void setHoldZones(const bool on) {
    if (on == holdZonesOn()) return;
    if (on) {
      readerHoldWordMode = holdWordMode();
      readerHoldMode = READER_HOLD_SHORTCUT;
    } else {
      readerHoldMode = holdWordMode();
    }
  }
  // Steps the Hold Action through the word gestures (Shortcut is the switch above).
  void cycleHoldWordMode() {
    uint8_t next = holdWordMode() + 1;
    if (next >= READER_HOLD_MODE_COUNT) next = READER_HOLD_SHORTCUT + 1;
    readerHoldWordMode = next;
    if (!holdZonesOn()) readerHoldMode = next;
  }
  // Which axis the tap/hold zones above are cut along (TAP_ZONE_LAYOUT).
  uint8_t readerTapZoneLayout = TAP_ZONES_SIDES;
  // Where the zones are cut, in percent along that axis: the first zone ends
  // at Start and the last begins at End. Dragged in Reader Controls > Taps.
  // Read through tapZoneSplits(), which keeps every zone at least
  // TAP_ZONE_MIN_PERCENT wide whatever a hand-edited file says.
  static constexpr uint8_t TAP_ZONE_MIN_PERCENT = 10;
  uint8_t readerTapZoneSplitStart = 33;
  uint8_t readerTapZoneSplitEnd = 67;
  void tapZoneSplits(int& start, int& end) const {
    start = readerTapZoneSplitStart;
    end = readerTapZoneSplitEnd;
    if (start < TAP_ZONE_MIN_PERCENT || end > 100 - TAP_ZONE_MIN_PERCENT || end - start < TAP_ZONE_MIN_PERCENT) {
      start = 33;
      end = 67;
    }
  }
  uint8_t readerShortPressHome = READER_ACTION_BOOKMARK;
  uint8_t readerLongPressHome = READER_ACTION_OPEN_MENU;
  // A second home-key tap within MappedInputManager::HOME_DOUBLE_TAP_MS. While
  // this is anything but None the reader holds a single tap back for that
  // window, so None also makes the single tap fire without the wait.
  uint8_t readerDoubleTapHome = READER_ACTION_OPEN_MENU;

  // ── Touch swipes (X4 Pro / Picco) ────────────────────────────────────────
  // Optional bindings that take a swipe away from its usual meaning. NONE
  // means "not separately assigned": the swipe keeps doing what it always did
  // (horizontal = the Swipe Right / Back slot, vertical = the side keys' twin).
  // An edge swipe is a swipe that STARTS in the band along that edge and moves
  // away from it; when its slot is NONE it falls through to the plain
  // directional slot, then to the usual meaning. Resolved in
  // MappedInputManager::processTouchInput, dispatched by the EPUB/XTC readers.
  // On the reading page a bound edge slot here wins over the screen-wide
  // Edge Swipe Actions below; an empty one falls through to them.
  //
  // The indices are PERSISTED (settings.json keys) -- never renumber them.
  enum READER_SWIPE : uint8_t {
    READER_SWIPE_LEFT = 0,
    READER_SWIPE_RIGHT = 1,
    READER_SWIPE_UP = 2,
    READER_SWIPE_DOWN = 3,
    READER_SWIPE_EDGE_LEFT = 4,    // from the left edge, moving right
    READER_SWIPE_EDGE_RIGHT = 5,   // from the right edge, moving left
    READER_SWIPE_EDGE_TOP = 6,     // from the top edge, moving down
    READER_SWIPE_EDGE_BOTTOM = 7,  // from the bottom edge, moving up
    READER_SWIPE_COUNT
  };
  // Default: swipe up and down turn the page the way the side keys do (up
  // back, down forward); left and right do nothing. An empty slot does
  // nothing on the reading page: unbound swipes are not passed on as side-key
  // presses there (MappedInputManager). Files saved before that rule have their
  // empty up/down slots filled from the side keys on load (JsonSettingsIO).
  static constexpr uint8_t defaultReaderSwipeAction(const uint8_t swipe) {
    return swipe == READER_SWIPE_UP     ? READER_ACTION_PAGE_BACK
           : swipe == READER_SWIPE_DOWN ? READER_ACTION_PAGE_FORWARD
                                        : READER_ACTION_NONE;
  }
  uint8_t readerSwipeAction[READER_SWIPE_COUNT] = {
      READER_ACTION_NONE, READER_ACTION_NONE, READER_ACTION_PAGE_BACK, READER_ACTION_PAGE_FORWARD,
      READER_ACTION_NONE, READER_ACTION_NONE, READER_ACTION_NONE,      READER_ACTION_NONE};
  // The action a swipe slot runs on THIS board: NONE for an empty slot and for
  // an action the board has no hardware for, so an unusable binding (the
  // default top-edge panel on a board without a light) never swallows the
  // swipe's usual meaning.
  //
  // The four edge slots no longer apply: an edge swipe runs its Edge Swipe
  // Action on every screen, the reading page included, and the reader cannot
  // rebind it. Their fields stay (settings.json round-trips) but read as empty.
  uint8_t effectiveReaderSwipeAction(const uint8_t swipe) const {
    if (swipe >= READER_SWIPE_EDGE_LEFT) return READER_ACTION_NONE;
    const uint8_t action = readerSwipeAction[swipe];
    return isUnavailableReaderAction(action) ? static_cast<uint8_t>(READER_ACTION_NONE) : action;
  }

  // ── Edge Swipe Actions (touch boards, every screen) ──────────────────────
  // What a swipe in from each screen edge does anywhere in the UI, Back
  // included: there is no plain Back swipe, so Back lives here (the left edge
  // by default, swiping right, as on phones). Classified by
  // MappedInputManager::classifyEdgeSwipe, and the same on the reading page:
  // Reader Controls cannot rebind an edge. Run by MappedInputManager (Back, an
  // injected press) and main.cpp runEdgeSwipeAction (the rest).
  //
  // The values are PERSISTED (settings.json) -- never renumber them.
  enum EDGE_SWIPE_ACTION : uint8_t {
    EDGE_ACTION_NONE = 0,
    EDGE_ACTION_BACK = 1,
    EDGE_ACTION_HOME = 2,
    EDGE_ACTION_FILE_BROWSER = 3,
    EDGE_ACTION_LIGHT_PANEL = 4,
    EDGE_ACTION_TOGGLE_FRONTLIGHT = 5,
    EDGE_ACTION_DARK_MODE = 6,
    EDGE_ACTION_REFRESH = 7,
    EDGE_ACTION_STATS = 8,
    EDGE_ACTION_COUNT
  };
  uint8_t edgeSwipeLeft = EDGE_ACTION_BACK;
  uint8_t edgeSwipeRight = EDGE_ACTION_NONE;
  // The Control Center drops down from the top, in books and everywhere else
  // (edgeSwipeAction() reads it as None on a board without a light).
  uint8_t edgeSwipeTop = EDGE_ACTION_LIGHT_PANEL;
  uint8_t edgeSwipeBottom = EDGE_ACTION_NONE;
  // Edge gestures paused from the Control Center's Edge tile: the edge actions
  // other than Back and the edge light drag do nothing (Back keeps working, as
  // it is the only Back some screens have; the panel can still be reached to
  // resume from the reader menu or a tap zone bound to it). Persisted with no
  // Settings row, like disablePageTurnGestures.
  uint8_t disableEdgeGestures = 0;
  // Control Center tiles the user turned off (Settings > Controls > Control
  // Center). One bit per CC_TILE_*; the bit numbers are stable across boards so
  // settings.json round-trips, whichever tiles a board can show. Hiding a tile
  // only removes it from the panel: its action stays reachable elsewhere.
  enum CONTROL_CENTER_TILE : uint8_t {
    CC_TILE_DARK = 0,
    CC_TILE_REFRESH,
    CC_TILE_ROTATE,
    CC_TILE_TOUCH,
    CC_TILE_EDGE,
    CC_TILE_BLUETOOTH,
    CC_TILE_FONT_LAYOUT,
    // Off by default from here on (CC_TILES_DEFAULT).
    CC_TILE_KEEP_AWAKE,
    CC_TILE_STATUS_BAR,
    CC_TILE_AUTO_PAGE_TURN,
    CC_TILE_BIONIC,
    CC_TILE_SWAP_SIDE_KEYS,
    CC_TILE_ROTATE_180,
    CC_TILE_TEXT_DARKNESS,
    CC_TILE_REFRESH_FREQUENCY,
    CC_TILE_SCREENSHOT,
    CC_TILE_SYNC,
    CC_TILE_BOOKMARK,
    CC_TILE_COUNT
  };
  static constexpr uint32_t CC_TILES_ALL = (1u << CC_TILE_COUNT) - 1;
  static constexpr uint32_t CC_TILES_DEFAULT = (1u << CC_TILE_KEEP_AWAKE) - 1;
  // Bit per CC_TILE_*: the tiles the panel shows.
  uint32_t controlCenterTiles = CC_TILES_DEFAULT;
  bool controlCenterTileShown(const uint8_t tile) const { return controlCenterTiles & (1u << tile); }

  // Control Center changes last until the device next sleeps (or powers off,
  // restarts, crashes): on the wake, revertControlCenterSession() puts each
  // setting back to its Settings value. Only a silent restart keeps them.
  // Settings and the web UI make permanent changes (settingSetByUser).
  // Persisted so the wake (which reloads settings.json like a boot) and a
  // silent restart know what to put back.
  //
  // Fields with a value to go back to, in controlCenterSaved order. The bit
  // numbers are persisted (ccSession): append only.
  enum CC_SESSION_FIELD : uint8_t {
    CC_FIELD_DARK_MODE = 0,
    CC_FIELD_ORIENTATION,
    CC_FIELD_BIONIC,
    CC_FIELD_STATUS_BAR,
    CC_FIELD_TEXT_DARKNESS,
    CC_FIELD_REFRESH_FREQUENCY,
    CC_FIELD_SAVED_COUNT,
    // No saved value: the pauses go back to off, the swap back to unswapped.
    CC_FIELD_PAGE_TURN_PAUSE = CC_FIELD_SAVED_COUNT,
    CC_FIELD_EDGE_PAUSE,
    CC_FIELD_SIDE_KEYS_SWAPPED,
    CC_FIELD_COUNT
  };
  uint16_t controlCenterSession = 0;                      // CC_FIELD_* bits changed from the panel
  uint8_t controlCenterSaved[CC_FIELD_SAVED_COUNT] = {};  // each field as Settings left it
  // Keep Awake tile: no auto-sleep until the next sleep or boot. Never saved.
  bool keepAwake = false;
  // Call before the Control Center changes the field.
  void noteControlCenterChange(uint8_t ccField);
  bool controlCenterChanged(const uint8_t ccField) const { return controlCenterSession & (1u << ccField); }
  // Swaps what Side up and Side down do in the reader (short and long press).
  // From the panel it is temporary (CC_FIELD_SIDE_KEYS_SWAPPED).
  void swapSideKeyActions();
  // A permanent change to a field from Settings or the web UI.
  void settingSetByUser(const uint8_t CrossPointSettings::* field);
  // The same, for a field known by its address (the Reader Controls maps).
  void settingSetByUser(const uint8_t* fieldAddress);
  // Wake or boot: back to the Settings values. True when anything changed.
  bool revertControlCenterSession();
  // The field behind a CC_FIELD_* with a saved value, nullptr for the others.
  static uint8_t CrossPointSettings::* controlCenterField(uint8_t ccField);
  // The action for a READER_SWIPE_EDGE_* slot on THIS board. NONE for any other
  // slot and for a light action without a light. Back can never be lost: with
  // no edge holding it (an edit from the web UI, a hand-edited file), the left
  // edge acts as Back until ensureEdgeBack() puts it in the setting.
  uint8_t edgeSwipeAction(uint8_t readerSwipeEdge) const;
  // Writes Back to the left edge when no edge holds it. True when it changed one.
  bool ensureEdgeBack();

  // ── Custom combos (chords) ───────────────────────────────────────────────
  // Two or more inputs held together, bound to one reader action. Each slot is
  // a bitmask over the COMBO_BTN_* bit positions plus the action it runs. A
  // slot with fewer than two bits, or bound to READER_ACTION_NONE, is empty.
  //
  // The bit positions are PERSISTED in settings.json — never renumber them (a
  // stored mask would silently rebind to different inputs). Every field exists
  // on every build so settings.json round-trips; which BITS a board can
  // actually produce differs (see ReaderCombos::eligibleMask).
  static constexpr uint8_t READER_COMBO_SLOTS = 4;
  enum COMBO_BUTTON : uint8_t {
    COMBO_BTN_BACK = 0,
    COMBO_BTN_CONFIRM = 1,
    COMBO_BTN_LEFT = 2,
    COMBO_BTN_RIGHT = 3,
    COMBO_BTN_SIDE_UP = 4,
    COMBO_BTN_SIDE_DOWN = 5,
    // Power is combinable, with nothing carved out. Its other claims yield
    // rather than reserve: main.cpp's 500ms sleep hold and its built-in
    // POWER+Down / POWER+Confirm chords all stand aside for a combo that is
    // actually held (ReaderCombos::powerComboHeld / userComboHeld), so even
    // those two grips can be rebound.
    COMBO_BTN_POWER = 6,
    // X4 Pro: a finger resting in one of the reader's three tap zones, cut
    // along the axis readerTapZoneLayout chooses — the same zones the tap and
    // hold actions use, so "hold the left third and press a side key" replaces
    // that zone's own action for the duration of the chord rather than fighting
    // it. Bits, not a separate field, so a chord is one mask everywhere.
    COMBO_BTN_ZONE_LEFT = 7,
    COMBO_BTN_ZONE_MIDDLE = 8,
    COMBO_BTN_ZONE_RIGHT = 9,
    // X4 Pro: the capacitive home key, held. Its own GT911 status bit rather
    // than a screen contact, so it stays down while a finger is also on the
    // glass and can be chorded with a zone as well as with a side key.
    COMBO_BTN_HOME = 10,
    COMBO_BUTTON_COUNT
  };
  // uint16_t because the zone bits take the mask past 8.
  uint16_t readerComboButtons[READER_COMBO_SLOTS] = {0, 0, 0, 0};
  uint8_t readerComboAction[READER_COMBO_SLOTS] = {READER_ACTION_NONE, READER_ACTION_NONE, READER_ACTION_NONE,
                                                   READER_ACTION_NONE};

  // Migration flag: 0 = old settings not yet applied to new per-button fields.
  uint8_t readerActionsMigrated = 0;

  // Home-key hold is hard-wired to the reader menu: with every other slot
  // remappable, the menu (and its Go Home row) must stay reachable from at
  // least one binding, or a stray remap strands the user inside a book.
  // A Dev Mode override (`devMode ? readerLongPressHome : ...`) is deliberately
  // NOT enabled yet: a stale stored slot would strand a dev-mode device the
  // same way. Re-enable once the raw slot is migrated/validated.
  uint8_t effectiveReaderLongPressHome() const { return static_cast<uint8_t>(READER_ACTION_OPEN_MENU); }

  ~CrossPointSettings() = default;

  // Get singleton instance
  static CrossPointSettings& getInstance() { return instance; }

  uint16_t getPowerButtonDuration() const {
    // A short press always wakes from deep sleep — the 400ms hold gate (an
    // anti-pocket-wake measure tied to the legacy shortPwrBtn field) made wake
    // feel unresponsive, and the field it keyed on is no longer what the
    // Reader Controls UI writes anyway.
    return 10;
  }
  uint64_t getDailyGoalMs() const {
    static constexpr uint32_t MINUTES[] = {5, 10, 15, 30, 60};
    const uint8_t idx = (dailyReadingGoal < DAILY_GOAL_COUNT) ? dailyReadingGoal : DAILY_GOAL_30_MIN;
    return static_cast<uint64_t>(MINUTES[idx]) * 60ULL * 1000ULL;
  }
  uint32_t getMinSessionMs() const {
    static constexpr uint32_t MINUTES[] = {1, 3, 5};
    const uint8_t idx = (minSessionMinutes < MIN_SESSION_COUNT) ? minSessionMinutes : MIN_SESSION_3_MIN;
    return MINUTES[idx] * 60UL * 1000UL;
  }
  // Percentage-point step for the percent autosync modes; 0 for Off, Every
  // Chapter and On Exit (those don't use a percentage threshold).
  uint8_t getAutosyncPercentStep() const {
    switch (autosyncMode) {
      case AUTOSYNC_EVERY_5_PERCENT:
        return 5;
      case AUTOSYNC_EVERY_10_PERCENT:
        return 10;
      default:
        return 0;
    }
  }
  int getReaderFontId() const;
  // Font id of a built-in family (FONT_FAMILY) at a size (FONT_SIZE).
  static int builtInReaderFontId(uint8_t family, uint8_t size);
  int getCodeFontId() const;

  // If count_only is true, returns the number of settings items that would be written.
  uint8_t writeSettings(FsFile& file, bool count_only = false) const;

  bool saveToFile() const;
  bool loadFromFile();

  static void validateFrontButtonMapping(CrossPointSettings& settings);

  // Rewrites any reader-action slot holding a retired or out-of-range value to
  // READER_ACTION_NONE, so a settings.json from an older firmware can't leave a
  // button bound to an action that no longer dispatches.
  static void sanitizeReaderActions(CrossPointSettings& settings);

  // Same for the custom combo slots: drops unknown bits, clears a slot that no
  // longer names at least two buttons or whose action is gone, and clears a
  // duplicate mask so one chord can never mean two things.
  static void sanitizeReaderCombos(CrossPointSettings& settings);

  // Frontlight schedules: clamps every slot's minutes-of-day and percentages
  // into range and drops an active-slot marker that names a missing slot.
  static void sanitizeFrontlightSchedules(CrossPointSettings& settings);

  // One-time migration: applies legacy per-action settings (longPressAction, shortPwrBtn,
  // longPressChapterSkip, sideButtonLayout) to the new per-button action fields.
  // Returns true only when it actually changed something, so loadFromFile() can tell
  // an already-migrated file (the overwhelmingly common case) from one that needs
  // writing back. See the write-back guard in loadFromFile().
  static bool migrateReaderActions(CrossPointSettings& settings);

  // One-time migration: derives the per-element statusBar*Pos fields from the
  // legacy status-bar show/hide toggles and Book/Chapter enums. Called when a
  // settings file predates the position fields (they are absent from the JSON).
  static void migrateStatusBarPositions(CrossPointSettings& settings);

  // One element's STATUS_BAR_POS on one bar (STATUS_BAR_ELEMENT, topBar selects
  // the statusBarTop*Pos field). The read clamps an out-of-range value to
  // SB_POS_HIDE so a corrupt field never lands on a bar.
  uint8_t statusBarPos(uint8_t element, bool topBar) const {
    return statusBarPos(element, topBar ? SB_BAR_TOP : SB_BAR_BOTTOM);
  }
  uint8_t& statusBarPosRef(uint8_t element, bool topBar) {
    return statusBarPosRef(element, topBar ? SB_BAR_TOP : SB_BAR_BOTTOM);
  }
  // The same lookup by bar id, which also reaches the Outside Reader bar. An
  // element a bar has no slot for (a book title on the header, the date on a
  // reader bar) reads as SB_POS_HIDE.
  uint8_t statusBarPos(uint8_t element, STATUS_BAR_ID bar) const;
  uint8_t& statusBarPosRef(uint8_t element, STATUS_BAR_ID bar);
  // A reader bar's STATUS_BAR_LAYOUT; the read is clamped.
  uint8_t statusBarLayoutOf(const bool topBar) const {
    const uint8_t layout = topBar ? statusBarTopLayout : statusBarLayout;
    return layout < STATUS_BAR_LAYOUT_COUNT ? layout : static_cast<uint8_t>(SB_LAYOUT_CLUSTERS);
  }
  // A bar's battery style (STATUS_BAR_BATTERY_STYLE); the read is clamped.
  uint8_t statusBarBatteryStyleOf(STATUS_BAR_ID bar) const;
  uint8_t& statusBarBatteryStyleRef(STATUS_BAR_ID bar);
  // Read-time migrations from the two retired settings. Each runs when its new
  // keys are absent from the file (and after a settings.bin import).
  static void migrateStatusBarBatteryStyles(CrossPointSettings& settings);
  // The store theme that replaces a retired sleep-screen mode (LEGACY_SLEEP_*);
  // nullptr for LEGACY_SLEEP_THEME, whose sleepTheme already says.
  static const char* legacySleepThemeFor(uint8_t mode);
  static void migrateHeaderStatusBar(CrossPointSettings& settings);
  // The retired settings' values as the current configuration would have set
  // them, for the mirrored write.
  uint8_t legacyHideBatteryPercentage() const;
  uint8_t legacyShowClockOutsideReader() const { return statusBarHeaderClockPos != SB_POS_HIDE ? 1 : 0; }
  // True when the element is placed on either bar (the readers use this to skip
  // building a value nobody shows).
  bool statusBarElementPlaced(uint8_t element) const;

 private:
  bool loadFromBinaryFile();
  // katiepoint-settings.json (with .tmp / .bak recovery). Never falls through
  // to an import, even when the file is damaged.
  bool loadOwnFile();
  // One-time import of /.crosspoint/settings.json (upstream CrossPoint's, or an
  // older KatiePoint build's), saved straight to our own file. False when
  // there is none or it does not parse.
  bool importLegacyJson();

 public:
  // Line spacing as a multiple of the font size (1.0 .. 1.75), for GfxRenderer::getLineHeight(id, spacing).
  float getReaderLineCompression() const;
  // Settings from before the percentage table: Tight / Normal / Wide (0..2) -> +10 / +20 / +30%.
  static uint8_t lineSpacingFromLegacy(uint8_t legacy);
  // The reader's spacing controls in the form the EPUB layout engine and the section cache
  // key take them. Out-of-range stored values fall back to "no change".
  TextLayoutOptions readerTextLayout() const;
  unsigned long getSleepTimeoutMs() const;
  int getRefreshFrequency() const;
};

// Helper macro to access settings
#define SETTINGS CrossPointSettings::getInstance()
