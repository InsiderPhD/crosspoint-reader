#include "LyraTheme.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>

#include <cstdint>
#include <string>
#include <vector>

#include "BookFusionBookIdStore.h"
#include "CrossPointSettings.h"
#include "RecentBooksStore.h"
#include "components/ActionBar.h"
#include "components/UITheme.h"
#include "components/icons/arrow24.h"
#include "components/icons/book.h"
#include "components/icons/book24.h"
#include "components/icons/booka32.h"
#include "components/icons/bookfusion24.h"
#include "components/icons/bookfusion32.h"
#include "components/icons/calendar32.h"
#include "components/icons/check24.h"
#include "components/icons/check32.h"
#include "components/icons/clippings.h"
#include "components/icons/clock32.h"
#include "components/icons/cog.h"
#include "components/icons/cover.h"
#include "components/icons/file24.h"
#include "components/icons/files24.h"
#include "components/icons/folder.h"
#include "components/icons/folder24.h"
#include "components/icons/hotspot.h"
#include "components/icons/hourglass32.h"
#include "components/icons/image24.h"
#include "components/icons/library.h"
#include "components/icons/monitor32.h"
#include "components/icons/moon32.h"
#include "components/icons/orbit32.h"
#include "components/icons/pointer32.h"
#include "components/icons/radar32.h"
#include "components/icons/recent.h"
#include "components/icons/refresh32.h"
#include "components/icons/search24.h"
#include "components/icons/settings2.h"
#include "components/icons/star24.h"
#include "components/icons/stats.h"
#include "components/icons/text24.h"
#include "components/icons/timeline32.h"
#include "components/icons/transfer.h"
#include "components/icons/wifi.h"
#include "fontIds.h"
#include "util/HeaderDateUtils.h"

// Internal constants
namespace {
constexpr int hPaddingInSelection = 8;
constexpr int cornerRadius = 6;
constexpr int topHintButtonY = 345;
constexpr int popupMarginX = 16;
constexpr int popupMarginY = 12;
constexpr int maxSubtitleWidth = 100;
constexpr int maxListValueWidth = 200;
constexpr int mainMenuIconSize = 32;
constexpr int listIconSize = 24;
constexpr int mainMenuColumns = 2;
int coverWidth = 0;

void drawLyraBatteryIcon(const GfxRenderer& renderer, int x, int y, int battWidth, int rectHeight,
                         uint16_t percentage) {
  BaseTheme::drawBatteryOutline(renderer, x, y, battWidth, rectHeight);

  // Cached sample, as BaseTheme uses: the direct probe busy-waits 1.5 ms on the S3
  // boards and skips the charger-STAT check that catches wall chargers there.
  const bool charging = gpio.isUsbConnectedCached();

  if (charging) {
    // Draw solid fill when charging so lightning bolt is visible
    renderer.fillRect(x + 2, y + 2, battWidth - 5, rectHeight - 4);
    BaseTheme::drawBatteryLightningBolt(renderer, x + 4, y + 2);
  } else {
    // Draw bars when not charging
    if (percentage > 10) {
      renderer.fillRect(x + 2, y + 2, 3, rectHeight - 4);
    }
    if (percentage > 40) {
      renderer.fillRect(x + 6, y + 2, 3, rectHeight - 4);
    }
    if (percentage > 70) {
      renderer.fillRect(x + 10, y + 2, 3, rectHeight - 4);
    }
  }
}

const uint8_t* iconForName(UIIcon icon, int size) {
  if (size == 24) {
    switch (icon) {
      case UIIcon::Folder:
        return Folder24Icon;
      case UIIcon::Text:
        return Text24Icon;
      case UIIcon::Image:
        return Image24Icon;
      case UIIcon::Book:
        return Book24Icon;
      case UIIcon::File:
        return File24Icon;
      case UIIcon::BookFusion:
        return BookFusion24Icon;
      case UIIcon::Star:
        return Star24Icon;
      case UIIcon::Arrow:
        return Arrow24Icon;
      case UIIcon::Check:
        return Check24Icon;
      case UIIcon::Files:
        return Files24Icon;
      case UIIcon::Search:
        return Search24Icon;
      default:
        return nullptr;
    }
  } else if (size == 32) {
    switch (icon) {
      case UIIcon::Folder:
        return FolderIcon;
      case UIIcon::Book:
        return BookIcon;
      case UIIcon::Recent:
        return RecentIcon;
      case UIIcon::Settings:
        return Settings2Icon;
      case UIIcon::Transfer:
        return TransferIcon;
      case UIIcon::Library:
        return LibraryIcon;
      case UIIcon::Wifi:
        return WifiIcon;
      case UIIcon::Hotspot:
        return HotspotIcon;
      case UIIcon::BookFusion:
        return BookFusion32Icon;
      case UIIcon::Check:
        return Check32Icon;
      case UIIcon::Stats:
        return StatsIcon;
      case UIIcon::Clippings:
        return ClippingsIcon;
      case UIIcon::Cog:
        return CogIcon;
      case UIIcon::Moon:
        return Moon32Icon;
      case UIIcon::Refresh:
        return Refresh32Icon;
      case UIIcon::Pointer:
        return Pointer32Icon;
      case UIIcon::Monitor:
        return Monitor32Icon;
      case UIIcon::Clock:
        return Clock32Icon;
      case UIIcon::Radar:
        return Radar32Icon;
      case UIIcon::Timeline:
        return Timeline32Icon;
      case UIIcon::Calendar:
        return Calendar32Icon;
      case UIIcon::Orbit:
        return Orbit32Icon;
      case UIIcon::Hourglass:
        return Hourglass32Icon;
      case UIIcon::BookA:
        return BookA32Icon;
      default:
        return nullptr;
    }
  }
  return nullptr;
}
}  // namespace

void LyraTheme::drawBatteryLeft(const GfxRenderer& renderer, Rect rect, const bool showPercentage) const {
  // Left aligned: icon on left, percentage on right (reader mode)
  const uint16_t percentage = powerManager.getBatteryPercentage();

  if (showPercentage) {
    const auto percentageText = std::to_string(percentage) + "%";
    renderer.drawText(SMALL_FONT_ID, rect.x + BaseTheme::batteryPercentSpacing + LyraMetrics::values.batteryWidth,
                      rect.y, percentageText.c_str());
  }

  drawLyraBatteryIcon(renderer, rect.x, rect.y + 6, LyraMetrics::values.batteryWidth, rect.height, percentage);
}

void LyraTheme::drawBatteryRight(const GfxRenderer& renderer, Rect rect, const bool showPercentage) const {
  // Right aligned: percentage on left, icon on right (UI headers)
  const uint16_t percentage = powerManager.getBatteryPercentage();

  if (showPercentage) {
    const auto percentageText = std::to_string(percentage) + "%";
    const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, percentageText.c_str());
    // Clear the area where we're going to draw the text to prevent ghosting
    const auto textHeight = renderer.getTextHeight(SMALL_FONT_ID);
    renderer.fillRect(rect.x - textWidth - BaseTheme::batteryPercentSpacing, rect.y, textWidth, textHeight, false);
    // Draw text to the left of the icon
    renderer.drawText(SMALL_FONT_ID, rect.x - textWidth - BaseTheme::batteryPercentSpacing, rect.y,
                      percentageText.c_str());
  }

  drawLyraBatteryIcon(renderer, rect.x, rect.y + 6, LyraMetrics::values.batteryWidth, rect.height, percentage);
}

void LyraTheme::drawHeader(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle,
                           const char* powerButtonHintLabel) const {
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);

  // On the X3 the Power-button hint box (e.g. "Sort") is pinned to the top-right corner where the
  // battery renders, overlapping it. When that hint is present, shift the battery group (icon + %)
  // left so it clears the box. The shift equals the box width (mirrors drawPowerButtonHint's X3
  // box: textWidth + 16), which leaves an 8px gap. X4 draws the hint on the side edge — no shift.
  int powerHintShift = 0;
  if (powerButtonHintLabel != nullptr && powerButtonHintLabel[0] != '\0' && gpio.deviceIsX3()) {
    powerHintShift = renderer.getTextWidth(SMALL_FONT_ID, powerButtonHintLabel) + 16;
  }

  // Outside Reader bar along the header's top line -- the same helper as the
  // base theme. The title sits on its own line below, so the centre is free.
  drawHeaderStatusBar(renderer, rect, LyraMetrics::values, powerHintShift, /*centerFree=*/true);

  int maxTitleWidth =
      rect.width - LyraMetrics::values.contentSidePadding * 2 - (subtitle != nullptr ? maxSubtitleWidth : 0);

  if (title) {
    auto truncatedTitle = renderer.truncatedText(UI_12_FONT_ID, title, maxTitleWidth, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, rect.x + LyraMetrics::values.contentSidePadding,
                      rect.y + LyraMetrics::values.batteryBarHeight + 3, truncatedTitle.c_str(), true,
                      EpdFontFamily::BOLD);
    renderer.drawLine(rect.x, rect.y + rect.height - 3, rect.x + rect.width - 1, rect.y + rect.height - 3, 3, true);
  }

  if (subtitle) {
    auto truncatedSubtitle = renderer.truncatedText(SMALL_FONT_ID, subtitle, maxSubtitleWidth, EpdFontFamily::REGULAR);
    int truncatedSubtitleWidth = renderer.getTextWidth(SMALL_FONT_ID, truncatedSubtitle.c_str());
    int subtitleRightInset = LyraMetrics::values.contentSidePadding;
#if FREEINK_CAP_TOUCH
    // On the touch boards the Power-hint tab (drawPowerButtonHint) hangs off the
    // right edge across this line; keep the subtitle clear of it.
    if (powerButtonHintLabel != nullptr && powerButtonHintLabel[0] != '\0' && !gpio.deviceIsX3()) {
      subtitleRightInset = LyraMetrics::values.sideButtonHintsWidth + 6;
    }
#endif
    renderer.drawText(SMALL_FONT_ID, rect.x + rect.width - subtitleRightInset - truncatedSubtitleWidth, rect.y + 50,
                      truncatedSubtitle.c_str(), true);
  }
}

void LyraTheme::drawSubHeader(const GfxRenderer& renderer, Rect rect, const char* label, const char* rightLabel) const {
  int currentX = rect.x + LyraMetrics::values.contentSidePadding;
  int rightSpace = LyraMetrics::values.contentSidePadding;
  if (rightLabel) {
    auto truncatedRightLabel =
        renderer.truncatedText(SMALL_FONT_ID, rightLabel, maxListValueWidth, EpdFontFamily::REGULAR);
    int rightLabelWidth = renderer.getTextWidth(SMALL_FONT_ID, truncatedRightLabel.c_str());
    renderer.drawText(SMALL_FONT_ID, rect.x + rect.width - LyraMetrics::values.contentSidePadding - rightLabelWidth,
                      rect.y + 7, truncatedRightLabel.c_str());
    rightSpace += rightLabelWidth + hPaddingInSelection;
  }

  auto truncatedLabel = renderer.truncatedText(
      UI_10_FONT_ID, label, rect.width - LyraMetrics::values.contentSidePadding - rightSpace, EpdFontFamily::REGULAR);
  renderer.drawText(UI_10_FONT_ID, currentX, rect.y + 6, truncatedLabel.c_str(), true, EpdFontFamily::REGULAR);

  renderer.drawLine(rect.x, rect.y + rect.height - 1, rect.x + rect.width - 1, rect.y + rect.height - 1, true);
}

int LyraTheme::tabCellWidth(const GfxRenderer& renderer, const TabInfo& tab) const {
  return renderer.getTextWidth(UI_10_FONT_ID, tab.label, EpdFontFamily::REGULAR) + 2 * hPaddingInSelection;
}

void LyraTheme::drawTabBar(const GfxRenderer& renderer, Rect rect, const std::vector<TabInfo>& tabs,
                           bool selected) const {
  const int pad = LyraMetrics::values.contentSidePadding;
  const int spacing = LyraMetrics::values.tabSpacing;
  const int startX = rect.x + pad;
  const int viewRight = rect.x + rect.width - pad;

  if (selected) {
    renderer.fillRectDither(rect.x, rect.y, rect.width, rect.height, Color::LightGray);
  }

  // Pass 1 (measure + scroll) lives in BaseTheme::computeTabScrollOffset,
  // shared with hitTestTabBar; the Lyra cell width (text + 2*hPaddingInSelection)
  // comes from the tabCellWidth override.
  const int offset = computeTabScrollOffset(renderer, rect, tabs);

  // Pass 2: draw shifted by the scroll offset, skipping tabs fully off-view.
  // A tab cut by the screen edge is meant to be: it shows the ribbon carries on.
  {
    const GfxRenderer::ExpectOverhang overhang(renderer);
    int currentX = startX - offset;
    for (const auto& tab : tabs) {
      const int cellW = tabCellWidth(renderer, tab);

      if (currentX + cellW >= startX && currentX <= viewRight) {
        if (tab.selected) {
          if (selected) {
            renderer.fillRoundedRect(currentX, rect.y + 1, cellW, rect.height - 4, cornerRadius, Color::Black);
          } else {
            renderer.fillRectDither(currentX, rect.y, cellW, rect.height - 3, Color::LightGray);
            renderer.drawLine(currentX, rect.y + rect.height - 3, currentX + cellW, rect.y + rect.height - 3, 2, true);
          }
        }
        renderer.drawText(UI_10_FONT_ID, currentX + hPaddingInSelection, rect.y + 6, tab.label,
                          !(tab.selected && selected), EpdFontFamily::REGULAR);
      }

      currentX += cellW + spacing;
    }
  }

  renderer.drawLine(rect.x, rect.y + rect.height - 1, rect.x + rect.width - 1, rect.y + rect.height - 1, true);
}

void LyraTheme::drawList(const GfxRenderer& renderer, Rect rect, int itemCount, int selectedIndex,
                         const std::function<std::string(int index)>& rowTitle,
                         const std::function<std::string(int index)>& rowSubtitle,
                         const std::function<UIIcon(int index)>& rowIcon,
                         const std::function<std::string(int index)>& rowValue, bool highlightValue,
                         const std::function<bool(int index)>& rowDimmed, const char* pageIndicatorOverride,
                         bool largeText) const {
  // A large-font build has already put every list a size up.
  const bool large = largeText && rowSubtitle == nullptr && !CROSSPOINT_UI_FONT_LARGE;
  const ListGeometry geo = listGeometry(rect, selectedIndex, rowSubtitle != nullptr, largeText);
  // Title and value font: 12pt on a large-text list, where both are centred
  // in the taller row instead of sitting at the 10pt offsets.
  const int rowFont = large ? UI_12_FONT_ID : UI_10_FONT_ID;
  // Stock rows put the title 7px down and the subtitle 30px down. Large-font
  // builds and large-text lists centre the text block in the row instead.
  const bool centred = large || CROSSPOINT_UI_FONT_LARGE;
  const int titleLineH = renderer.getLineHeight(rowFont);
  const int textBlockH = titleLineH + (rowSubtitle != nullptr ? renderer.getLineHeight(SMALL_FONT_ID) : 0);
  const int textOffsetY = centred ? (geo.rowHeight - textBlockH) / 2 : 7;
  const int subtitleOffsetY = centred ? textOffsetY + titleLineH : LIST_SUBTITLE_OFFSET_Y;
  const int rowHeight = geo.rowHeight;
  const int pageItems = geo.pageItems;

  const int totalPages = (itemCount + pageItems - 1) / pageItems;
  // Same strip, same wording, same place as the Classic theme -- see
  // BaseTheme::pageIndicatorRect.
  if (pageIndicatorOverride != nullptr) {
    drawPageIndicatorText(renderer, rect, pageIndicatorOverride);
  } else {
    drawPageIndicator(renderer, rect, (selectedIndex <= 0 ? 0 : selectedIndex / pageItems) + 1, totalPages);
  }
  if (totalPages > 1) {
    const int scrollAreaHeight = geo.contentHeight;

    // Draw scroll bar
    const int scrollBarHeight = (scrollAreaHeight * pageItems) / itemCount;
    const int currentPage = selectedIndex / pageItems;
    const int scrollBarY = rect.y + ((scrollAreaHeight - scrollBarHeight) * currentPage) / (totalPages - 1);
    const int scrollBarX = rect.x + rect.width - LyraMetrics::values.scrollBarRightOffset;
    renderer.drawLine(scrollBarX, rect.y, scrollBarX, rect.y + scrollAreaHeight, true);
    renderer.fillRect(scrollBarX - LyraMetrics::values.scrollBarWidth, scrollBarY, LyraMetrics::values.scrollBarWidth,
                      scrollBarHeight, true);
  }

  // Draw selection
  int contentWidth =
      rect.width -
      (totalPages > 1 ? (LyraMetrics::values.scrollBarWidth + LyraMetrics::values.scrollBarRightOffset) : 1);
  if (selectedIndex >= 0) {
    renderer.fillRoundedRect(LyraMetrics::values.contentSidePadding, rect.y + selectedIndex % pageItems * rowHeight,
                             contentWidth - LyraMetrics::values.contentSidePadding * 2, rowHeight, cornerRadius,
                             Color::LightGray);
  }

  int textX = rect.x + LyraMetrics::values.contentSidePadding + hPaddingInSelection;
  int textWidth = contentWidth - LyraMetrics::values.contentSidePadding * 2 - hPaddingInSelection * 2;
  int iconSize;
  if (rowIcon != nullptr) {
    iconSize = (rowSubtitle != nullptr) ? mainMenuIconSize : listIconSize;
    textX += iconSize + hPaddingInSelection;
    textWidth -= iconSize + hPaddingInSelection;
  }

  // Draw all items
  const int pageStartIndex = geo.pageStart;
  int iconY = (rowSubtitle != nullptr) ? 16 : 10;
  if (centred && rowIcon != nullptr) iconY = (rowHeight - iconSize) / 2;
  for (int i = pageStartIndex; i < itemCount && i < pageStartIndex + pageItems; i++) {
    const int itemY = rect.y + (i % pageItems) * rowHeight;
    int rowTextWidth = textWidth;

    // Draw name
    int valueWidth = 0;
    std::string valueText = "";
    if (rowValue != nullptr) {
      valueText = rowValue(i);
      valueText = renderer.truncatedText(rowFont, valueText.c_str(), maxListValueWidth);
      if (!valueText.empty()) {
        valueWidth = renderer.getTextWidth(rowFont, valueText.c_str()) + hPaddingInSelection;
        rowTextWidth -= valueWidth;
      }
    }

    auto itemName = rowTitle(i);
    auto item = renderer.truncatedText(rowFont, itemName.c_str(), rowTextWidth);
    renderer.drawText(rowFont, textX, itemY + textOffsetY, item.c_str(), true);

    // Apply checkerboard dither to create gray text effect for dimmed items
    if (rowDimmed && rowDimmed(i) && i != selectedIndex) {
      const int titleWidth = renderer.getTextWidth(rowFont, item.c_str());
      const int lineH = renderer.getLineHeight(rowFont);
      for (int py = itemY + textOffsetY; py < itemY + textOffsetY + lineH; py++)
        for (int px = textX; px < textX + titleWidth; px++)
          if ((px + py) % 2 == 0) renderer.drawPixel(px, py, false);
    }

    if (rowIcon != nullptr) {
      UIIcon icon = rowIcon(i);
      const uint8_t* iconBitmap = iconForName(icon, iconSize);
      if (iconBitmap != nullptr) {
        renderer.drawIcon(iconBitmap, rect.x + LyraMetrics::values.contentSidePadding + hPaddingInSelection,
                          itemY + iconY, iconSize, iconSize);
      }
    }

    if (rowSubtitle != nullptr) {
      // Draw subtitle
      std::string subtitleText = rowSubtitle(i);
      auto subtitle = renderer.truncatedText(SMALL_FONT_ID, subtitleText.c_str(), rowTextWidth);
      renderer.drawText(SMALL_FONT_ID, textX, itemY + subtitleOffsetY, subtitle.c_str(), true);
    }

    // Draw value
    if (!valueText.empty()) {
      const int valueY = itemY + (rowHeight - renderer.getLineHeight(rowFont)) / 2;
      if (i == selectedIndex && highlightValue) {
        renderer.fillRoundedRect(
            rect.x + contentWidth - LyraMetrics::values.contentSidePadding - hPaddingInSelection - valueWidth, itemY,
            valueWidth + hPaddingInSelection, rowHeight, cornerRadius, Color::Black);
      }

      renderer.drawText(rowFont, rect.x + contentWidth - LyraMetrics::values.contentSidePadding - valueWidth, valueY,
                        valueText.c_str(), !(i == selectedIndex && highlightValue));
    }
  }
}

const ThemeMetrics& LyraTheme::themeMetrics() const {
#if FREEINK_CAP_TOUCH
  // See BaseTheme::themeMetrics() -- Full Touch keeps the action-bar strip,
  // gesture mode reclaims it.
  return CrossPointSettings::FULL_TOUCH_UI ? LyraMetrics::values : LyraMetrics::noActionBarValues;
#else
  return LyraMetrics::values;
#endif
}

void LyraTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                                const char* btn4, const bool allSlots) const {
#if FREEINK_CAP_TOUCH
  // No front buttons to label on the X4 Pro; in Full Touch the same four labels
  // become tap targets instead (rounded, to match Lyra's boxes).
  ActionBar::draw(renderer, UITheme::getInstance().getMetrics().buttonHintsHeight, UI_10_FONT_ID, /*rounded=*/true,
                  btn1, btn2, allSlots ? btn3 : "", allSlots ? btn4 : "");
  return;
#endif
  (void)allSlots;  // front-button boards always label all four
  const GfxRenderer::Orientation orig_orientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  const int pageHeight = renderer.getScreenHeight();
  constexpr int buttonWidth = 80;
  constexpr int smallButtonHeight = 15;
  constexpr int buttonHeight = LyraMetrics::values.buttonHintsHeight;
  constexpr int buttonY = LyraMetrics::values.buttonHintsHeight;  // Distance from bottom
  constexpr int textYOffset = 7;                                  // Distance from top of button to text baseline
  // X3 has wider screen in portrait (528 vs 480), use more spacing
  constexpr int x4ButtonPositions[] = {58, 146, 254, 342};
  constexpr int x3ButtonPositions[] = {65, 157, 291, 383};
  const int* buttonPositions = gpio.deviceIsX3() ? x3ButtonPositions : x4ButtonPositions;
  const char* labels[] = {btn1, btn2, btn3, btn4};

  for (int i = 0; i < 4; i++) {
    const int x = buttonPositions[i];
    if (labels[i] != nullptr && labels[i][0] != '\0') {
      // Draw the filled background and border for a FULL-sized button
      renderer.fillRoundedRect(x, pageHeight - buttonY, buttonWidth, buttonHeight, cornerRadius, Color::White);
      renderer.drawRoundedRect(x, pageHeight - buttonY, buttonWidth, buttonHeight, 1, cornerRadius, true, true, false,
                               false, true);
      const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, labels[i]);
      const int textX = x + (buttonWidth - 1 - textWidth) / 2;
      renderer.drawText(SMALL_FONT_ID, textX, pageHeight - buttonY + textYOffset, labels[i]);
    } else {
      // Draw the filled background and border for a SMALL-sized button
      renderer.fillRoundedRect(x, pageHeight - smallButtonHeight, buttonWidth, smallButtonHeight, cornerRadius,
                               Color::White);
      renderer.drawRoundedRect(x, pageHeight - smallButtonHeight, buttonWidth, smallButtonHeight, 1, cornerRadius, true,
                               true, false, false, true);
    }
  }

  renderer.setOrientation(orig_orientation);
}

void LyraTheme::drawSideButtonHints(const GfxRenderer& renderer, const char* topBtn, const char* bottomBtn) const {
  const int screenWidth = renderer.getScreenWidth();
  constexpr int buttonWidth = LyraMetrics::values.sideButtonHintsWidth;  // Width on screen (height when rotated)
  constexpr int buttonHeight = 78;                                       // Height on screen (width when rotated)
  constexpr int buttonMargin = 0;

  if (gpio.sideKeysAreLeftRight()) {
    // X3/X4 Pro layout: one key each side of the screen — top label on the left
    // edge, bottom label on the right edge, positioned higher
    constexpr int x3ButtonY = 155;

    if (topBtn != nullptr && topBtn[0] != '\0') {
      renderer.fillRoundedRect(buttonMargin, x3ButtonY, buttonWidth, buttonHeight, cornerRadius, Color::White);
      renderer.drawRoundedRect(buttonMargin, x3ButtonY, buttonWidth, buttonHeight, 1, cornerRadius, false, true, false,
                               true, true);
      const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, topBtn);
      const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
      const int textX = buttonMargin + (buttonWidth - textHeight) / 2;  // center the rotated text in the box width
      renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, x3ButtonY + (buttonHeight + textWidth) / 2, topBtn);
    }

    if (bottomBtn != nullptr && bottomBtn[0] != '\0') {
      const int rightX = screenWidth - buttonWidth;
      renderer.fillRoundedRect(rightX, x3ButtonY, buttonWidth, buttonHeight, cornerRadius, Color::White);
      renderer.drawRoundedRect(rightX, x3ButtonY, buttonWidth, buttonHeight, 1, cornerRadius, true, false, true, false,
                               true);
      const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, bottomBtn);
      const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
      const int textX = rightX + (buttonWidth - textHeight) / 2;  // center the rotated text in the box width
      renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, x3ButtonY + (buttonHeight + textWidth) / 2, bottomBtn);
    }
  } else {
    // X4 layout: Both buttons stacked on right side
    const char* labels[] = {topBtn, bottomBtn};
    const int x = screenWidth - buttonWidth;
#if FREEINK_DEVICE_EEGO_A4
    // EEGO A4: same edge, but the keys are high and apart -- boxes at y=76 and
    // y=221, tuned on a unit against the hint grid.
    constexpr int boxYs[] = {76, 260 - buttonHeight / 2};
    constexpr int textYs[] = {boxYs[0], boxYs[1]};
#else
    constexpr int boxYs[] = {topHintButtonY, topHintButtonY + buttonHeight + 5};
    constexpr int textYs[] = {topHintButtonY + 5, topHintButtonY + buttonHeight + 5};
#endif

    if (topBtn != nullptr && topBtn[0] != '\0') {
      renderer.fillRoundedRect(x, boxYs[0], buttonWidth, buttonHeight, cornerRadius, Color::White);
      renderer.drawRoundedRect(x, boxYs[0], buttonWidth, buttonHeight, 1, cornerRadius, true, false, true, false, true);
    }

    if (bottomBtn != nullptr && bottomBtn[0] != '\0') {
      renderer.fillRoundedRect(x, boxYs[1], buttonWidth, buttonHeight, cornerRadius, Color::White);
      renderer.drawRoundedRect(x, boxYs[1], buttonWidth, buttonHeight, 1, cornerRadius, true, false, true, false, true);
    }

    for (int i = 0; i < 2; i++) {
      if (labels[i] != nullptr && labels[i][0] != '\0') {
        const int y = textYs[i];
        const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, labels[i]);
        const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
        const int textX = x + (buttonWidth - textHeight) / 2;  // center the rotated text in the box width
        renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, y + (buttonHeight + textWidth) / 2, labels[i]);
      }
    }
  }
}

void LyraTheme::drawPowerButtonHint(GfxRenderer& renderer, const char* label) const {
  if (label == nullptr || label[0] == '\0') return;

  const int screenWidth = renderer.getScreenWidth();
  constexpr int buttonWidth = LyraMetrics::values.sideButtonHintsWidth;  // match the Up/Down side boxes
  constexpr int buttonHeight = 78;                                       // fixed size, same as the side boxes

  // Mirrors drawSideButtonHints' rounded, right-edge style, tracking the physical Power
  // button: top-right on the X3, and above the Up/Down side hints on the X4. Uses the same
  // fixed box size as the side hints so it looks consistent.
  const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, label);
  const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);

  if (gpio.powerKeyOnTopEdge()) {
    // X3's Power button is on the top edge: a horizontal box there with a normal (right-side-up)
    // label. Same physical spot as the inverted version, but drawn normally so the text isn't
    // flipped (mirrored coordinates land it on the same top-edge corner).
    // EEGO A4: also on the top edge, left-aligned at x=380 rather than in the corner.
    const int boxW = textWidth + 16;
    const int boxH = 40;  // match the 40px thickness of the other hint boxes
#if FREEINK_DEVICE_EEGO_A4
    const int bx = std::min(380, screenWidth - 4 - boxW);  // left edge at x=380, kept on screen
#else
    const int bx = screenWidth - 4 - boxW;
#endif
    const int by = 4;
    // Top-edge tab: square top corners (flush to the bezel), rounded bottom corners (into the screen).
    renderer.drawRoundedRect(bx, by, boxW, boxH, 1, cornerRadius, false, false, true, true, true);
    renderer.drawText(SMALL_FONT_ID, bx + 8, by + (boxH - textHeight) / 2, label);
    return;
  }

  // X4: vertical box on the right edge, above the Up/Down side hints, tracking the Power button.
  const int x = screenWidth - buttonWidth;
#if FREEINK_CAP_TOUCH
  // X4 Pro: the side hints use the X3 placement (right-edge box at y=155), so anchor
  // just above that box — the X4's 140px gap under topHintButtonY would overlap it.
  const int y = 155 - 20 - buttonHeight;
#else
  constexpr int gap = 140;
  const int y = topHintButtonY - gap - buttonHeight;
#endif
  // Fill the box white first so list/book content underneath doesn't bleed through (the hint
  // sits over content here, unlike the edge-hugging side hints). Matches drawButtonHints.
  renderer.fillRoundedRect(x, y, buttonWidth, buttonHeight, cornerRadius, Color::White);
  renderer.drawRoundedRect(x, y, buttonWidth, buttonHeight, 1, cornerRadius, true, false, true, false, true);
  const int textX = x + (buttonWidth - textHeight) / 2;  // center the rotated text in the box width
  renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, y + (buttonHeight + textWidth) / 2, label);
}

void LyraTheme::drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                    const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                    bool& bufferRestored, std::function<bool()> storeCoverBuffer) const {
  const int tileWidth = rect.width - 2 * LyraMetrics::values.contentSidePadding;
  const int tileHeight = rect.height;
  const int tileY = rect.y;
  const bool hasContinueReading = !recentBooks.empty();
  if (coverWidth == 0) {
    coverWidth = LyraMetrics::values.homeCoverHeight * 0.6;
  }

  // Draw book card regardless, fill with message based on `hasContinueReading`
  // Draw cover image as background if available (inside the box)
  // Only load from SD on first render, then use stored buffer
  if (hasContinueReading) {
    RecentBook book = recentBooks[0];
    if (!coverRendered) {
      std::string coverPath = book.coverBmpPath;
      bool hasCover = true;
      int tileX = LyraMetrics::values.contentSidePadding;
      if (coverPath.empty()) {
        hasCover = false;
      } else {
        const std::string coverBmpPath = UITheme::getCoverThumbPath(coverPath, LyraMetrics::values.homeCoverHeight);

        // First time: load cover from SD and render
        FsFile file;
        if (Storage.openFileForRead("HOME", coverBmpPath, file)) {
          Bitmap bitmap(file);
          if (bitmap.parseHeaders() == BmpReaderError::Ok) {
            coverWidth = bitmap.getWidth();
            renderer.drawBitmap(bitmap, tileX + hPaddingInSelection, tileY + hPaddingInSelection, coverWidth,
                                LyraMetrics::values.homeCoverHeight);
          } else {
            hasCover = false;
          }
          file.close();
        }
      }

      // Draw either way
      renderer.drawRect(tileX + hPaddingInSelection, tileY + hPaddingInSelection, coverWidth,
                        LyraMetrics::values.homeCoverHeight, true);

      if (!hasCover) {
        // Render empty cover
        renderer.fillRect(tileX + hPaddingInSelection,
                          tileY + hPaddingInSelection + (LyraMetrics::values.homeCoverHeight / 3), coverWidth,
                          2 * LyraMetrics::values.homeCoverHeight / 3, true);
        renderer.drawIcon(CoverIcon, tileX + hPaddingInSelection + 24, tileY + hPaddingInSelection + 24, 32, 32);
      }

      // BookFusion-linked books: bottom-left badge with white padding around
      // the mark, inset from the cover corner. iconY snapped to a multiple of
      // 8 because drawImageTransparent truncates the display-y via integer
      // divide by 8 — non-aligned values shift the icon relative to the white
      // fill.
      if (BookFusionBookIdStore::hasBookId(book.path.c_str())) {
        constexpr int BF_ICON_SIZE = 24;
        constexpr int BF_PADDING = 4;
        constexpr int BF_MARGIN = 4;
        constexpr int BF_BADGE_SIZE = BF_ICON_SIZE + 2 * BF_PADDING;
        const int coverX = tileX + hPaddingInSelection;
        const int coverY = tileY + hPaddingInSelection;
        const int coverDrawH = LyraMetrics::values.homeCoverHeight;
        const int iconY = ((coverY + coverDrawH - BF_MARGIN - BF_PADDING - BF_ICON_SIZE) / 8) * 8;
        const int badgeX = coverX + BF_MARGIN;
        const int badgeY = iconY - BF_PADDING;
        const int iconX = badgeX + BF_PADDING;
        renderer.fillRect(badgeX, badgeY, BF_BADGE_SIZE, BF_BADGE_SIZE, false);
        renderer.drawIcon(BookFusion24Icon, iconX, iconY, BF_ICON_SIZE, BF_ICON_SIZE);
      }

      coverBufferStored = storeCoverBuffer();
      coverRendered = coverBufferStored;  // Only consider it rendered if we successfully stored the buffer
    }

    bool bookSelected = (selectorIndex == 0);

    int tileX = LyraMetrics::values.contentSidePadding;
    int textWidth = tileWidth - 2 * hPaddingInSelection - LyraMetrics::values.verticalSpacing - coverWidth;

    if (bookSelected) {
      // Draw selection box
      renderer.fillRoundedRect(tileX, tileY, tileWidth, hPaddingInSelection, cornerRadius, true, true, false, false,
                               Color::LightGray);
      renderer.fillRectDither(tileX, tileY + hPaddingInSelection, hPaddingInSelection,
                              LyraMetrics::values.homeCoverHeight, Color::LightGray);
      renderer.fillRectDither(tileX + hPaddingInSelection + coverWidth, tileY + hPaddingInSelection,
                              tileWidth - hPaddingInSelection - coverWidth, LyraMetrics::values.homeCoverHeight,
                              Color::LightGray);
      renderer.fillRoundedRect(tileX, tileY + LyraMetrics::values.homeCoverHeight + hPaddingInSelection, tileWidth,
                               hPaddingInSelection, cornerRadius, false, false, true, true, Color::LightGray);
    }

    auto titleLines = renderer.wrappedText(UI_12_FONT_ID, book.title.c_str(), textWidth, 3, EpdFontFamily::BOLD);

    auto author = renderer.truncatedText(UI_10_FONT_ID, book.author.c_str(), textWidth);
    const int titleLineHeight = renderer.getLineHeight(UI_12_FONT_ID);
    const int lineHeight10 = renderer.getLineHeight(UI_10_FONT_ID);
    const int titleBlockHeight = titleLineHeight * static_cast<int>(titleLines.size());
    const int authorHeight = book.author.empty() ? 0 : (lineHeight10 * 3 / 2);
    const int progressHeight = (book.progressPercent >= 0) ? (lineHeight10 * 3 / 2) : 0;
    const int totalBlockHeight = titleBlockHeight + authorHeight + progressHeight;
    int titleY = tileY + tileHeight / 2 - totalBlockHeight / 2;
    const int textX = tileX + hPaddingInSelection + coverWidth + LyraMetrics::values.verticalSpacing;
    for (const auto& line : titleLines) {
      renderer.drawText(UI_12_FONT_ID, textX, titleY, line.c_str(), true, EpdFontFamily::BOLD);
      titleY += titleLineHeight;
    }
    if (!book.author.empty()) {
      titleY += lineHeight10 / 2;
      renderer.drawText(UI_10_FONT_ID, textX, titleY, author.c_str(), true);
    }
    if (book.progressPercent >= 0) {
      titleY += lineHeight10 * 3 / 2;
      char progressBuf[8];
      snprintf(progressBuf, sizeof(progressBuf), "%d%%", static_cast<int>(book.progressPercent));
      renderer.drawText(UI_10_FONT_ID, textX, titleY, progressBuf, true);
    }
  } else {
    drawEmptyRecents(renderer, rect);
  }
}

void LyraTheme::drawEmptyRecents(const GfxRenderer& renderer, const Rect rect) const {
  constexpr int padding = 48;
  renderer.drawText(UI_12_FONT_ID, rect.x + padding,
                    rect.y + rect.height / 2 - renderer.getLineHeight(UI_12_FONT_ID) - 2, tr(STR_NO_OPEN_BOOK), true,
                    EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, rect.x + padding, rect.y + rect.height / 2 + 2, tr(STR_START_READING), true);
}

void LyraTheme::drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                               const std::function<std::string(int index)>& buttonLabel,
                               const std::function<UIIcon(int index)>& rowIcon) const {
  const int rowHeight = buttonMenuRowHeight(rect, buttonCount);
  for (int i = 0; i < buttonCount; ++i) {
    int tileWidth = rect.width - LyraMetrics::values.contentSidePadding * 2;
    Rect tileRect = Rect{rect.x + LyraMetrics::values.contentSidePadding,
                         rect.y + i * (rowHeight + LyraMetrics::values.menuSpacing), tileWidth, rowHeight};

    const bool selected = selectedIndex == i;

    if (selected) {
      renderer.fillRoundedRect(tileRect.x, tileRect.y, tileRect.width, tileRect.height, cornerRadius, Color::LightGray);
    }

    std::string labelStr = buttonLabel(i);
    const char* label = labelStr.c_str();
    int textX = tileRect.x + 16;
    const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
    const int textY = tileRect.y + (rowHeight - lineHeight) / 2;

    if (rowIcon != nullptr) {
      UIIcon icon = rowIcon(i);
      const uint8_t* iconBitmap = iconForName(icon, mainMenuIconSize);
      if (iconBitmap != nullptr) {
        renderer.drawIcon(iconBitmap, textX, textY + 3, mainMenuIconSize, mainMenuIconSize);
        textX += mainMenuIconSize + hPaddingInSelection + 2;
      }
    }

    renderer.drawText(UI_12_FONT_ID, textX, textY, label, true);
  }
}

Rect LyraTheme::drawPopup(const GfxRenderer& renderer, const char* message) const {
  // Scale y position proportionally to screen height (16.5% from top)
  const int y = static_cast<int>(renderer.getScreenHeight() * 0.165f);
  constexpr int outline = 2;
  const int textWidth = renderer.getTextWidth(UI_12_FONT_ID, message, EpdFontFamily::REGULAR);
  const int textHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int w = textWidth + popupMarginX * 2;
  const int h = textHeight + popupMarginY * 2;
  const int x = (renderer.getScreenWidth() - w) / 2;

  renderer.fillRoundedRect(x - outline, y - outline, w + outline * 2, h + outline * 2, cornerRadius + outline,
                           Color::White);
  renderer.fillRoundedRect(x, y, w, h, cornerRadius, Color::Black);

  const int textX = x + (w - textWidth) / 2;
  const int textY = y + popupMarginY - 2;
  renderer.drawText(UI_12_FONT_ID, textX, textY, message, false, EpdFontFamily::REGULAR);
  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();

  return Rect{x, y, w, h};
}

void LyraTheme::fillPopupProgress(const GfxRenderer& renderer, const Rect& layout, const int progress) const {
  constexpr int barHeight = 4;

  // Twice the margin in drawPopup to match text width
  const int barWidth = layout.width - popupMarginX * 2;
  const int barX = layout.x + (layout.width - barWidth) / 2;
  // Center inside the margin of drawPopup. The - 1 is added to account for the - 2 in drawPopup.
  const int barY = layout.y + layout.height - popupMarginY / 2 - barHeight / 2 - 1;

  int fillWidth = barWidth * progress / 100;

  renderer.fillRect(barX, barY, fillWidth, barHeight, false);

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
