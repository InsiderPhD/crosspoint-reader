#include "BookFusionTheme.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <LibraryIndexFile.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "RecentBooksStore.h"
#include "activities/home/LibraryScan.h"
#include "components/themes/CoverCache.h"
#include "fontIds.h"

const ThemeMetrics& BookFusionTheme::themeMetrics() const {
#if FREEINK_CAP_TOUCH
  // See BaseTheme::themeMetrics().
  return CrossPointSettings::FULL_TOUCH_UI ? BookFusionMetrics::values : BookFusionMetrics::noActionBarValues;
#else
  return BookFusionMetrics::values;
#endif
}

namespace {

bool contains(const Rect& r, const int x, const int y) {
  return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

}  // namespace

int BookFusionTheme::hitTestRecentBookCover(const Rect& rect, const int slotCount, const int lx, const int ly) const {
  (void)rect;  // the card and the row were laid out (and recorded) by the last draw
  // The carousel's own tap targets step it; these never coincide with the
  // selected book, so a tap on them selects (and the card follows) rather
  // than opening.
  const int last = std::min(carouselCount, slotCount) - 1;
  if (last >= 0) {
    if (contains(carouselNext, lx, ly) || contains(carouselPeek, lx, ly)) return std::min(shownCarousel + 1, last);
    if (contains(carouselPrev, lx, ly)) return std::max(shownCarousel - 1, 0);
    for (int i = 0; i <= last && i < kCarouselSlots; ++i) {
      if (contains(carouselDots[i], lx, ly)) return i;
    }
  }
  if (shownCarousel < slotCount && contains(readingCard, lx, ly)) return shownCarousel;
  for (int k = 0; k < kRowSlots; ++k) {
    if (rowBook[k] >= 0 && rowBook[k] < slotCount && contains(rowTiles[k], lx, ly)) return rowBook[k];
  }
  return -1;
}

int BookFusionTheme::hitTestButtonMenu(const Rect& rect, const int buttonCount, const int lx, const int ly) const {
  (void)rect;  // the menu lives in the header buttons, the tab row and the Library links
  const auto valid = [buttonCount](const int i) { return i >= 0 && i < buttonCount; };
  if (valid(settingsMenuIndex) && contains(menuButton, lx, ly)) return settingsMenuIndex;
  if (valid(transferMenuIndex) && contains(uploadButton, lx, ly)) return transferMenuIndex;
  for (int k = 0; k < kTabSlots; ++k) {
    if (valid(tabMenuIndex[k]) && contains(tabPills[k], lx, ly)) return tabMenuIndex[k];
  }
  for (int k = 0; k < shelfCount; ++k) {
    if (!contains(shelfRows[k], lx, ly)) continue;
    return valid(shelfMenuIndex[k]) ? shelfMenuIndex[k] : (valid(libraryMenuIndex) ? libraryMenuIndex : -1);
  }
  if (valid(libraryMenuIndex) && contains(viewAllLink, lx, ly)) return libraryMenuIndex;
  return -1;
}

// Bands, top to bottom: the two header buttons, the tab row, the reading
// card, the cover row, then the shelf rows one by one. Up/Down step between
// bands, Left/Right within one (the shelves have no Left/Right). A
// move off an edge stays put (returns selectorIndex); -1 falls back to the
// linear order, used only before the first draw has recorded the menu.
int BookFusionTheme::homeNavigate(const int selectorIndex, const int coverCount, const int totalCount,
                                  const NavDirection dir) const {
  (void)totalCount;
  if (settingsMenuIndex < 0 && tabMenuIndex[0] < 0) return -1;  // nothing drawn yet
  const auto selectorOf = [&](const int menuIndex) { return menuIndex >= 0 ? coverCount + menuIndex : -1; };
  const auto tab = [&](const int k) { return k >= 0 && k < kTabSlots ? selectorOf(tabMenuIndex[k]) : -1; };
  const auto orStay = [&](const int target) { return target >= 0 ? target : selectorIndex; };
  const auto firstOf = [&](const int a, const int b) { return a >= 0 ? a : b; };
  // The card stands for whichever carousel book it shows.
  const int book = carouselCount > 0 ? std::clamp(shownCarousel, 0, carouselCount - 1) : -1;
  const int settings = selectorOf(settingsMenuIndex);
  const int transfer = selectorOf(transferMenuIndex);
  int rowShown = 0;
  while (rowShown < kRowSlots && rowBook[rowShown] >= 0) ++rowShown;
  const int row0 = rowShown > 0 ? rowBook[0] : -1;
  const int rowLast = rowShown > 0 ? rowBook[rowShown - 1] : -1;
  const auto shelf = [&](const int k) { return k >= 0 && k < shelfCount ? selectorOf(shelfMenuIndex[k]) : -1; };

  // Header buttons.
  if (settings >= 0 && selectorIndex == settings) {
    switch (dir) {
      case NavDirection::Right:
        return orStay(transfer);
      case NavDirection::Down:
        return orStay(firstOf(tab(0), firstOf(book, row0)));
      default:
        return selectorIndex;
    }
  }
  if (transfer >= 0 && selectorIndex == transfer) {
    switch (dir) {
      case NavDirection::Left:
        return orStay(settings);
      case NavDirection::Down:
        return orStay(firstOf(tab(kTabSlots - 1), firstOf(tab(0), firstOf(book, row0))));
      default:
        return selectorIndex;
    }
  }
  // Tabs.
  for (int k = 0; k < kTabSlots; ++k) {
    if (tab(k) != selectorIndex) continue;
    switch (dir) {
      case NavDirection::Up:
        return orStay(k < kTabSlots / 2 ? firstOf(settings, transfer) : firstOf(transfer, settings));
      case NavDirection::Down:
        return orStay(firstOf(book, row0));
      case NavDirection::Left:
        return k > 0 ? orStay(tab(k - 1)) : selectorIndex;
      case NavDirection::Right:
        return k + 1 < kTabSlots ? orStay(tab(k + 1)) : selectorIndex;
    }
  }
  // The reading card: Left/Right step the carousel (the selector moves to
  // that book, and the next draw shows it on the card).
  if (selectorIndex >= 0 && selectorIndex < carouselCount) {
    switch (dir) {
      case NavDirection::Up:
        return orStay(firstOf(tab(0), settings));
      case NavDirection::Down:
        return orStay(row0);
      case NavDirection::Left:
        return selectorIndex > 0 ? selectorIndex - 1 : selectorIndex;
      case NavDirection::Right:
        return selectorIndex + 1 < carouselCount ? selectorIndex + 1 : selectorIndex;
    }
  }
  // The cover row.
  for (int k = 0; k < rowShown; ++k) {
    if (rowBook[k] != selectorIndex) continue;
    switch (dir) {
      case NavDirection::Up:
        return orStay(firstOf(book, firstOf(tab(0), settings)));
      case NavDirection::Down:
        return orStay(shelf(0));
      case NavDirection::Left:
        return k > 0 ? rowBook[k - 1] : selectorIndex;
      case NavDirection::Right:
        return k + 1 < rowShown ? rowBook[k + 1] : selectorIndex;
    }
  }
  // The shelf rows.
  for (int k = 0; k < shelfCount; ++k) {
    if (shelf(k) != selectorIndex) continue;
    switch (dir) {
      case NavDirection::Up:
        return k > 0 ? orStay(shelf(k - 1)) : orStay(firstOf(rowLast, firstOf(book, tab(0))));
      case NavDirection::Down:
        return k + 1 < shelfCount ? orStay(shelf(k + 1)) : selectorIndex;
      default:
        return selectorIndex;
    }
  }
  return -1;
}

namespace {

constexpr int kTitleFontId = UI_12_FONT_ID;
constexpr int kBodyFontId = UI_10_FONT_ID;
constexpr int kSmallFontId = SMALL_FONT_ID;

constexpr int kSideInset = 18;
constexpr int kTopGap = 4;
constexpr int kBottomGap = 10;
constexpr int kGap = 8;
constexpr int kRadius = 10;

constexpr int kRoundButtonD = 40;
constexpr int kHeaderH = kRoundButtonD;
constexpr int kTabH = 34;
constexpr int kTabPadX = 12;
constexpr int kTabGap = 10;
constexpr int kCardBandH = 170;
constexpr int kCardCoverH = 150;  // the overhanging cover
constexpr int kCardOverhang = 16;
constexpr int kCardGap = 10;  // between the cards of the strip
constexpr int kCardW = 314;   // one card, cover included: leaves the next card's cover and a little of its body
constexpr int kRingR = 13;
constexpr int kRingPen = 3;
constexpr int kShelfHeaderH = 32;
constexpr int kPlusD = 28;
constexpr int kPagerH = 36;
constexpr int kSectionH = 28;
constexpr int kRowCoverH = 124;
constexpr int kRowGap = 10;
constexpr int kShelfRowH = 30;
constexpr int kSelectedStroke = 3;

// ---- layout ----

struct Layout {
  Rect header;
  Rect tabs;
  Rect welcome;
  Rect card;   // the reading band, cover included
  Rect pager;  // under the strip: ‹ dots ›
  Rect shelfHeader;
  Rect section;
  Rect row;
  Rect shelves;  // the stack of shelf rows
};

int welcomeHeight(const GfxRenderer& renderer) {
  return renderer.getLineHeight(kTitleFontId) + renderer.getLineHeight(kBodyFontId);
}

int rowHeight(const GfxRenderer& renderer) {
  return kRowCoverH + 4 + renderer.getLineHeight(kSmallFontId) + renderer.getLineHeight(kSmallFontId);
}

// Portrait stacks everything; the shelf rows take what is left. A wide frame
// is barely half as tall, so it splits into two columns instead.
Layout computeLayout(const GfxRenderer& renderer, const Rect& rect, const ThemeMetrics& metrics) {
  int top = 0;
  int right = 0;
  int bottom = 0;
  int left = 0;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int x0 = kSideInset + left;
  const int width = std::max(1, renderer.getScreenWidth() - kSideInset - right - x0);
  const int y0 = rect.y + kTopGap;
  // Home hides the hint bar (homeHideButtonHints), so the layout takes its
  // strip, stopping short of the panel's bottom bezel margin.
  const int y1 =
      renderer.getScreenHeight() - bottom - (metrics.homeHideButtonHints ? 0 : metrics.buttonHintsHeight) - kBottomGap;
  const int welcomeH = welcomeHeight(renderer);
  const int rowH = rowHeight(renderer);

  Layout l;
  if (renderer.getScreenWidth() <= renderer.getScreenHeight()) {
    int y = y0;
    l.header = Rect{x0, y, width, kHeaderH};
    y += kHeaderH + kGap;
    l.tabs = Rect{x0, y, width, kTabH};
    y += kTabH + kGap;
    l.welcome = Rect{x0, y, width, welcomeH};
    y += welcomeH + 6;
    l.card = Rect{x0, y, width, kCardBandH};
    y += kCardBandH + 4;
    l.pager = Rect{x0, y, width, kPagerH};
    y += kPagerH + kGap;
    l.shelfHeader = Rect{x0, y, width, kShelfHeaderH};
    y += kShelfHeaderH + kGap;
    l.section = Rect{x0, y, width, kSectionH};
    y += kSectionH + 4;
    l.row = Rect{x0, y, width, rowH};
    y += rowH + kGap;
    l.shelves = Rect{x0, y, width, std::max(0, y1 - y)};
  } else {
    const int colW = (width - 2 * kGap) / 2;
    const int rightX = x0 + colW + 2 * kGap;
    const int rightW = width - colW - 2 * kGap;
    int y = y0;
    l.header = Rect{x0, y, colW, kHeaderH};
    y += kHeaderH + kGap;
    l.tabs = Rect{x0, y, colW, kTabH};
    y += kTabH + kGap;
    l.welcome = Rect{x0, y, colW, welcomeH};
    y += welcomeH + 6;
    l.card = Rect{x0, y, colW, std::max(kCardBandH, y1 - y - kPagerH - 4)};
    l.pager = Rect{x0, l.card.y + l.card.height + 4, colW, kPagerH};
    y = y0;
    l.shelfHeader = Rect{rightX, y, rightW, kShelfHeaderH};
    y += kShelfHeaderH + kGap;
    l.section = Rect{rightX, y, rightW, kSectionH};
    y += kSectionH + 4;
    l.row = Rect{rightX, y, rightW, rowH};
    y += rowH + kGap;
    l.shelves = Rect{rightX, y, rightW, std::max(0, y1 - y)};
  }
  return l;
}

// ---- small drawings ----

const char* bookTitle(const RecentBook& book) { return book.title.empty() ? book.path.c_str() : book.title.c_str(); }

void drawCircleOutline(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const int pen) {
  for (const int xDir : {-1, 1}) {
    for (const int yDir : {-1, 1}) renderer.drawArc(radius, cx, cy, xDir, yDir, pen, true);
  }
}

// sin(0..90 degrees) in Q14, built at compile time so the progress ring needs
// no float on the C3.
constexpr double kPi = 3.14159265358979323846;
constexpr double taylorSin(const double x) {
  double term = x;
  double sum = x;
  for (int n = 1; n < 12; ++n) {
    term *= -x * x / ((2.0 * n) * (2.0 * n + 1.0));
    sum += term;
  }
  return sum;
}
constexpr std::array<int16_t, 91> kSinQ14 = [] {
  std::array<int16_t, 91> t{};
  for (int d = 0; d <= 90; ++d) t[d] = static_cast<int16_t>(taylorSin(d * kPi / 180.0) * 16384.0 + 0.5);
  return t;
}();
int sinQ14(int deg) {
  deg %= 360;
  if (deg < 0) deg += 360;
  if (deg <= 90) return kSinQ14[deg];
  if (deg <= 180) return kSinQ14[180 - deg];
  if (deg <= 270) return -kSinQ14[deg - 180];
  return -kSinQ14[360 - deg];
}
int cosQ14(const int deg) { return sinQ14(deg + 90); }

// The app's progress ring: a thin track with the read share drawn thick,
// clockwise from 12 o'clock.
void drawProgressRing(const GfxRenderer& renderer, const int cx, const int cy, const int radius, const int percent) {
  drawCircleOutline(renderer, cx, cy, radius, 1);
  const int sweep = std::clamp(percent, 0, 100) * 360 / 100;
  if (sweep <= 0) {
    renderer.fillRoundedRect(cx - 2, cy - radius - 1, 4, 4, 2, Color::Black);  // a dot at the start
    return;
  }
  int prevX = cx;
  int prevY = cy - radius;
  for (int deg = 6; deg <= sweep + 5; deg += 6) {
    const int d = std::min(deg, sweep);
    const int x = cx + (radius * cosQ14(270 + d) + 8192) / 16384;
    const int y = cy + (radius * sinQ14(270 + d) + 8192) / 16384;
    renderer.drawLine(prevX, prevY, x, y, kRingPen, true);
    prevX = x;
    prevY = y;
    if (d >= sweep) break;
  }
}

// The app's round menu button: three lines in a circle.
void drawMenuButton(const GfxRenderer& renderer, const Rect& r, const bool selected) {
  const int cx = r.x + r.width / 2;
  const int cy = r.y + r.height / 2;
  drawCircleOutline(renderer, cx, cy, r.width / 2, selected ? kSelectedStroke : 1);
  for (int i = -1; i <= 1; ++i) renderer.fillRect(cx - 8, cy + i * 6 - 1, 16, 2, true);
}

// The app's round upload button: a filled circle with an up arrow over a tray.
void drawUploadButton(const GfxRenderer& renderer, const Rect& r, const bool selected) {
  const int cx = r.x + r.width / 2;
  const int cy = r.y + r.height / 2;
  renderer.fillRoundedRect(r.x, r.y, r.width, r.height, r.width / 2, Color::Black);
  if (selected) drawCircleOutline(renderer, cx, cy, r.width / 2 + 3, 2);
  renderer.fillRect(cx - 1, cy - 9, 2, 12, false);  // shaft
  renderer.drawLine(cx - 5, cy - 4, cx, cy - 9, 2, false);
  renderer.drawLine(cx + 5, cy - 4, cx, cy - 9, 2, false);
  renderer.fillRect(cx - 8, cy + 6, 16, 2, false);  // tray
  renderer.fillRect(cx - 8, cy + 2, 2, 6, false);
  renderer.fillRect(cx + 6, cy + 2, 2, 6, false);
}

// "(+) My Bookshelf                 All ▾"
void drawShelfHeader(const GfxRenderer& renderer, const Rect& r) {
  const int cy = r.y + r.height / 2;
  const int px = r.x + kPlusD / 2;
  drawCircleOutline(renderer, px, cy, kPlusD / 2, 1);
  renderer.fillRect(px - 6, cy - 1, 12, 2, true);
  renderer.fillRect(px - 1, cy - 6, 2, 12, true);
  const int titleH = renderer.getLineHeight(kTitleFontId);
  renderer.drawText(kTitleFontId, r.x + kPlusD + 14, cy - titleH / 2, tr(STR_BFT_MY_BOOKSHELF), true,
                    EpdFontFamily::BOLD);
  // "All" with a chevron, as the app's filter.
  const char* all = tr(STR_BFT_ALL);
  const int allW = renderer.getTextWidth(kBodyFontId, all);
  const int bodyH = renderer.getLineHeight(kBodyFontId);
  const int ax = r.x + r.width - allW - 16;
  renderer.drawText(kBodyFontId, ax, cy - bodyH / 2, all, true);
  const int chx = r.x + r.width - 10;
  renderer.drawLine(chx - 5, cy - 2, chx, cy + 3, 2, true);
  renderer.drawLine(chx, cy + 3, chx + 5, cy - 2, 2, true);
}

// A section line: "▾ All Content" or "▸ Authors  T. Kingfisher, …", with
// "View all" at the right. `detail` (may be null) follows the title in the
// regular face, cut to the room left. Returns the "View all" rect.
Rect drawSectionLine(const GfxRenderer& renderer, const Rect& r, const char* title, const bool open,
                     const char* detail = nullptr) {
  const int cy = r.y + r.height / 2;
  const int bodyH = renderer.getLineHeight(kBodyFontId);
  // The disclosure triangle.
  int xs[3];
  int ys[3];
  if (open) {
    xs[0] = r.x;
    ys[0] = cy - 4;
    xs[1] = r.x + 10;
    ys[1] = cy - 4;
    xs[2] = r.x + 5;
    ys[2] = cy + 4;
  } else {
    xs[0] = r.x + 1;
    ys[0] = cy - 5;
    xs[1] = r.x + 9;
    ys[1] = cy;
    xs[2] = r.x + 1;
    ys[2] = cy + 5;
  }
  renderer.fillPolygon(xs, ys, 3, true);
  const char* viewAll = tr(STR_BFT_VIEW_ALL);
  const int viewW = renderer.getTextWidth(kBodyFontId, viewAll, EpdFontFamily::BOLD);
  const Rect link{r.x + r.width - viewW - 8, r.y, viewW + 8, r.height};
  renderer.drawText(kBodyFontId, link.x + 8, cy - bodyH / 2, viewAll, true, EpdFontFamily::BOLD);
  const int textX = r.x + 18;
  const int textW = link.x - textX - 8;
  const std::string fitted = renderer.truncatedText(kBodyFontId, title, textW, EpdFontFamily::BOLD);
  renderer.drawText(kBodyFontId, textX, cy - bodyH / 2, fitted.c_str(), true, EpdFontFamily::BOLD);
  if (detail != nullptr && detail[0] != '\0') {
    const int titleW = renderer.getTextWidth(kBodyFontId, fitted.c_str(), EpdFontFamily::BOLD) + 10;
    if (textW - titleW > 40) {
      const std::string names = renderer.truncatedText(kSmallFontId, detail, textW - titleW);
      renderer.drawText(kSmallFontId, textX + titleW, cy - renderer.getLineHeight(kSmallFontId) / 2, names.c_str(),
                        true);
    }
  }
  return link;
}

// ---- the shelf names ----

// The newest few authors, series and tags in the library index, each as one
// comma-separated line (out[0..2]), from the first kScanRows rows of its
// newest-first order: a handful of record reads, never a walk. Empty lines
// when the index is off or missing.
constexpr int kScanRows = 24;
constexpr int kNamesPerShelf = 3;

bool iEquals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const char x = a[i];
    const char y = b[i];
    const char lx = (x >= 'A' && x <= 'Z') ? static_cast<char>(x + 32) : x;
    const char ly = (y >= 'A' && y <= 'Z') ? static_cast<char>(y + 32) : y;
    if (lx != ly) return false;
  }
  return true;
}

void readShelfNames(std::string* out) {
  for (int k = 0; k < BookFusionTheme::kShelfSlots; ++k) out[k].clear();
  if (!LibraryScan::indexEnabled()) return;
  library::LibraryIndexFile index;
  if (!index.open(LibraryScan::indexPath())) return;
  const int rows = std::min<int>(index.bookCount(), kScanRows);
  std::string seen[BookFusionTheme::kShelfSlots][kNamesPerShelf];
  int seenN[BookFusionTheme::kShelfSlots] = {0, 0, 0};
  std::string text;
  for (int row = 0; row < rows; ++row) {
    const uint16_t ordinal = index.ordinalForRow(library::SortOrder::RecentDesc, static_cast<uint16_t>(row));
    if (ordinal == 0xFFFF) break;
    library::ClixRecord record{};
    if (!index.readRecord(ordinal, record)) break;
    for (int k = 0; k < BookFusionTheme::kShelfSlots; ++k) {
      if (seenN[k] >= kNamesPerShelf) continue;
      const bool ok = k == 0   ? index.readAuthor(record, text)
                      : k == 1 ? index.readSeries(record, text)
                               : index.readGenre(record, text);
      if (!ok || text.empty()) continue;
      if (k == 2) {
        // Tags come comma-separated; the first one names the shelf.
        const size_t comma = text.find(',');
        if (comma != std::string::npos) text.erase(comma);
        while (!text.empty() && text.back() == ' ') text.pop_back();
        if (text.empty()) continue;
      }
      bool dup = false;
      for (int i = 0; i < seenN[k] && !dup; ++i) dup = iEquals(seen[k][i], text);
      if (!dup) seen[k][seenN[k]++] = text;
    }
    if (index.ioFailed()) break;
  }
  index.close();
  for (int k = 0; k < BookFusionTheme::kShelfSlots; ++k) {
    for (int i = 0; i < seenN[k]; ++i) {
      if (i > 0) out[k] += ", ";
      out[k] += seen[k][i];
    }
  }
}

// ---- the reading card ----

constexpr int kDotD = 10;
constexpr int kDotGap = 10;
constexpr int kChevronH = 22;
constexpr int kChevronPen = 3;
constexpr int kTapPad = 8;  // how far a dot's tap target reaches beyond its glyph

// The carousel's tap targets, recorded by drawReadingCard.
struct CarouselHits {
  Rect prev;
  Rect next;
  Rect peek;
  Rect dots[BookFusionTheme::kCarouselSlots];
};

// A chevron pointing left (dir -1) or right (+1), kChevronH tall, its point
// at (x, cy).
void drawChevron(const GfxRenderer& renderer, const int x, const int cy, const int dir) {
  const int half = kChevronH / 2;
  renderer.drawLine(x - dir * half, cy - half, x, cy, kChevronPen, true);
  renderer.drawLine(x, cy, x - dir * half, cy + half, kChevronPen, true);
}

// The pager row under the strip: a big chevron at each end (the whole end
// of the row is its tap target) and the position dots centred, the shown
// book's filled (each dot a tap target too). Nothing with a single book.
void drawPagerRow(const GfxRenderer& renderer, const Rect& r, const int position, const int count, CarouselHits& hits) {
  if (count <= 1) return;
  const int cy = r.y + r.height / 2;
  const int endW = std::max(kChevronH + 2 * kTapPad, r.width / 5);
  drawChevron(renderer, r.x + endW / 2 - kChevronH / 4, cy, -1);
  drawChevron(renderer, r.x + r.width - endW / 2 + kChevronH / 4, cy, +1);
  hits.prev = Rect{r.x, r.y, endW, r.height};
  hits.next = Rect{r.x + r.width - endW, r.y, endW, r.height};
  const int dotsW = count * kDotD + (count - 1) * kDotGap;
  const int dx0 = r.x + (r.width - dotsW) / 2;
  for (int i = 0; i < count && i < BookFusionTheme::kCarouselSlots; ++i) {
    const int dx = dx0 + i * (kDotD + kDotGap);
    if (i == position) {
      renderer.fillRoundedRect(dx, cy - kDotD / 2, kDotD, kDotD, kDotD / 2, Color::Black);
    } else {
      renderer.drawRoundedRect(dx, cy - kDotD / 2, kDotD, kDotD, 1, kDotD / 2, true);
    }
    hits.dots[i] = Rect{dx - kDotGap / 2, r.y, kDotD + kDotGap, r.height};
  }
}

// One "currently reading" card, kCardW wide from `x`: the cover standing
// proud of its top-left, author, title, the progress ring with "Continue".
// Everything right of `clipRight` is left out, so the next card can start
// where this one ends and be cut by the screen edge, as the app's strip is.
void drawCard(const GfxRenderer& renderer, const int x, const int y, const int h, const RecentBook& book,
              const int thumbHeight, const bool selected, const int clipRight) {
  const int bodyH = renderer.getLineHeight(kBodyFontId);
  const int smallH = renderer.getLineHeight(kSmallFontId);
  const int titleH = renderer.getLineHeight(kTitleFontId);
  const int coverW = (kCardCoverH * 2) / 3;
  const Rect card{x + coverW / 2, y + kCardOverhang, kCardW - coverW / 2, h - kCardOverhang};
  // fillRect clips at the panel edge, so the rounded frame may run past it.
  renderer.drawRoundedRect(card.x, card.y, card.width, card.height, selected ? kSelectedStroke : 1, kRadius, true);

  // The cover, over the card's left edge (always whole: the layout leaves
  // room for the next card's cover).
  const Rect box{x, y, coverW, kCardCoverH};
  renderer.fillRoundedRect(box.x, box.y, box.width, box.height, 6, Color::White);  // knocks out the card edge
  const CoverCache::CoverPlacement place{box, /*bottomAlign=*/false, /*centerX=*/true, "bfcard", 6};
  Rect drawn;
  if (!CoverCache::drawCoverCached(renderer, book, place, thumbHeight, drawn)) {
    renderer.drawRoundedRect(box.x, box.y, box.width, box.height, 1, 6, true);
  }

  // Text to the right of the cover, only what is left of the clip.
  const int tx = box.x + box.width + 14;
  const int tw = std::min(card.x + card.width - 12, clipRight) - tx;
  if (tw < 40) return;
  int ty = card.y + 12;
  if (!book.author.empty()) {
    const std::string author = renderer.truncatedText(kSmallFontId, book.author.c_str(), tw);
    renderer.drawText(kSmallFontId, tx, ty, author.c_str(), true);
  }
  ty += smallH + 2;
  for (const auto& line : renderer.wrappedText(kTitleFontId, bookTitle(book), tw, 2)) {
    renderer.drawText(kTitleFontId, tx, ty, line.c_str(), true, EpdFontFamily::BOLD);
    ty += titleH;
  }
  // The ring and "Continue" along the card's bottom.
  const int ringCy = card.y + card.height - 12 - kRingR - 2;
  const int ringCx = tx + kRingR + 2;
  drawProgressRing(renderer, ringCx, ringCy, kRingR, std::max(0, static_cast<int>(book.progressPercent)));
  const std::string cont =
      renderer.truncatedText(kBodyFontId, tr(STR_BFT_CONTINUE), tw - 2 * kRingR - 14, EpdFontFamily::BOLD);
  renderer.drawText(kBodyFontId, ringCx + kRingR + 12, ringCy - bodyH / 2, cont.c_str(), true, EpdFontFamily::BOLD);
}

// The "currently reading" strip: the book on show as a full card, the next
// one starting right after it and cut by the band's right edge, as the app
// scrolls its cards. Returns the rect that selects the shown book; the cut
// card is the peek target.
Rect drawReadingCard(const GfxRenderer& renderer, const Rect& band, const RecentBook* book, const RecentBook* next,
                     const int thumbHeight, const bool selected, CarouselHits& hits) {
  hits.prev = Rect();
  hits.next = Rect();
  hits.peek = Rect();
  for (Rect& dot : hits.dots) dot = Rect();
  if (book == nullptr) {
    const Rect card{band.x, band.y + kCardOverhang, band.width, band.height - kCardOverhang};
    renderer.drawRoundedRect(card.x, card.y, card.width, card.height, 1, kRadius, true);
    const int bodyH = renderer.getLineHeight(kBodyFontId);
    const std::string empty = renderer.truncatedText(kBodyFontId, tr(STR_NO_RECENT_BOOKS), card.width - 24);
    renderer.drawText(kBodyFontId, card.x + 12, card.y + (card.height - bodyH) / 2, empty.c_str(), true);
    return card;
  }
  const int clipRight = band.x + band.width;
  drawCard(renderer, band.x, band.y, band.height, *book, thumbHeight, selected, clipRight);
  if (next != nullptr) {
    const int nx = band.x + kCardW + kCardGap;
    drawCard(renderer, nx, band.y, band.height, *next, thumbHeight, false, clipRight);
    // The band's right margin is erased so the cut card ends cleanly at the
    // edge, as the app's strip does under its screen edge.
    hits.peek = Rect{nx, band.y, std::max(1, clipRight - nx), band.height};
  }
  return Rect{band.x, band.y, kCardW, band.height};
}

// ---- the cover row ----

// Up to four covers with author over title under each, for the books at the
// given recentBooks indices. Records each tile's rect in tilesOut.
int drawCoverRow(const GfxRenderer& renderer, const Rect& r, const std::vector<RecentBook>& books, const int* indices,
                 const int n, const int thumbHeight, const int selectorIndex, Rect* tilesOut) {
  const int smallH = renderer.getLineHeight(kSmallFontId);
  const int slotW = (r.width - (BookFusionTheme::kRowSlots - 1) * kRowGap) / BookFusionTheme::kRowSlots;
  const int coverW = std::min(slotW, (kRowCoverH * 2) / 3);
  const int count = std::min(n, BookFusionTheme::kRowSlots);
  for (int k = 0; k < BookFusionTheme::kRowSlots; ++k) tilesOut[k] = Rect{};
  if (count <= 0) {
    const std::string empty = renderer.truncatedText(kSmallFontId, tr(STR_NO_RECENT_BOOKS), r.width);
    renderer.drawText(kSmallFontId, r.x, r.y, empty.c_str(), true);
    return 0;
  }
  for (int k = 0; k < count; ++k) {
    const RecentBook& book = books[indices[k]];
    const int sx = r.x + k * (slotW + kRowGap);
    const Rect box{sx, r.y, coverW, kRowCoverH};
    const CoverCache::CoverPlacement place{box, /*bottomAlign=*/true, /*centerX=*/false, "bfrow", 4};
    Rect drawn;
    if (!CoverCache::drawCoverCached(renderer, book, place, thumbHeight, drawn)) {
      drawn = box;
      renderer.drawRoundedRect(box.x, box.y, box.width, box.height, 1, 4, true);
    }
    if (indices[k] == selectorIndex) {
      renderer.drawRoundedRect(drawn.x - 3, drawn.y - 3, drawn.width + 6, drawn.height + 6, 2, 6, true);
    }
    int y = r.y + kRowCoverH + 4;
    if (!book.author.empty()) {
      const std::string author = renderer.truncatedText(kSmallFontId, book.author.c_str(), slotW);
      renderer.drawText(kSmallFontId, sx, y, author.c_str(), true);
    }
    y += smallH;
    const std::string title = renderer.truncatedText(kSmallFontId, bookTitle(book), slotW, EpdFontFamily::BOLD);
    renderer.drawText(kSmallFontId, sx, y, title.c_str(), true, EpdFontFamily::BOLD);
    tilesOut[k] = Rect{sx, r.y, slotW, r.height};
  }
  return count;
}

}  // namespace

void BookFusionTheme::drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                          const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                          bool& bufferRestored, std::function<bool()> storeCoverBuffer) const {
  (void)bufferRestored;
  (void)storeCoverBuffer;
  const ThemeMetrics& metrics = themeMetrics();
  const Layout l = computeLayout(renderer, rect, metrics);
  // No snapshot (see BookFusionMetrics::values): every frame is drawn whole,
  // so tell HomeActivity there is nothing to restore.
  coverRendered = false;
  coverBufferStored = false;

  // The header: the round menu button, the title, the round upload button.
  // Their selection is drawn by drawButtonMenu, which knows the menu.
  menuButton = Rect{l.header.x, l.header.y, kRoundButtonD, kRoundButtonD};
  uploadButton = Rect{l.header.x + l.header.width - kRoundButtonD, l.header.y, kRoundButtonD, kRoundButtonD};
  tabRow = l.tabs;
  const int titleH = renderer.getLineHeight(kTitleFontId);
  renderer.drawText(kTitleFontId, l.header.x + kRoundButtonD + 14, l.header.y + (kHeaderH - titleH) / 2,
                    tr(STR_BFT_BOOKSHELF), true, EpdFontFamily::BOLD);

  // Welcome.
  renderer.drawText(kTitleFontId, l.welcome.x, l.welcome.y, tr(STR_BFT_WELCOME), true, EpdFontFamily::BOLD);
  renderer.drawText(kBodyFontId, l.welcome.x, l.welcome.y + titleH, tr(STR_BFT_CURRENTLY_READING), true);

  // The carousel: the leading books that are in the recents store (the ones
  // being read), up to kCarouselSlots. The row gets the rest.
  const std::vector<RecentBook>& recents = RECENT_BOOKS.getBooks();
  carouselCount = 0;
  while (carouselCount < kCarouselSlots && carouselCount < static_cast<int>(recentBooks.size())) {
    const std::string& path = recentBooks[carouselCount].path;
    const bool isRecent =
        std::any_of(recents.begin(), recents.end(), [&path](const RecentBook& b) { return b.path == path; });
    if (!isRecent) break;
    ++carouselCount;
  }
  if (carouselCount == 0 && !recentBooks.empty()) carouselCount = 1;  // a library pick stands in
  // The card follows the selector while it is on the carousel, else keeps its place.
  if (selectorIndex >= 0 && selectorIndex < carouselCount) shownCarousel = selectorIndex;
  shownCarousel = std::clamp(shownCarousel, 0, std::max(0, carouselCount - 1));
  const RecentBook* book = carouselCount > 0 ? &recentBooks[shownCarousel] : nullptr;
  const RecentBook* next = shownCarousel + 1 < carouselCount ? &recentBooks[shownCarousel + 1] : nullptr;
  CarouselHits hits;
  readingCard = drawReadingCard(renderer, l.card, book, next, metrics.homeCoverHeight,
                                book != nullptr && selectorIndex == shownCarousel, hits);
  drawPagerRow(renderer, l.pager, shownCarousel, carouselCount, hits);
  carouselPrev = hits.prev;
  carouselNext = hits.next;
  carouselPeek = hits.peek;
  for (int k = 0; k < kCarouselSlots; ++k) carouselDots[k] = hits.dots[k];

  drawShelfHeader(renderer, l.shelfHeader);
  viewAllLink = drawSectionLine(renderer, l.section, tr(STR_BFT_ALL_CONTENT), true);

  int indices[kRowSlots];
  int n = 0;
  for (int i = carouselCount; i < static_cast<int>(recentBooks.size()) && n < kRowSlots; ++i) indices[n++] = i;
  const int shown =
      drawCoverRow(renderer, l.row, recentBooks, indices, n, metrics.homeCoverHeight, selectorIndex, rowTiles);
  for (int k = 0; k < kRowSlots; ++k) rowBook[k] = k < shown ? indices[k] : -1;

  // The shelves: Authors, Series, Tags, as many as fit. Drawn by
  // drawButtonMenu, which knows which menu item each one is.
  shelfCount = std::clamp(l.shelves.height / kShelfRowH, 0, kShelfSlots);
  for (int k = 0; k < shelfCount; ++k) {
    shelfRows[k] = Rect{l.shelves.x, l.shelves.y + k * kShelfRowH, l.shelves.width, kShelfRowH};
  }
  if (shelfNamesStale) {
    readShelfNames(shelfNames);
    shelfNamesStale = false;
  }
}

// The menu is drawn as the two header buttons (Settings, File Transfer) and
// the tab row (the rest, Library first as the app's "All Content" pill). Runs
// after drawRecentBookCover, which recorded the rects.
void BookFusionTheme::drawButtonMenu(GfxRenderer& renderer, Rect rect, const int buttonCount, const int selectedIndex,
                                     const std::function<std::string(int index)>& buttonLabel,
                                     const std::function<UIIcon(int index)>& rowIcon) const {
  (void)rect;
  settingsMenuIndex = -1;
  transferMenuIndex = -1;
  libraryMenuIndex = -1;
  for (int& index : tabMenuIndex) index = -1;
  for (int& index : shelfMenuIndex) index = -1;
  if (buttonCount <= 0 || tabRow.width <= 0) return;

  int placed = 0;
  for (int i = 0; i < buttonCount; ++i) {
    const UIIcon icon = rowIcon != nullptr ? rowIcon(i) : UIIcon::None;
    if (settingsMenuIndex < 0 && icon == UIIcon::Settings) {
      settingsMenuIndex = i;
    } else if (transferMenuIndex < 0 && icon == UIIcon::Transfer) {
      transferMenuIndex = i;
    } else if (icon == UIIcon::Authors) {
      shelfMenuIndex[0] = i;
    } else if (icon == UIIcon::Series) {
      shelfMenuIndex[1] = i;
    } else if (icon == UIIcon::Tags) {
      shelfMenuIndex[2] = i;
    } else if (placed < kTabSlots) {
      if (icon == UIIcon::Library) libraryMenuIndex = i;
      tabMenuIndex[placed++] = i;
    }
  }
  drawMenuButton(renderer, menuButton, settingsMenuIndex >= 0 && selectedIndex == settingsMenuIndex);
  drawUploadButton(renderer, uploadButton, transferMenuIndex >= 0 && selectedIndex == transferMenuIndex);

  // The tab row: the first tab in a pill as the app's "All Content" filter,
  // the rest plain; the selected one filled with its label knocked out. The
  // labels drop to the small font when they do not all fit (a translation).
  int fontId = kBodyFontId;
  if (buttonLabel != nullptr) {
    int total = 0;
    for (int k = 0; k < kTabSlots; ++k) {
      if (tabMenuIndex[k] < 0) continue;
      total += renderer.getTextWidth(fontId, buttonLabel(tabMenuIndex[k]).c_str()) + 2 * kTabPadX + kTabGap;
    }
    if (total - kTabGap > tabRow.width) fontId = kSmallFontId;
  }
  const int bodyH = renderer.getLineHeight(fontId);
  int x = tabRow.x;
  for (int k = 0; k < kTabSlots; ++k) {
    tabPills[k] = Rect{};
    const int i = tabMenuIndex[k];
    if (i < 0 || buttonLabel == nullptr) continue;
    const std::string label = buttonLabel(i);
    const int remaining = tabRow.x + tabRow.width - x;
    if (remaining < 40) break;
    const std::string fitted = renderer.truncatedText(fontId, label.c_str(), remaining - 2 * kTabPadX);
    const int w = renderer.getTextWidth(fontId, fitted.c_str()) + 2 * kTabPadX;
    const Rect pill{x, tabRow.y, w, tabRow.height};
    tabPills[k] = pill;
    const bool selected = i == selectedIndex;
    if (selected) {
      renderer.fillRoundedRect(pill.x, pill.y, pill.width, pill.height, pill.height / 2, Color::Black);
    } else if (k == 0) {
      renderer.drawRoundedRect(pill.x, pill.y, pill.width, pill.height, 1, pill.height / 2, true);
    }
    renderer.drawText(fontId, pill.x + kTabPadX, pill.y + (pill.height - bodyH) / 2, fitted.c_str(), !selected);
    x += w + kTabGap;
  }

  // The shelf rows: "▸ Authors  T. Kingfisher, …   View all", the selected
  // one outlined. A row whose menu item is missing still shows its names
  // and opens the Library on a tap.
  const StrId shelfTitles[kShelfSlots] = {StrId::STR_AUTHORS, StrId::STR_SERIES, StrId::STR_TAGS};
  for (int k = 0; k < shelfCount; ++k) {
    const Rect& row = shelfRows[k];
    renderer.fillRect(row.x, row.y, row.width, 1, true);
    drawSectionLine(renderer, row, I18n::getInstance().get(shelfTitles[k]), false, shelfNames[k].c_str());
    if (shelfMenuIndex[k] >= 0 && shelfMenuIndex[k] == selectedIndex) {
      renderer.drawRoundedRect(row.x - 6, row.y + 2, row.width + 12, row.height - 4, 2, 8, true);
    }
  }
  if (shelfCount > 0) {
    const Rect& last = shelfRows[shelfCount - 1];
    renderer.fillRect(last.x, last.y + last.height - 1, last.width, 1, true);
  }
}
