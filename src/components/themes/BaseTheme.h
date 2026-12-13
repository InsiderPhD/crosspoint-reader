#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class GfxRenderer;
struct RecentBook;

struct Rect {
  int x;
  int y;
  int width;
  int height;

  explicit Rect(int x = 0, int y = 0, int width = 0, int height = 0) : x(x), y(y), width(width), height(height) {}
};

struct TabInfo {
  const char* label;
  bool selected;
  bool hasBadge = false;  // Draws a small dot after the label (e.g. "needs attention")
};

struct ThemeMetrics {
  int batteryWidth;
  int batteryHeight;

  int topPadding;
  int batteryBarHeight;
  int headerHeight;
  int verticalSpacing;

  int contentSidePadding;
  int listRowHeight;
  int listWithSubtitleRowHeight;
  int menuRowHeight;
  int menuSpacing;

  int tabSpacing;
  int tabBarHeight;

  int scrollBarWidth;
  int scrollBarRightOffset;
  // Height of the strip every scrollable surface gives up at the bottom of its
  // content rect for the "n / m" page count (see BaseTheme::pageIndicatorRect).
  int pageIndicatorHeight;

  int homeTopPadding;
  int homeCoverHeight;
  int homeCoverTileHeight;
  int homeRecentBooksCount;
  // When fewer recent books exist than homeRecentBooksCount, fill the rest of
  // the slots with library books (see HomeActivity::backfillFromLibrary).
  // Only sensible on a home that shows several books, not a Continue Reading
  // tile.
  bool homeBackfillFromLibrary;
  // Pinned books (RecentBooksStore::getPinnedPaths) take the first slots and
  // the book menus offer Pin / Unpin. Again only for a home with a shelf.
  bool homePinnedBooks;
  // The home strip draws a wall clock, so HomeActivity repaints when the
  // minute changes (Licorice). Off everywhere else: one refresh a minute is a
  // real battery cost for a header clock nobody watches.
  bool homeLiveClock;
  // Home draws no button-hint bar (except under the book menu, whose Back needs
  // a label): its screen is navigated directly. The theme then lays out over
  // the strip; on the X4 Pro an undrawn action bar publishes no tap targets.
  bool homeHideButtonHints;
  // HomeActivity appends Authors, Series and Tags to the home menu (opening
  // the Library's group views directly) for a theme that draws them as its
  // own rows. Off everywhere else: the stock menus have no room for three more.
  bool homeGroupShelves;
  // Library leaves the home menu and becomes one more slot at the end of the
  // cover strip (index recentBooks.size()), for a theme that draws it as a
  // stand-in book (Lyra Carousel). Frees a tile in a crowded icon row.
  bool homeLibraryCover;

  int buttonHintsHeight;
  int sideButtonHintsWidth;

  int progressBarHeight;
  int progressBarMarginTop;
  int statusBarHorizontalMargin;
  int statusBarVerticalMargin;
  // Extra gap reserved above the status bar (lifts body content up); the bar text
  // itself stays anchored to the bottom (see BaseTheme::drawStatusBar).
  int statusBarContentGap;

  int keyboardKeyWidth;
  int keyboardKeyHeight;
  int keyboardKeySpacing;
  int keyboardBottomKeyHeight;
  int keyboardBottomKeySpacing;
  bool keyboardBottomAligned;
  bool keyboardCenteredText;
  int keyboardVerticalOffset;
  int keyboardTextFieldWidthPercent;
  int keyboardWidthPercent;
  int keyboardKeyCornerRadius;
};

enum UIIcon {
  Folder,
  Text,
  Image,
  Book,
  File,
  Recent,
  Settings,
  Transfer,
  Library,
  Wifi,
  Hotspot,
  BookFusion,
  Star,
  Arrow,
  Check,
  Files,
  Search,
  Stats,
  Clippings,
  // The Library's group views, offered as home menu items only to a theme
  // that sets ThemeMetrics::homeGroupShelves (BookFusion's shelf rows).
  Authors,
  Series,
  Tags,
  // Section icons for the hub lists (Settings, Statistics, Clippings).
  Cog,
  Moon,
  Refresh,
  Pointer,
  Monitor,
  Clock,
  Radar,
  Timeline,
  Calendar,
  Orbit,
  Hourglass,
  BookA,
  None,  // Render nothing — the row reserves icon space but draws blank.
};

// Glyphs for drawOverlayButton(): floating controls over full-screen content. The chevrons
// follow Lucide's chevron-* icons: two 45-degree arms, twice as wide as tall.
enum class OverlayGlyph : uint8_t { Close, Plus, Minus, ChevronUp, ChevronDown, ChevronLeft, ChevronRight };

enum class KeyboardKeyType { Normal, Shift, Mode, Space, Del, Ok, Disabled };

// The two reader status bars. Each bar has its own per-element positions
// (CrossPointSettings::statusBarPos(element, topBar)) and its own fill bar
// settings; everything else (fonts, clusters, truncation) is shared.
enum class StatusBarSide : uint8_t { Bottom, Top };

// Default theme implementation (Classic Theme)
// Additional themes can inherit from this and override methods as needed

// Large UI build (-DCROSSPOINT_UI_FONT_LARGE=1, set in [base] for every board): main.cpp binds
// every UI font ID one size up (8/10/12pt -> 10/12/14pt, about 1.2x), so the
// row heights and offsets that are sized to the text scale by the same 6/5.
#ifndef CROSSPOINT_UI_FONT_LARGE
#define CROSSPOINT_UI_FONT_LARGE 0
#endif
constexpr int uiFontScaled(const int v) { return CROSSPOINT_UI_FONT_LARGE ? (v * 6 + 2) / 5 : v; }
// Subtitle line of a two-line list row, below the row's top edge.
constexpr int LIST_SUBTITLE_OFFSET_Y = uiFontScaled(30);

namespace BaseMetrics {
constexpr ThemeMetrics values = {.batteryWidth = 15,
                                 .batteryHeight = 12,
                                 .topPadding = 5,
                                 .batteryBarHeight = 20,
                                 .headerHeight = 45,
                                 .verticalSpacing = 10,
                                 .contentSidePadding = 20,
                                 .listRowHeight = uiFontScaled(30),
                                 .listWithSubtitleRowHeight = uiFontScaled(65),
                                 .menuRowHeight = uiFontScaled(45),
                                 .menuSpacing = 8,
                                 .tabSpacing = 10,
                                 .tabBarHeight = 50,
                                 .scrollBarWidth = 4,
                                 .scrollBarRightOffset = 5,
                                 .pageIndicatorHeight = 30,
                                 .homeTopPadding = 40,
                                 .homeCoverHeight = 400,
                                 .homeCoverTileHeight = 400,
                                 .homeRecentBooksCount = 1,
                                 .homeBackfillFromLibrary = false,
                                 .homePinnedBooks = false,
                                 .homeLiveClock = false,
                                 .homeHideButtonHints = false,
                                 .homeGroupShelves = false,
                                 .homeLibraryCover = false,
#if FREEINK_CAP_TOUCH
                                 // X4 Pro has no front buttons, so this strip holds the tappable
                                 // action bar instead of four button labels (see ActionBar.h).
                                 // A touch target wants more than the 40px a label needed.
                                 // Gesture mode reclaims the strip via noActionBarValues below.
                                 .buttonHintsHeight = 56,
#else
                                 .buttonHintsHeight = 40,
#endif
                                 .sideButtonHintsWidth = 40,  // match buttonHintsHeight so side/power boxes
                                                              // are the same thickness as the front hint bar
                                 .progressBarHeight = 16,
                                 .progressBarMarginTop = 1,
                                 .statusBarHorizontalMargin = 5,
                                 .statusBarVerticalMargin = 19,
                                 .statusBarContentGap = 3,
                                 .keyboardKeyWidth = 22,
                                 .keyboardKeyHeight = 40,
                                 .keyboardKeySpacing = 0,
                                 .keyboardBottomKeyHeight = 35,
                                 .keyboardBottomKeySpacing = 5,
                                 .keyboardBottomAligned = true,
                                 .keyboardCenteredText = false,
                                 .keyboardVerticalOffset = -13,
                                 .keyboardTextFieldWidthPercent = 85,
                                 .keyboardWidthPercent = 90,
                                 .keyboardKeyCornerRadius = 0};

#if FREEINK_CAP_TOUCH
// Gesture mode (Full Touch off): nothing is drawn in the hint strip, so screens
// reclaim it. BaseTheme::themeMetrics() picks between the two at runtime, which
// is why it is defined out of line -- the choice needs SETTINGS.
constexpr ThemeMetrics noActionBarValues = [] {
  ThemeMetrics v = values;
  v.buttonHintsHeight = 0;
  return v;
}();
#endif
}  // namespace BaseMetrics

class BaseTheme {
 public:
  virtual ~BaseTheme() = default;

  // The metrics table this theme draws with. Every geometry consumer below
  // (listGeometry, hitTestList, hitTestTabBar, hitTestButtonMenu) reads this,
  // so a theme that overrides drawList/drawTabBar against its own table must
  // override this too — that single override keeps paint and hit-test in
  // lockstep.
  virtual const ThemeMetrics& themeMetrics() const;

  // Row geometry of a drawList call. Single source for drawList AND
  // hitTestList so the two can never drift.
  struct ListGeometry {
    int rowHeight;
    int pageItems;      // rows per page, >= 1
    int pageStart;      // first visible item index
    int contentHeight;  // rect.height minus the page-indicator strip
  };
  // largeText: rows drawn in the 12pt UI font, a quarter taller (Settings).
  ListGeometry listGeometry(const Rect& rect, int selectedIndex, bool hasSubtitle, bool largeText = false) const;

  // --- The page counter -------------------------------------------------
  //
  // A scroll bar is easy to miss, so every surface that pages also says so in
  // words, and always in the SAME place: the bottom strip of its content rect,
  // centred, "3 / 7". The strip is reserved unconditionally -- a list that
  // grows past one page must not shove its own rows up -- and painted only
  // when there is more than one page.
  //
  // drawList does this for itself, so a list screen gets the counter for free
  // and its rows already sit clear of the strip (listGeometry takes it out).
  // Screens that page their own content (the cover grid, the reader menu, the
  // stats pages) call drawPageIndicator with the SAME rect they laid that
  // content out in, and must reserve pageIndicatorRect(rect).height themselves.
  //
  // Returns a zero-height rect when `rect` is too short to give up the space;
  // nothing is then reserved and nothing is drawn.
  Rect pageIndicatorRect(const Rect& rect) const;

  // Height a list rect needs to show `rowCount` rows AND carry the strip. The
  // fixed forms (the date spinners) size themselves with this: they have
  // exactly as many rows as fields, so an unaccounted-for strip would cost
  // them a field rather than a page.
  int listRectHeightForRows(int rowCount, bool hasSubtitle) const;

  // Height left for content once the strip is taken out of `rect`.
  int contentHeightWithoutIndicator(const Rect& rect) const;

  // No-op when totalPages <= 1 (there is nothing to tell the user).
  void drawPageIndicator(const GfxRenderer& renderer, const Rect& rect, int currentPage, int totalPages) const;

  // Same strip, caller's wording -- for screens whose pages are not this
  // rect's rows (BookFusion pages over the network, and needs a "7+" when the
  // server did not say how many there are). Empty/null text draws nothing.
  void drawPageIndicatorText(const GfxRenderer& renderer, const Rect& rect, const char* text) const;

  // Item index under a logical-frame point (Full Touch tap dispatch), or -1 on
  // a miss. rect/selectedIndex/hasSubtitle MUST match the concurrent drawList
  // call — they determine the visible page and the row height.
  int hitTestList(const Rect& rect, int itemCount, int selectedIndex, bool hasSubtitle, int lx, int ly,
                  bool largeText = false) const;

  // Tab index under the point for the ribbon drawTabBar painted, or -1. Takes
  // the live TabInfo vector because cell widths depend on selection state
  // (Classic measures the selected tab bold) and the scroll offset tracks it.
  int hitTestTabBar(const GfxRenderer& renderer, const Rect& rect, const std::vector<TabInfo>& tabs, int lx,
                    int ly) const;

  // Tile index under the point for the menu drawButtonMenu painted, or -1.
  // Virtual: the default splits rect into vertical rows, which is wrong for a
  // theme that lays its menu out horizontally (Lyra Carousel).
  virtual int hitTestButtonMenu(const Rect& rect, int buttonCount, int lx, int ly) const;

  // Cover slot under the point within the strip drawRecentBookCover painted, or
  // -1. Single-cover themes (homeRecentBooksCount == 1) treat the whole strip as
  // slot 0; multi-cover themes split it into that many equal columns inset by
  // contentSidePadding, matching Lyra3CoversTheme's tile layout.
  // Virtual: Lyra Carousel's cover slots overlap and the centre one is far wider
  // than 1/homeRecentBooksCount of the strip, so equal columns resolve taps to
  // the wrong book there.
  virtual int hitTestRecentBookCover(const Rect& rect, int slotCount, int lx, int ly) const;

  // Home-screen selector move for a directional press, over the combined index
  // space HomeActivity uses (covers first, then the menu). Returns the new
  // index, or -1 for the default linear step (Down/Right next, Up/Left
  // previous). Virtual so a theme with a 2-D menu (Bookshelf's shelf above a
  // button grid) can move by rows; the drawn geometry is the theme's to know.
  enum class NavDirection : uint8_t { Up, Down, Left, Right };
  virtual int homeNavigate(int selectorIndex, int coverCount, int totalCount, NavDirection dir) const { return -1; }
  // HomeActivity is being entered (not merely redrawn), for a theme that
  // refreshes something once per visit (Licorice picks a new clipping).
  virtual void onHomeEnter() const {}

  // Component drawing methods
  virtual void drawProgressBar(const GfxRenderer& renderer, Rect rect, size_t current, size_t total) const;
  virtual void drawBatteryLeft(const GfxRenderer& renderer, Rect rect,
                               bool showPercentage = true) const;  // Left aligned (reader mode)
  virtual void drawBatteryRight(const GfxRenderer& renderer, Rect rect,
                                bool showPercentage = true) const;  // Right aligned (UI headers)
  // The Outside Reader bar: the strip along the top line of every non-reader
  // header. Lays out the header position set (date, clock, battery;
  // CrossPointSettings::SB_BAR_HEADER) in Left / Center / Right clusters and
  // draws it. Every theme's drawHeader calls this one helper, passing its own
  // metrics (battery size), how far the right cluster must stay clear of the
  // edge beyond the usual inset (the X3 power-hint box), and whether the centre
  // of that line is free -- a theme that puts its title there passes false and
  // the centre cluster is not drawn. No heap: items live on the stack.
  // Returns how far the wider side cluster reaches in from its edge, for a
  // theme whose centred title has to give way to it.
  int drawHeaderStatusBar(const GfxRenderer& renderer, Rect rect, const ThemeMetrics& themeMetrics, int rightClearance,
                          bool centerFree) const;
  // allSlots is an X4 Pro concern only. There the labels become the Full Touch
  // action bar's tap targets, and only Back/Confirm get one by default -- see
  // ActionBar.h. A screen whose Left/Right are ACTIONS rather than directions
  // passes true to have all four drawn. Boards with real front buttons always
  // draw all four labels and ignore it.
  virtual void drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                               const char* btn4, bool allSlots = false) const;
  virtual void drawSideButtonHints(const GfxRenderer& renderer, const char* topBtn, const char* bottomBtn) const;
  // Side-mounted Power-button hint: a bordered box styled like the front-button hints but
  // rotated 90° (sideways), drawn on the left edge. Used by list screens where a Power
  // short-press opens the sort menu. No-op for empty labels.
  virtual void drawPowerButtonHint(GfxRenderer& renderer, const char* label) const;
  // A floating control drawn over full-screen content (the picture viewer's close, zoom and
  // pan buttons): white rounded box, black outline, a stroked glyph centred in it. Only fills and
  // lines, so it draws the same in each grayscale plane pass as in the B/W one. The caller
  // owns the hit-testing.
  virtual void drawOverlayButton(const GfxRenderer& renderer, const Rect& rect, OverlayGlyph glyph) const;
  // pageIndicatorOverride: what to print in the page-counter strip instead of
  // this list's own "page of pages" (see drawPageIndicatorText). nullptr = the
  // computed count, "" = draw nothing there.
  virtual void drawList(const GfxRenderer& renderer, Rect rect, int itemCount, int selectedIndex,
                        const std::function<std::string(int index)>& rowTitle,
                        const std::function<std::string(int index)>& rowSubtitle = nullptr,
                        const std::function<UIIcon(int index)>& rowIcon = nullptr,
                        const std::function<std::string(int index)>& rowValue = nullptr, bool highlightValue = false,
                        const std::function<bool(int index)>& rowDimmed = nullptr,
                        const char* pageIndicatorOverride = nullptr, bool largeText = false) const;
  // powerButtonHintLabel: when non-null, the caller also draws the side Power-button hint with this
  // label (e.g. "Sort"). On the X3 that hint box sits in the top-right corner where the battery
  // renders, so the theme shifts the battery clear of the box (sized to this label). Null = no hint.
  virtual void drawHeader(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle = nullptr,
                          const char* powerButtonHintLabel = nullptr) const;
  virtual void drawSubHeader(const GfxRenderer& renderer, Rect rect, const char* label,
                             const char* rightLabel = nullptr) const;
  virtual void drawTabBar(const GfxRenderer& renderer, Rect rect, const std::vector<TabInfo>& tabs,
                          bool selected) const;
  virtual void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                   const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                   bool& bufferRestored, std::function<bool()> storeCoverBuffer) const;
  virtual void drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                              const std::function<std::string(int index)>& buttonLabel,
                              const std::function<UIIcon(int index)>& rowIcon) const;
  virtual Rect drawPopup(const GfxRenderer& renderer, const char* message) const;
  virtual void fillPopupProgress(const GfxRenderer& renderer, const Rect& layout, const int progress) const;
  // Draws the BOTTOM reader status bar. Each element (battery, book/chapter
  // title, book %, chapter page count, book/chapter time-left, clock, bookmark,
  // bluetooth) carries its own position in settings and is laid out into the
  // matching cluster here. centerOverride, when non-empty, replaces the titles
  // with a single centred string (used for the auto page-turn banner).
  // Equivalent to drawStatusBarSide(Bottom, Bottom, ...).
  virtual void drawStatusBar(GfxRenderer& renderer, float bookProgress, int currentPage, int pageCount,
                             const std::string& bookTitle, const std::string& chapterTitle,
                             uint32_t chapterTimeLeftSeconds = 0, uint32_t bookTimeLeftSeconds = 0,
                             bool isPageBookmarked = false, int paddingBottom = 0, int textYOffset = 0,
                             const std::string& centerOverride = std::string()) const;
  // Draws one status bar. drawSide is the screen edge painted; configSide picks
  // which bar's elements and fill-bar settings are shown there. They differ only
  // for the XTC reader's legacy "Top" mode, which paints the bottom bar's
  // configuration along the top edge. edgePadding pushes the bar away from the
  // screen edge it hangs off (bottom: lifts it above the button hints; top: a
  // preview can place it below a header). textYOffset / centerOverride are the
  // auto page-turn banner's and only apply to the bottom bar.
  virtual void drawStatusBarSide(GfxRenderer& renderer, StatusBarSide drawSide, StatusBarSide configSide,
                                 float bookProgress, int currentPage, int pageCount, const std::string& bookTitle,
                                 const std::string& chapterTitle, uint32_t chapterTimeLeftSeconds = 0,
                                 uint32_t bookTimeLeftSeconds = 0, bool isPageBookmarked = false, int edgePadding = 0,
                                 int textYOffset = 0, const std::string& centerOverride = std::string()) const;
  virtual void drawHelpText(const GfxRenderer& renderer, Rect rect, const char* label) const;
  virtual void drawTextField(const GfxRenderer& renderer, Rect rect, const int textWidth, bool cursorMode = false,
                             int contentStartX = 0, int contentWidth = 0) const;
  virtual void drawKeyboardKey(const GfxRenderer& renderer, Rect rect, const char* label, const bool isSelected,
                               const char* secondaryLabel = nullptr, KeyboardKeyType keyType = KeyboardKeyType::Normal,
                               bool inactiveSelection = false) const;
  virtual bool showsFileIcons() const { return false; }

  // Shared constants and helpers for battery drawing (used by all themes)
  static constexpr int batteryPercentSpacing = 4;
  static void drawBatteryOutline(const GfxRenderer& renderer, int x, int y, int battWidth, int rectHeight);
  static void drawBatteryLightningBolt(const GfxRenderer& renderer, int boltX, int boltY);

 protected:
  // Tab badge dot (Classic theme): drawn after the label, so part of the cell width.
  static constexpr int TAB_BADGE_SIZE = 5;  // diameter of the filled square dot
  static constexpr int TAB_BADGE_GAP = 3;   // gap between text right edge and dot left edge

  // Drawn width of one tab cell — the theme-specific half of the tab-bar
  // geometry (font, bold-when-selected, padding, badge). Used by drawTabBar's
  // advance, computeTabScrollOffset, and hitTestTabBar; override alongside
  // drawTabBar or the ribbon and the hit-test disagree.
  virtual int tabCellWidth(const GfxRenderer& renderer, const TabInfo& tab) const;

  // Horizontal scroll offset of the tab ribbon: an overflowing ribbon centres
  // the selected tab (identical in both themes). Shared by drawTabBar and
  // hitTestTabBar.
  int computeTabScrollOffset(const GfxRenderer& renderer, const Rect& rect, const std::vector<TabInfo>& tabs) const;

  // Vertical offset of the first drawButtonMenu tile inside its rect: Classic
  // leads with verticalSpacing, Lyra starts flush. Keep in lockstep with the
  // theme's drawButtonMenu.
  virtual int buttonMenuTopOffset() const { return themeMetrics().verticalSpacing; }
  // Row height of a drawButtonMenu list: menuRowHeight, squeezed so all
  // buttonCount rows fit in rect (Home's six items under a tall cover strip).
  // Shared by the list draws and hitTestButtonMenu so taps match the rows.
  int buttonMenuRowHeight(const Rect& rect, int buttonCount) const;
};
