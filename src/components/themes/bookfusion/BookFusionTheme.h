#pragma once

#include <string>

#include "components/themes/lyra/LyraCarouselTheme.h"

class GfxRenderer;

// BookFusion theme metrics (zero runtime cost).
namespace BookFusionMetrics {
constexpr ThemeMetrics values = [] {
  ThemeMetrics v = LyraCarouselMetrics::values;
  // Classic/Dashboard/Bookshelf/Licorice's thumbnail height, so no new size has
  // to be primed (see UITheme::getCoverThumbHeights). Every cover on this home
  // is shrunk from it through CoverCache and drawn 1:1.
  v.homeCoverHeight = 400;
  // No snapshot is taken (drawRecentBookCover never calls storeCoverBuffer).
  // The height is only the rect HomeActivity passes to the hit test, which
  // this theme ignores in favour of the geometry it drew.
  v.homeCoverTileHeight = 380;
  // Up to four books for the "currently reading" carousel plus four for the
  // "All Content" row. The theme splits what it is given: the leading books
  // that are in the recents store go to the carousel, the rest (more recents,
  // or the library picks HomeActivity backfilled with) to the row, so the row
  // is never ragged (HomeActivity::backfillFromLibrary).
  v.homeRecentBooksCount = 8;
  v.homeBackfillFromLibrary = true;
  v.homeHideButtonHints = true;  // the layout runs to the bottom of the screen
  v.homeGroupShelves = true;     // the Authors / Series / Tags shelf rows open the Library's group views
  return v;
}();

#if FREEINK_CAP_TOUCH
// Gesture mode (Full Touch off) reclaims the action-bar strip; see BaseMetrics.
constexpr ThemeMetrics noActionBarValues = [] {
  ThemeMetrics v = values;
  v.buttonHintsHeight = 0;
  return v;
}();
#endif
}  // namespace BookFusionMetrics

// A home in the style of the BookFusion app's Bookshelf screen, top to bottom:
//
//   (≡)  Bookshelf                                        (⤒)
//   (Library)  Browse Files   Clippings   Statistics        tab row
//   Welcome!
//   You're currently reading
//   [cover] [ card: author / title / (ring) Continue ] [next card, cut]
//   ‹                     ● ○ ○                              ›   pager
//   + My Bookshelf                                        All ▾
//   ▾ All Content                                      View all
//   [cover] [cover] [cover] [cover]   author over title under each
//   ▸ Authors  T. Kingfisher, Scott Lynch, …           View all
//   ▸ Series   Vampire Chronicles, Laundry Files, …    View all
//   ▸ Tags     Fiction, RPGs, …                        View all
//
//  - The round menu button is Settings, the round upload button File
//    Transfer, the four tabs the other menu items (Library first, drawn as
//    the app's "All Content" pill). Selected = filled pill / plate.
//  - The reading card is a carousel of the recent books (up to four): Left
//    and Right step through them while it is selected, the next one peeks at
//    the edge, and the pager row under the strip shows the position. On a
//    touch board a swipe steps it too (HomeActivity routes cover swipes
//    through homeNavigate), and so do taps on the pager's chevrons, on a
//    dot, or on the cut card. The row holds the next four books (further
//    recents, then library picks).
//  - The shelf rows name the newest authors, series and tags in the library
//    index (a few rows of its newest-first order, read once per visit) and
//    open the Library's Authors, Series and Tags views (the three extra menu
//    items ThemeMetrics::homeGroupShelves asks HomeActivity for). "View all"
//    opens the Library on a tap.
//  - Drawn light: the app is dark, and Dark Mode gives the same look.
//
// Thin 1 px outlines and pills after the app's flat look. Inherits
// LyraCarouselTheme for its icon set only; the layout, both hit tests and
// navigation are this theme's. Landscape puts the header, tabs, welcome and
// card in a left column and My Bookshelf, the row and the shelves on the
// right.
class BookFusionTheme : public LyraCarouselTheme {
 public:
  const ThemeMetrics& themeMetrics() const override;

  void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                           const int selectorIndex, bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                           std::function<bool()> storeCoverBuffer) const override;

  void drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                      const std::function<std::string(int index)>& buttonLabel,
                      const std::function<UIIcon(int index)>& rowIcon) const override;

  // Both hit-test the geometry the last draw recorded.
  int hitTestRecentBookCover(const Rect& rect, int slotCount, int lx, int ly) const override;
  int hitTestButtonMenu(const Rect& rect, int buttonCount, int lx, int ly) const override;

  // Moves around the drawn layout instead of the linear menu order.
  int homeNavigate(int selectorIndex, int coverCount, int totalCount, NavDirection dir) const override;

  void onHomeEnter() const override { shelfNamesStale = true; }

  static constexpr int kTabSlots = 4;
  static constexpr int kCarouselSlots = 4;
  static constexpr int kRowSlots = 4;
  static constexpr int kShelfSlots = 3;

 private:
  // Recorded by drawRecentBookCover.
  mutable Rect readingCard;
  mutable int carouselCount = 0;  // recentBooks[0..carouselCount) are the carousel
  mutable int shownCarousel = 0;  // the one on the card; follows the selector while it is on the card
  // Tap targets that step the carousel on a touch board (no Left/Right
  // there): the pager's chevrons, its dots, the cut next card.
  mutable Rect carouselPrev;
  mutable Rect carouselNext;
  mutable Rect carouselPeek;
  mutable Rect carouselDots[kCarouselSlots];
  mutable Rect rowTiles[kRowSlots];
  mutable int rowBook[kRowSlots] = {-1, -1, -1, -1};  // recentBooks index in each tile, -1 = empty
  mutable Rect menuButton;
  mutable Rect uploadButton;
  mutable Rect tabRow;
  mutable Rect viewAllLink;
  mutable Rect shelfRows[kShelfSlots];
  mutable int shelfCount = 0;
  // The names each shelf row lists, read from the library index once per
  // visit (three short strings, allocated once with the theme).
  mutable bool shelfNamesStale = true;
  mutable std::string shelfNames[kShelfSlots];
  // Recorded by drawButtonMenu: the menu index behind each element; -1 = none.
  mutable int settingsMenuIndex = -1;
  mutable int transferMenuIndex = -1;
  mutable int libraryMenuIndex = -1;
  mutable int tabMenuIndex[kTabSlots] = {-1, -1, -1, -1};
  mutable int shelfMenuIndex[kShelfSlots] = {-1, -1, -1};  // Authors, Series, Tags
  mutable Rect tabPills[kTabSlots];
};
