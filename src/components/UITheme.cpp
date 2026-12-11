#include "UITheme.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>

#include <memory>

#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "components/themes/BaseTheme.h"
#include "components/themes/bookfusion/BookFusionTheme.h"
#include "components/themes/bookshelf/BookshelfTheme.h"
#include "components/themes/dashboard/DashboardTheme.h"
#include "components/themes/licorice/LicoriceTheme.h"
#include "components/themes/lyra/Lyra3CoversTheme.h"
#include "components/themes/lyra/LyraCarouselTheme.h"
#include "components/themes/lyra/LyraTheme.h"
#include "fontIds.h"

namespace {
constexpr int SKIP_PAGE_MS = 700;
}  // namespace

UITheme UITheme::instance;

UITheme::UITheme() {
  auto themeType = static_cast<CrossPointSettings::UI_THEME>(SETTINGS.uiTheme);
  setTheme(themeType);
}

void UITheme::reload() {
  auto themeType = static_cast<CrossPointSettings::UI_THEME>(SETTINGS.uiTheme);
  setTheme(themeType);
}

void UITheme::setTheme(CrossPointSettings::UI_THEME type) {
  switch (type) {
    case CrossPointSettings::UI_THEME::CLASSIC:
      LOG_DBG("UI", "Using Classic theme");
      currentTheme = std::make_unique<BaseTheme>();
      break;
    case CrossPointSettings::UI_THEME::LYRA:
      LOG_DBG("UI", "Using Lyra theme");
      currentTheme = std::make_unique<LyraTheme>();
      break;
    case CrossPointSettings::UI_THEME::LYRA_3_COVERS:
    case CrossPointSettings::UI_THEME::LYRA_LIBRARY:  // retired: Library is a home menu row on every theme now
      LOG_DBG("UI", "Using Lyra 3 Covers theme");
      currentTheme = std::make_unique<Lyra3CoversTheme>();
      break;
    case CrossPointSettings::UI_THEME::LYRA_CAROUSEL:
      LOG_DBG("UI", "Using Lyra Carousel theme");
      currentTheme = std::make_unique<LyraCarouselTheme>();
      break;
    case CrossPointSettings::UI_THEME::DASHBOARD:
      LOG_DBG("UI", "Using Dashboard theme");
      currentTheme = std::make_unique<DashboardTheme>();
      break;
    case CrossPointSettings::UI_THEME::BOOKSHELF:
      LOG_DBG("UI", "Using Bookshelf theme");
      currentTheme = std::make_unique<BookshelfTheme>();
      break;
    case CrossPointSettings::UI_THEME::LICORICE:
      LOG_DBG("UI", "Using Licorice theme");
      currentTheme = std::make_unique<LicoriceTheme>();
      break;
    case CrossPointSettings::UI_THEME::BOOKFUSION:
      LOG_DBG("UI", "Using BookFusion theme");
      currentTheme = std::make_unique<BookFusionTheme>();
      break;
    default:
      LOG_DBG("UI", "Unknown theme %d, falling back to Lyra", static_cast<int>(type));
      currentTheme = std::make_unique<LyraTheme>();
      break;
  }
  // Single source of truth: the metrics activities read (getMetrics) are the
  // ones the theme itself draws and hit-tests with. A second hardcoded mapping
  // here silently disagreed with BaseTheme::themeMetrics() for the 3-cover
  // themes, which broke home-screen tap targets.
  currentMetrics = &currentTheme->themeMetrics();
}

int UITheme::getNumberOfItemsPerPage(const GfxRenderer& renderer, bool hasHeader, bool hasTabBar, bool hasButtonHints,
                                     bool hasSubtitle, int extraReservedHeight) {
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  int reservedHeight = metrics.topPadding;
  if (hasHeader) {
    reservedHeight += metrics.headerHeight + metrics.verticalSpacing;
  }
  if (hasTabBar) {
    reservedHeight += metrics.tabBarHeight;
  }
  if (hasButtonHints) {
    reservedHeight += metrics.verticalSpacing + metrics.buttonHintsHeight;
  }
  // Every list gives its bottom strip to the page counter (BaseTheme::
  // pageIndicatorRect), so the screen-side page maths has to give it up too --
  // otherwise a screen pages by one count and drawList draws by another.
  const int availableHeight =
      renderer.getScreenHeight() - reservedHeight - extraReservedHeight - metrics.pageIndicatorHeight;
  int rowHeight = hasSubtitle ? metrics.listWithSubtitleRowHeight : metrics.listRowHeight;
  return availableHeight / rowHeight;
}

std::string UITheme::getCoverThumbPath(std::string coverBmpPath, int coverHeight) {
  size_t pos = coverBmpPath.find("[HEIGHT]", 0);
  if (pos != std::string::npos) {
    coverBmpPath.replace(pos, 8, std::to_string(coverHeight));
  }
  return coverBmpPath;
}

namespace {
// Derived from the metrics tables themselves so a theme's height cannot drift
// out of this list silently. A new theme with a new homeCoverHeight must be
// added here — the static_assert fires if the count stops matching.
constexpr int kCoverThumbHeights[] = {
    // DashboardMetrics, BookshelfMetrics, LicoriceMetrics and BookFusionMetrics deliberately
    // reuse BaseMetrics' height, so they add no entry here.
    BaseMetrics::values.homeCoverHeight,
    LyraMetrics::values.homeCoverHeight,
    LyraCarouselMetrics::values.homeCoverHeight,
};
static_assert(sizeof(kCoverThumbHeights) / sizeof(kCoverThumbHeights[0]) == UITheme::COVER_THUMB_HEIGHT_COUNT,
              "COVER_THUMB_HEIGHT_COUNT must match kCoverThumbHeights");
}  // namespace

const int* UITheme::getCoverThumbHeights() { return kCoverThumbHeights; }

UIIcon UITheme::getFileIcon(const std::string& filename) {
  if (filename.back() == '/') {
    return Folder;
  }
  if (FsHelpers::hasEpubExtension(filename) || FsHelpers::hasXtcExtension(filename) ||
      FsHelpers::hasPdfExtension(filename)) {
    return Book;
  }
  if (FsHelpers::hasTxtExtension(filename) || FsHelpers::hasMarkdownExtension(filename)) {
    return Text;
  }
  if (FsHelpers::hasImageExtension(filename)) {
    return Image;
  }
  return File;
}

bool UITheme::statusBarHasElements(const StatusBarSide side) {
  const bool top = side == StatusBarSide::Top;
  for (uint8_t element = 0; element < CrossPointSettings::STATUS_BAR_ELEMENT_COUNT; element++) {
    if (SETTINGS.statusBarPos(element, top) != CrossPointSettings::SB_POS_HIDE) return true;
  }
  return false;
}

int UITheme::getStatusBarFontId() {
  switch (SETTINGS.statusBarTextSize) {
    case CrossPointSettings::SB_TEXT_MEDIUM:
      return UI_10_FONT_ID;
    case CrossPointSettings::SB_TEXT_LARGE:
      return UI_12_FONT_ID;
    default:
      return SMALL_FONT_ID;
  }
}

int UITheme::getStatusBarTextExtraHeight() {
  // Ascender growth over the Small font the lane was sized for: Noto Sans 8 is
  // 18px, Ubuntu 10 is 20px, Ubuntu 12 is 24px (lib/EpdFont/builtinFonts).
  // Constants rather than a renderer lookup because the reader asks for the bar
  // height while computing margins, and they must agree with the draw exactly.
  switch (SETTINGS.statusBarTextSize) {
    case CrossPointSettings::SB_TEXT_MEDIUM:
      return 2;
    case CrossPointSettings::SB_TEXT_LARGE:
      return 6;
    default:
      return 0;
  }
}

int UITheme::getStatusBarTextLaneHeight() {
  return UITheme::getInstance().getMetrics().statusBarVerticalMargin + getStatusBarTextExtraHeight();
}

int UITheme::getStatusBarHeight(const StatusBarSide side) {
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();

  // The text lane is reserved when any positionable element is placed on this
  // bar; the fill bar reserves its own strip beyond it (below for the bottom
  // bar, above for the top bar).
  const bool showStatusBar = statusBarHasElements(side);
  const int progressBarHeight = getProgressBarHeight(side);
  // User-adjustable extra gap between the bar and the body text; reserved only
  // when something is shown. One setting serves both bars.
  const uint8_t topMarginSetting = SETTINGS.statusBarTopMargin > CrossPointSettings::STATUS_BAR_TOP_MARGIN_MAX
                                       ? CrossPointSettings::STATUS_BAR_TOP_MARGIN_MAX
                                       : SETTINGS.statusBarTopMargin;
  const int topMargin = (showStatusBar || progressBarHeight > 0) ? topMarginSetting : 0;
  return topMargin + (showStatusBar ? (getStatusBarTextLaneHeight() + metrics.statusBarContentGap) : 0) +
         progressBarHeight;
}

int UITheme::getStatusBarHeight() { return getStatusBarHeight(StatusBarSide::Bottom); }

int UITheme::getTopStatusBarHeight() { return getStatusBarHeight(StatusBarSide::Top); }

namespace {
const char* bookOptionLabel(int optionId, const bool pinned) {
  switch (optionId) {
    case UITheme::BOOK_OPT_PIN:
      return pinned ? tr(STR_UNPIN_FROM_SHELF) : tr(STR_PIN_TO_SHELF);
    case UITheme::BOOK_OPT_MARK_READ:
      return tr(STR_MARK_AS_READ);
    case UITheme::BOOK_OPT_RESET_PROGRESS:
      return tr(STR_RESET_PROGRESS);
    case UITheme::BOOK_OPT_SHELVE:
      return tr(STR_REMOVE_FROM_RECENTS);
    case UITheme::BOOK_OPT_DELETE:
      return tr(STR_DELETE_FROM_DEVICE);
    case UITheme::BOOK_OPT_REINDEX:
      return tr(STR_DELETE_CACHE);
    case UITheme::BOOK_OPT_DELETE_CLIPPINGS:
      return tr(STR_DELETE_CLIPPINGS);
    case UITheme::BOOK_OPT_BOOK_INFO:
      return tr(STR_BOOK_INFO);
    case UITheme::BOOK_OPT_SYNC:
      return tr(STR_SYNC_BOOK);
    case UITheme::BOOK_OPT_RENAME:
      return tr(STR_RENAME);
    default:
      return "";
  }
}
}  // namespace

int UITheme::getVisibleBookOptions(int* ids, int maxIds, const bool includeDeleteClippings, const bool fileOnly,
                                   const bool includeSync) {
  int n = 0;
  const auto add = [&](int id) {
    if (n < maxIds) ids[n++] = id;
  };
  if (fileOnly) {
    add(BOOK_OPT_RENAME);
    add(BOOK_OPT_DELETE);
    return n;
  }
  add(BOOK_OPT_BOOK_INFO);  // First: the most common, least destructive action
  add(BOOK_OPT_MARK_READ);
  if (includeSync) add(BOOK_OPT_SYNC);
  add(BOOK_OPT_RESET_PROGRESS);
  if (getInstance().getMetrics().homePinnedBooks) add(BOOK_OPT_PIN);
  add(BOOK_OPT_SHELVE);
  add(BOOK_OPT_RENAME);
  add(BOOK_OPT_DELETE);
  if (includeDeleteClippings) add(BOOK_OPT_DELETE_CLIPPINGS);
  if (SETTINGS.devMode) add(BOOK_OPT_REINDEX);  // "Delete Book Cache" — testing only
  return n;
}

UITheme::BookOptionsPopupLayout UITheme::drawBookOptionsPopup(GfxRenderer& renderer, const char* title,
                                                              const char* author, const char* folderPath,
                                                              int progressPercent, int selectedOptionIndex,
                                                              const bool includeDeleteClippings, const bool pinned,
                                                              const bool fileOnly, const bool includeSync) {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  constexpr int POPUP_W = 420;
  constexpr int BORDER = 2;
  constexpr int H_PAD = 14;
  constexpr int INFO_H = 28;
  // A plain file has no author or progress to show: just its folder.
  const int INFO_COUNT = fileOnly ? 1 : 3;
  constexpr int OPTION_H = 34;
  constexpr int LINE_V_PAD = 6;

  const auto titleLines = renderer.wrappedText(UI_10_FONT_ID, title, POPUP_W - H_PAD * 2, 2);
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
  const int titleBlockH = LINE_V_PAD + static_cast<int>(titleLines.size()) * lineH + LINE_V_PAD;

  int ids[BOOK_OPTIONS_COUNT];
  const int optionCount = getVisibleBookOptions(ids, BOOK_OPTIONS_COUNT, includeDeleteClippings, fileOnly, includeSync);
  const int popupH = titleBlockH + INFO_COUNT * INFO_H + optionCount * OPTION_H + H_PAD;
  const int px = (pageWidth - POPUP_W) / 2;
  const int py = (pageHeight - popupH) / 2;

  renderer.fillRect(px, py, POPUP_W, popupH, false);
  renderer.drawRect(px, py, POPUP_W, popupH, BORDER, true);

  for (int i = 0; i < static_cast<int>(titleLines.size()); i++) {
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + LINE_V_PAD + i * lineH, titleLines[i].c_str(), true);
  }
  renderer.drawLine(px + BORDER, py + titleBlockH, px + POPUP_W - BORDER - 1, py + titleBlockH);

  const std::string truncFolder = renderer.truncatedText(UI_10_FONT_ID, folderPath, POPUP_W - H_PAD * 2);
  if (fileOnly) {
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + titleBlockH + (INFO_H - lineH) / 2, truncFolder.c_str());
  } else {
    char infoBuf[80];
    snprintf(infoBuf, sizeof(infoBuf), "%s: %s", tr(STR_BOOK_INFO_AUTHOR), (author && author[0]) ? author : "--");
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + titleBlockH + (INFO_H - lineH) / 2, infoBuf);

    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + titleBlockH + INFO_H + (INFO_H - lineH) / 2, truncFolder.c_str());

    if (progressPercent < 0) {
      snprintf(infoBuf, sizeof(infoBuf), "%s: %s", tr(STR_BOOK_INFO_PROGRESS), tr(STR_BOOK_INFO_NOT_STARTED));
    } else {
      snprintf(infoBuf, sizeof(infoBuf), "%s: %d%%", tr(STR_BOOK_INFO_PROGRESS), progressPercent);
    }
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + titleBlockH + INFO_H * 2 + (INFO_H - lineH) / 2, infoBuf);
  }

  renderer.drawLine(px + BORDER, py + titleBlockH + INFO_COUNT * INFO_H, px + POPUP_W - BORDER - 1,
                    py + titleBlockH + INFO_COUNT * INFO_H);

  for (int i = 0; i < optionCount; i++) {
    const int optY = py + titleBlockH + INFO_COUNT * INFO_H + i * OPTION_H;
    if (i == selectedOptionIndex) {
      renderer.fillRect(px + BORDER, optY, POPUP_W - BORDER * 2, OPTION_H, true);
    }
    renderer.drawText(UI_10_FONT_ID, px + H_PAD * 2, optY + (OPTION_H - lineH) / 2, bookOptionLabel(ids[i], pinned),
                      i != selectedOptionIndex);
  }

  return {Rect{px, py, POPUP_W, popupH}, py + titleBlockH + INFO_COUNT * INFO_H, OPTION_H};
}

void UITheme::drawSyncProgressPopup(GfxRenderer& renderer, const char* title, const char* statusMessage,
                                    const bool dark) {
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  constexpr int POPUP_W = 320;
  constexpr int BORDER = 2;
  constexpr int H_PAD = 16;
  constexpr int LINE_V_PAD = 12;
  // Lines a status may take: a sync lists the progress, clippings, highlights,
  // bookmarks and Hardcover, a line each.
  constexpr int MAX_STATUS_LINES = 8;

  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);

  // Calculate height based on content
  const auto titleLines = renderer.wrappedText(UI_10_FONT_ID, title, POPUP_W - H_PAD * 2, 2);
  const int titleBlockH = LINE_V_PAD + static_cast<int>(titleLines.size()) * lineH + LINE_V_PAD;

  // Callers separate the parts of a message with '\n'. The glyph renderer has
  // no glyph for codepoint 10 and wrappedText doesn't treat it as a break, so
  // each part is wrapped on its own and starts a new line. Heap: one small
  // vector of short strings for the duration of the draw.
  std::vector<std::string> statusLines;
  statusLines.reserve(MAX_STATUS_LINES);
  {
    const char* part = statusMessage ? statusMessage : "";
    while (static_cast<int>(statusLines.size()) < MAX_STATUS_LINES) {
      const char* end = part;
      while (*end && *end != '\n' && *end != '\r') ++end;
      char segment[128];
      snprintf(segment, sizeof(segment), "%.*s", static_cast<int>(end - part), part);
      const int room = MAX_STATUS_LINES - static_cast<int>(statusLines.size());
      for (auto& line : renderer.wrappedText(UI_10_FONT_ID, segment, POPUP_W - H_PAD * 2, room)) {
        statusLines.push_back(std::move(line));
      }
      while (*end == '\n' || *end == '\r') ++end;
      if (*end == '\0') break;
      part = end;
    }
  }
  const int statusBlockH = LINE_V_PAD + static_cast<int>(statusLines.size()) * lineH + LINE_V_PAD;

  const int popupH = titleBlockH + statusBlockH + H_PAD;
  const int px = (pageWidth - POPUP_W) / 2;
  const int py = (pageHeight - popupH) / 2;

  // Draw popup background and border. `ink` is the text/border colour and the
  // card is filled with its opposite.
  const bool ink = !dark;
  renderer.fillRect(px, py, POPUP_W, popupH, !ink);
  renderer.drawRect(px, py, POPUP_W, popupH, BORDER, ink);

  // Draw title
  for (int i = 0; i < static_cast<int>(titleLines.size()); i++) {
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + LINE_V_PAD + i * lineH, titleLines[i].c_str(), ink);
  }

  // Draw separator line
  renderer.drawLine(px + BORDER, py + titleBlockH, px + POPUP_W - BORDER - 1, py + titleBlockH, ink);

  // Draw status message
  for (int i = 0; i < static_cast<int>(statusLines.size()); i++) {
    renderer.drawText(UI_10_FONT_ID, px + H_PAD, py + titleBlockH + LINE_V_PAD + i * lineH, statusLines[i].c_str(),
                      ink);
  }
}

int UITheme::getProgressBarHeight(const StatusBarSide side) {
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  const uint8_t mode = side == StatusBarSide::Top ? SETTINGS.statusBarTopProgressBar : SETTINGS.statusBarProgressBar;
  const uint8_t thickness =
      side == StatusBarSide::Top ? SETTINGS.statusBarTopProgressBarThickness : SETTINGS.statusBarProgressBarThickness;
  const bool showProgressBar = mode != CrossPointSettings::STATUS_BAR_PROGRESS_BAR::HIDE_PROGRESS;
  return showProgressBar ? (((thickness + 1) * 2) + metrics.progressBarMarginTop) : 0;
}

int UITheme::getProgressBarHeight() { return getProgressBarHeight(StatusBarSide::Bottom); }

UITheme::HintReserve UITheme::getHintReserve(const GfxRenderer& renderer, const int sideGutter,
                                             const int invertedTopGutter) {
#if FREEINK_CAP_TOUCH
  // The action bar is drawn in the logical frame, so it is at the bottom in
  // every orientation. Reserving a side gutter here would be dead space.
  (void)sideGutter;
  (void)invertedTopGutter;
  return {0, 0, 0, UITheme::getInstance().getMetrics().buttonHintsHeight};
#else
  const int barHeight = UITheme::getInstance().getMetrics().buttonHintsHeight;
  switch (renderer.getOrientation()) {
    case GfxRenderer::Orientation::Portrait:
      return {0, 0, 0, barHeight};
    case GfxRenderer::Orientation::PortraitInverted:
      return {0, 0, invertedTopGutter, 0};
    case GfxRenderer::Orientation::LandscapeClockwise:
      return {sideGutter, 0, 0, 0};
    case GfxRenderer::Orientation::LandscapeCounterClockwise:
      return {0, sideGutter, 0, 0};
  }
  return {0, 0, 0, 0};
#endif
}
