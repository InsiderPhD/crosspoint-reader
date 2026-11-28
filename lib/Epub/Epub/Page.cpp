#include "Page.h"

#include <BufferedFile.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <PrintSerialization.h>
#include <Serialization.h>

#include <cstring>
#include <new>

#include "Epub/converters/ImageToFramebufferDecoder.h"
#include "SpacedText.h"

void PageLine::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  block->render(renderer, fontId, xPos + xOffset, yPos + yOffset);
}

bool PageLine::serialize(Print& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);

  // serialize TextBlock pointed to by PageLine
  return block->serialize(file);
}

std::unique_ptr<PageLine> PageLine::deserialize(serialization::BufferedFileReader& in) {
  int16_t xPos;
  int16_t yPos;
  serialization::readPod(in, xPos);
  serialization::readPod(in, yPos);

  auto tb = TextBlock::deserialize(in);
  if (!tb) {
    // A null block would leave a PageLine that renders nothing and crashes any
    // consumer that skips the getBlock() null check. Fail the page instead.
    LOG_ERR("PGE", "Deserialization failed: null TextBlock");
    return nullptr;
  }
  return std::unique_ptr<PageLine>(new (std::nothrow) PageLine(std::move(tb), xPos, yPos));
}

void PageImage::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  // Images don't use fontId or text rendering
  imageBlock->render(renderer, xPos + xOffset, yPos + yOffset);
}

void PageImage::renderPlaceholder(GfxRenderer& renderer, const int xOffset, const int yOffset) const {
  imageBlock->renderPlaceholder(renderer, xPos + xOffset, yPos + yOffset);
}

bool PageImage::serialize(Print& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);

  // serialize ImageBlock
  return imageBlock->serialize(file);
}

std::unique_ptr<PageImage> PageImage::deserialize(serialization::BufferedFileReader& in) {
  int16_t xPos;
  int16_t yPos;
  serialization::readPod(in, xPos);
  serialization::readPod(in, yPos);

  auto ib = ImageBlock::deserialize(in);
  if (!ib) {
    // Same contract as PageLine: a null block would crash render(), so fail the page.
    LOG_ERR("PGE", "Deserialization failed: null ImageBlock");
    return nullptr;
  }
  return std::unique_ptr<PageImage>(new (std::nothrow) PageImage(std::move(ib), xPos, yPos));
}

void PageHorizontalRule::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  (void)fontId;
  if (width == 0 || thickness == 0) {
    return;
  }

  renderer.drawLine(xPos + xOffset, yPos + yOffset, xPos + xOffset + width - 1, yPos + yOffset, thickness, true);
}

bool PageHorizontalRule::serialize(Print& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, width);
  serialization::writePod(file, thickness);
  return true;
}

std::unique_ptr<PageHorizontalRule> PageHorizontalRule::deserialize(serialization::BufferedFileReader& in) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint8_t thickness = 0;
  serialization::readPod(in, xPos);
  serialization::readPod(in, yPos);
  serialization::readPod(in, width);
  serialization::readPod(in, thickness);

  if (width == 0 || thickness == 0) {
    LOG_ERR("PGE", "Deserialization failed: invalid horizontal rule metadata (width=%u thickness=%u)", width,
            thickness);
    return nullptr;
  }

  auto* rule = new (std::nothrow) PageHorizontalRule(width, thickness, xPos, yPos);
  if (!rule) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageHorizontalRule");
    return nullptr;
  }
  return std::unique_ptr<PageHorizontalRule>(rule);
}

namespace {
// One border edge: a strip `side.width` thick running `length` pixels from (x, y).
// fillRect only, so it is integer work in every style.
void drawBorderEdge(const GfxRenderer& renderer, const int x, const int y, const int length, const CssBorderSide& side,
                    const bool horizontal) {
  const int thickness = side.width;
  const auto strip = [&](const int offset, const int along, const int span, const int depth) {
    if (horizontal) {
      renderer.fillRect(x + along, y + offset, span, depth, true);
    } else {
      renderer.fillRect(x + offset, y + along, depth, span, true);
    }
  };
  switch (side.style()) {
    case CssBorderStyle::Double:
      if (thickness >= 3) {
        const int line = std::max(1, thickness / 3);
        strip(0, 0, length, line);
        strip(thickness - line, 0, length, line);
        return;
      }
      break;
    case CssBorderStyle::Dotted:
    case CssBorderStyle::Dashed: {
      const bool dotted = side.style() == CssBorderStyle::Dotted;
      const int dash = dotted ? thickness : std::max(3, thickness * 3);
      const int gap = dotted ? std::max(2, thickness) : std::max(2, thickness * 2);
      for (int along = 0; along < length; along += dash + gap) {
        strip(0, along, std::min(dash, length - along), thickness);
      }
      return;
    }
    case CssBorderStyle::None:
    case CssBorderStyle::Solid:
      break;
  }
  strip(0, 0, length, thickness);
}
}  // namespace

void PageBorderBox::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  (void)fontId;
  const int x = xPos + xOffset;
  const int y = yPos + yOffset;
  // The shade is a sparse dot screen (one pixel in eight, staggered) in the black-and-white
  // pass only: light enough that body text stays crisp on top of it, and kept out of the
  // grayscale planes, where a set pixel means grey ink. Only black dots are written, so it
  // never erases anything. Integer steps only; the dots are keyed to page coordinates so the
  // slices of a box split across pages line up.
  // Skipped during the font prewarm scan, which must not touch the framebuffer (the solid
  // fills used for the edges gate on this themselves).
  const auto* fontCache = renderer.getFontCacheManager();
  const bool scanning = fontCache && fontCache->isScanning();
  if (shaded && !scanning && renderer.getRenderMode() == GfxRenderer::BW) {
    for (int row = (yPos & 1); row < height; row += 2) {
      const int phase = (((yPos + row) >> 1) & 1) * 2;
      for (int col = (4 + phase - (xPos & 3)) & 3; col < width; col += 4) {
        renderer.drawPixel(x + col, y + row, true);
      }
    }
  }
  if (sides[0].visible()) drawBorderEdge(renderer, x, y, width, sides[0], true);
  if (sides[2].visible()) drawBorderEdge(renderer, x, y + height - sides[2].width, width, sides[2], true);
  if (sides[3].visible()) drawBorderEdge(renderer, x, y, height, sides[3], false);
  if (sides[1].visible()) drawBorderEdge(renderer, x + width - sides[1].width, y, height, sides[1], false);
}

bool PageBorderBox::serialize(Print& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, width);
  serialization::writePod(file, height);
  for (const CssBorderSide& side : sides) serialization::writePod(file, side.packed());
  serialization::writePod(file, shaded);
  return true;
}

std::unique_ptr<PageBorderBox> PageBorderBox::deserialize(serialization::BufferedFileReader& in) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  CssBorderSide sides[4];
  bool shaded = false;
  serialization::readPod(in, xPos);
  serialization::readPod(in, yPos);
  serialization::readPod(in, width);
  serialization::readPod(in, height);
  for (CssBorderSide& side : sides) {
    uint8_t packed = 0;
    serialization::readPod(in, packed);
    if (!CssBorderSide::unpack(packed, side)) {
      LOG_ERR("PGE", "Deserialization failed: invalid border edge 0x%02X", packed);
      return nullptr;
    }
  }
  serialization::readPod(in, shaded);
  if (width == 0 || height == 0) {
    LOG_ERR("PGE", "Deserialization failed: empty border box");
    return nullptr;
  }
  auto box = makeUniqueNoThrow<PageBorderBox>(width, height, sides, shaded, xPos, yPos);
  if (!box) LOG_ERR("PGE", "Deserialization failed: could not allocate PageBorderBox");
  return box;
}

void PageTableFragment::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  const int drawX = xPos + xOffset;
  const int drawY = yPos + yOffset;
  if (hasBorder) renderer.drawRect(drawX, drawY, totalWidth, totalHeight, true);

  // Integer column edges from totalWidth*(c+1)/N: no rounding drift across columns.
  std::array<int, MAX_TABLE_COLS + 1> colX = {};
  colX[0] = drawX;
  for (uint8_t c = 0; c < columnCount; c++) {
    colX[c + 1] = drawX + static_cast<int>((static_cast<uint32_t>(totalWidth) * (c + 1)) / columnCount);
  }

  int rowY = drawY;
  for (size_t r = 0; r < rows.size(); r++) {
    const TableRow& row = rows[r];
    // Column separators are drawn per row: a colspan cell has no internal boundary.
    const int sepBottom = (r + 1 < rows.size()) ? rowY + row.height - 1 : drawY + totalHeight - 1;
    uint8_t col = 0;
    for (const TableCell& cell : row.cells) {
      if (col >= columnCount) break;
      const uint8_t span = std::min<uint8_t>(cell.colSpan ? cell.colSpan : 1, columnCount - col);
      int lineY = rowY + TABLE_CELL_PADDING;
      for (const auto& line : cell.lines) {
        line->render(renderer, fontId, colX[col] + TABLE_CELL_PADDING, lineY);
        lineY += lineStep;
      }
      col = static_cast<uint8_t>(col + span);
      if (hasBorder && col < columnCount) renderer.drawLine(colX[col], rowY, colX[col], sepBottom, true);
    }
    rowY += row.height;
    if (hasBorder && r + 1 < rows.size()) {
      renderer.drawLine(drawX, rowY, drawX + totalWidth - 1, rowY, row.isHeaderRow ? 2 : 1, true);
    }
  }
}

bool PageTableFragment::serialize(Print& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, columnCount);
  serialization::writePod(file, lineStep);
  serialization::writePod(file, totalWidth);
  serialization::writePod(file, totalHeight);
  serialization::writePod(file, hasBorder);
  const uint16_t rowCount = static_cast<uint16_t>(rows.size());
  serialization::writePod(file, rowCount);
  for (const auto& row : rows) {
    serialization::writePod(file, row.height);
    serialization::writePod(file, row.isHeaderRow);
    const uint8_t cellCount = static_cast<uint8_t>(row.cells.size());
    serialization::writePod(file, cellCount);
    for (const auto& cell : row.cells) {
      serialization::writePod(file, cell.isHeader);
      serialization::writePod(file, cell.colSpan);
      const uint8_t lineCount = static_cast<uint8_t>(cell.lines.size());
      serialization::writePod(file, lineCount);
      for (const auto& line : cell.lines) {
        if (!line->serialize(file)) return false;
      }
    }
  }
  return true;
}

std::unique_ptr<PageTableFragment> PageTableFragment::deserialize(serialization::BufferedFileReader& in) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint8_t columnCount = 0;
  uint16_t lineStep = 0;
  uint16_t totalWidth = 0;
  uint16_t totalHeight = 0;
  uint16_t rowCount = 0;
  bool hasBorder = true;
  serialization::readPod(in, xPos);
  serialization::readPod(in, yPos);
  serialization::readPod(in, columnCount);
  serialization::readPod(in, lineStep);
  serialization::readPod(in, totalWidth);
  serialization::readPod(in, totalHeight);
  serialization::readPod(in, hasBorder);
  if (columnCount == 0 || columnCount > MAX_TABLE_COLS) {
    LOG_ERR("PGE", "TableFragment: invalid columnCount %u", columnCount);
    return nullptr;
  }
  serialization::readPod(in, rowCount);
  if (rowCount > MAX_TABLE_ROWS) {
    LOG_ERR("PGE", "TableFragment: invalid rowCount %u", rowCount);
    return nullptr;
  }
  std::vector<TableRow> rows;
  rows.reserve(rowCount);
  for (uint16_t r = 0; r < rowCount; r++) {
    TableRow row;
    uint8_t cellCount = 0;
    serialization::readPod(in, row.height);
    serialization::readPod(in, row.isHeaderRow);
    serialization::readPod(in, cellCount);
    if (cellCount > MAX_TABLE_COLS) {
      LOG_ERR("PGE", "TableFragment: invalid cellCount %u in row %u", cellCount, r);
      return nullptr;
    }
    row.cells.reserve(cellCount);
    for (uint8_t c = 0; c < cellCount; c++) {
      TableCell cell;
      uint8_t lineCount = 0;
      serialization::readPod(in, cell.isHeader);
      serialization::readPod(in, cell.colSpan);
      if (cell.colSpan == 0 || cell.colSpan > columnCount) {
        LOG_ERR("PGE", "TableFragment: invalid colSpan %u at row %u cell %u", cell.colSpan, r, c);
        return nullptr;
      }
      serialization::readPod(in, lineCount);
      if (lineCount > MAX_CELL_LINES) {
        LOG_ERR("PGE", "TableFragment: invalid lineCount %u at row %u cell %u", lineCount, r, c);
        return nullptr;
      }
      cell.lines.reserve(lineCount);
      for (uint8_t l = 0; l < lineCount; l++) {
        auto tb = TextBlock::deserialize(in);
        if (!tb) {
          LOG_ERR("PGE", "TableFragment: TextBlock deserialize failed r%u c%u l%u", r, c, l);
          return nullptr;
        }
        cell.lines.push_back(std::move(tb));
      }
      row.cells.push_back(std::move(cell));
    }
    rows.push_back(std::move(row));
  }
  auto fragment = makeUniqueNoThrow<PageTableFragment>(columnCount, lineStep, totalWidth, totalHeight, std::move(rows),
                                                       xPos, yPos, hasBorder);
  if (!fragment) LOG_ERR("PGE", "Deserialization failed: could not allocate PageTableFragment");
  return fragment;
}

void Page::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
  for (auto& element : elements) {
    element->render(renderer, fontId, xOffset, yOffset);
  }
}

void Page::renderImages(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
  for (auto& element : elements) {
    if (element->getTag() == TAG_PageImage) {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

int Page::renderImagesGray16(GfxRenderer& renderer, const int xOffset, const int yOffset,
                             const Gray16Sink& sink) const {
  int painted = 0;
  for (const auto& element : elements) {
    if (element->getTag() != TAG_PageImage) continue;
    const auto& pi = static_cast<const PageImage&>(*element);
    if (pi.getImageBlock().renderGray16(renderer, pi.xPos + xOffset, pi.yPos + yOffset, sink)) ++painted;
  }
  return painted;
}

void Page::renderWithImagePlaceholders(GfxRenderer& renderer, const int fontId, const int xOffset,
                                       const int yOffset) const {
  for (auto& element : elements) {
    if (element->getTag() == TAG_PageImage) {
      static_cast<const PageImage&>(*element).renderPlaceholder(renderer, xOffset, yOffset);
    } else {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

namespace {
// Width of one wrapped footnote line. The neutral path is the advance-table measurement the
// footnote code has always used (see countWrappedLines); otherwise the line is measured with
// the user's spacing, the same way footnoteLineDraw() draws it.
int footnoteLineAdvance(const GfxRenderer& renderer, const int fontId, const char* line,
                        const TextLayoutOptions& layout) {
  return layout.spacingIsNeutral() ? renderer.getTextAdvanceX(fontId, line, EpdFontFamily::REGULAR)
                                   : SpacedText::advance(renderer, fontId, line, layout);
}

void footnoteLineDraw(const GfxRenderer& renderer, const int fontId, const int x, const int y, const char* line,
                      const TextLayoutOptions& layout) {
  if (layout.spacingIsNeutral()) {
    renderer.drawText(fontId, x, y, line);
  } else {
    SpacedText::draw(renderer, fontId, x, y, line, layout);
  }
}
}  // namespace

size_t Page::splitWrappedAtLine(GfxRenderer& renderer, const int fontId, const char* text, const int maxLines,
                                const int maxWidth, const TextLayoutOptions& layout) {
  if (!text || text[0] == '\0' || maxLines <= 0 || maxWidth <= 0) return 0;
  char lineBuf[120];
  char wordBuf[48];
  int lineLen = 0;
  int lines = 1;
  const char* p = text;
  while (*p) {
    while (*p == ' ') p++;
    if (!*p) break;
    const char* wStart = p;
    int wLen = 0;
    while (*p && *p != ' ') {
      p++;
      wLen++;
    }
    int wCopy = wLen < (int)sizeof(wordBuf) - 1 ? wLen : (int)sizeof(wordBuf) - 1;
    memcpy(wordBuf, wStart, wCopy);
    wordBuf[wCopy] = '\0';
    if (lineLen == 0) {
      memcpy(lineBuf, wordBuf, wCopy + 1);
      lineLen = wCopy;
    } else {
      const int space = (lineLen + 1 + wCopy < (int)sizeof(lineBuf)) ? 1 : 0;
      if (space) {
        lineBuf[lineLen] = ' ';
        memcpy(lineBuf + lineLen + 1, wordBuf, wCopy);
        lineBuf[lineLen + 1 + wCopy] = '\0';
        // Must be the same measurement countWrappedLines()/drawWrappedText() use, or the
        // split lands on a different word than the draw pass wraps at and the part kept
        // on this page renders taller than the space reserved for it.
        if (footnoteLineAdvance(renderer, fontId, lineBuf, layout) > maxWidth) {
          if (lines >= maxLines) return static_cast<size_t>(wStart - text);
          lines++;
          memcpy(lineBuf, wordBuf, wCopy + 1);
          lineLen = wCopy;
        } else {
          lineLen += 1 + wCopy;
        }
      } else {
        if (lines >= maxLines) return static_cast<size_t>(wStart - text);
        lines++;
        memcpy(lineBuf, wordBuf, wCopy + 1);
        lineLen = wCopy;
      }
    }
  }
  return strlen(text);
}

int Page::countWrappedLines(GfxRenderer& renderer, const int fontId, const char* text, const int maxWidth,
                            const TextLayoutOptions& layout) {
  if (!text || text[0] == '\0' || maxWidth <= 0) return 0;
  char lineBuf[120];
  char wordBuf[48];
  int lineLen = 0;
  int lines = 1;
  const char* p = text;
  while (*p) {
    while (*p == ' ') p++;
    if (!*p) break;
    int wLen = 0;
    const char* wStart = p;
    while (*p && *p != ' ') {
      p++;
      wLen++;
    }
    int wCopy = wLen < (int)sizeof(wordBuf) - 1 ? wLen : (int)sizeof(wordBuf) - 1;
    memcpy(wordBuf, wStart, wCopy);
    wordBuf[wCopy] = '\0';
    if (lineLen == 0) {
      memcpy(lineBuf, wordBuf, wCopy + 1);
      lineLen = wCopy;
    } else {
      const int savedLen = lineLen;
      const int space = (lineLen + 1 + wCopy < (int)sizeof(lineBuf)) ? 1 : 0;
      if (space) {
        lineBuf[lineLen] = ' ';
        memcpy(lineBuf + lineLen + 1, wordBuf, wCopy);
        lineBuf[lineLen + 1 + wCopy] = '\0';
        // Use the advance-table path (getTextAdvanceX), not getTextWidth's per-glyph
        // iteration: for SD-card fonts the latter loads each glyph through the 8-slot
        // on-demand overflow ring (SD I/O + log spam per glyph). The footnote glyphs are
        // prewarmed into the advance table in parseAndBuildPages().
        if (footnoteLineAdvance(renderer, fontId, lineBuf, layout) > maxWidth) {
          // Doesn't fit: new line
          lineBuf[savedLen] = '\0';
          lines++;
          memcpy(lineBuf, wordBuf, wCopy + 1);
          lineLen = wCopy;
        } else {
          lineLen += 1 + wCopy;
        }
      } else {
        // Word can't fit in buffer alongside existing line: force new line
        lines++;
        memcpy(lineBuf, wordBuf, wCopy + 1);
        lineLen = wCopy;
      }
    }
  }
  return lines;
}

namespace {
void drawWrappedText(GfxRenderer& renderer, const int fontId, const char* text, const int x, int& y, const int maxWidth,
                     const int lineH, const TextLayoutOptions& layout) {
  char lineBuf[120];
  char wordBuf[48];
  int lineLen = 0;
  const char* p = text;
  while (true) {
    while (*p == ' ') p++;
    if (!*p) break;
    int wLen = 0;
    const char* wStart = p;
    while (*p && *p != ' ') {
      p++;
      wLen++;
    }
    int wCopy = wLen < (int)sizeof(wordBuf) - 1 ? wLen : (int)sizeof(wordBuf) - 1;
    memcpy(wordBuf, wStart, wCopy);
    wordBuf[wCopy] = '\0';
    if (lineLen == 0) {
      memcpy(lineBuf, wordBuf, wCopy + 1);
      lineLen = wCopy;
    } else {
      const int savedLen = lineLen;
      const int space = (lineLen + 1 + wCopy < (int)sizeof(lineBuf)) ? 1 : 0;
      if (space) {
        lineBuf[lineLen] = ' ';
        memcpy(lineBuf + lineLen + 1, wordBuf, wCopy);
        lineBuf[lineLen + 1 + wCopy] = '\0';
        // Advance-table measurement (see countWrappedLines) to avoid SD-font glyph thrash.
        if (footnoteLineAdvance(renderer, fontId, lineBuf, layout) > maxWidth) {
          // Flush line without this word
          lineBuf[savedLen] = '\0';
          footnoteLineDraw(renderer, fontId, x, y, lineBuf, layout);
          y += lineH;
          memcpy(lineBuf, wordBuf, wCopy + 1);
          lineLen = wCopy;
        } else {
          lineLen += 1 + wCopy;
        }
      } else {
        // Word + existing line overflow buffer: flush and start fresh
        footnoteLineDraw(renderer, fontId, x, y, lineBuf, layout);
        y += lineH;
        memcpy(lineBuf, wordBuf, wCopy + 1);
        lineLen = wCopy;
      }
    }
  }
  if (lineLen > 0) {
    footnoteLineDraw(renderer, fontId, x, y, lineBuf, layout);
    y += lineH;
  }
}
}  // namespace

void Page::renderFootnotes(GfxRenderer& renderer, const int fontId, const int xOffset, const int viewportBottom,
                           const int viewportWidth, const TextLayoutOptions& layout) const {
  const int lineH = renderer.getLineHeight(fontId);
  const int effectiveBottom = viewportBottom - lineH / 2;

  // Cap total footnote area at half the screen so it can never overlap main content
  const int maxFootnoteAreaH = renderer.getScreenHeight() / 2;
  const int maxLines = (maxFootnoteAreaH - 4) / lineH;

  int totalLines = 0;
  int includedFootnotes = 0;
  for (const auto& fn : footnotes) {
    if (!fn.hasText()) continue;
    // Prewarm SD-card glyph metrics so this measurement (and the draw pass below) hit the
    // persistent advance table instead of the 8-slot on-demand overflow ring. Pages loaded
    // from cache never went through the parser's prewarm, so it must happen here too.
    // No-op for flash-resident fonts.
    renderer.ensureSdCardFontReady(fontId, fn.text.get());
    const int fnLines = countWrappedLines(renderer, fontId, fn.text.get(), viewportWidth, layout);
    if (totalLines + fnLines > maxLines) break;
    totalLines += fnLines;
    includedFootnotes++;
  }
  if (totalLines == 0) return;

  const int ruleY = effectiveBottom - totalLines * lineH - 4;
  renderer.drawLine(xOffset, ruleY, xOffset + viewportWidth / 3, ruleY);

  int y = ruleY + 4;
  int drawn = 0;
  for (const auto& fn : footnotes) {
    if (!fn.hasText()) continue;
    if (drawn >= includedFootnotes) break;
    drawWrappedText(renderer, fontId, fn.text.get(), xOffset, y, viewportWidth, lineH, layout);
    drawn++;
  }
}

bool Page::serialize(Print& file) const {
  const uint16_t count = elements.size();
  serialization::writePod(file, count);

  for (const auto& el : elements) {
    // Use getTag() method to determine type
    serialization::writePod(file, static_cast<uint8_t>(el->getTag()));

    if (!el->serialize(file)) {
      return false;
    }
  }

  // Serialize footnotes (clamp to MAX_FOOTNOTES_PER_PAGE to match addFootnote/deserialize limits)
  const uint16_t fnCount = std::min<uint16_t>(footnotes.size(), MAX_FOOTNOTES_PER_PAGE);
  serialization::writePod(file, fnCount);
  for (uint16_t i = 0; i < fnCount; i++) {
    const auto& fn = footnotes[i];
    // Length-prefixed body, not a fixed field: a page's notes are short, and writing
    // the old 1KB worst case per entry cost the same again in every section file.
    const uint16_t textLen = fn.hasText() ? static_cast<uint16_t>(strlen(fn.text.get())) : 0;
    if (file.write(reinterpret_cast<const uint8_t*>(fn.number), sizeof(fn.number)) != sizeof(fn.number) ||
        file.write(reinterpret_cast<const uint8_t*>(fn.href), sizeof(fn.href)) != sizeof(fn.href)) {
      LOG_ERR("PGE", "Failed to write footnote");
      return false;
    }
    serialization::writePod(file, textLen);
    if (textLen > 0 && file.write(reinterpret_cast<const uint8_t*>(fn.text.get()), textLen) != textLen) {
      LOG_ERR("PGE", "Failed to write footnote text");
      return false;
    }
  }

  return true;
}

std::unique_ptr<Page> Page::deserialize(serialization::BufferedFileReader& in) {
  auto page = std::unique_ptr<Page>(new (std::nothrow) Page());

  uint16_t count;
  serialization::readPod(in, count);

  for (uint16_t i = 0; i < count; i++) {
    uint8_t tag;
    serialization::readPod(in, tag);

    if (tag == TAG_PageLine) {
      auto pl = PageLine::deserialize(in);
      if (!pl) {
        return nullptr;
      }
      page->elements.push_back(std::move(pl));
    } else if (tag == TAG_PageImage) {
      auto pi = PageImage::deserialize(in);
      if (!pi) {
        return nullptr;
      }
      page->elements.push_back(std::move(pi));
    } else if (tag == TAG_PageHorizontalRule) {
      auto rule = PageHorizontalRule::deserialize(in);
      if (!rule) {
        return nullptr;
      }
      page->elements.push_back(std::move(rule));
    } else if (tag == TAG_PageTable) {
      auto table = PageTableFragment::deserialize(in);
      if (!table) {
        return nullptr;
      }
      page->elements.push_back(std::move(table));
    } else if (tag == TAG_PageBorderBox) {
      auto box = PageBorderBox::deserialize(in);
      if (!box) {
        return nullptr;
      }
      page->elements.push_back(std::move(box));
    } else {
      LOG_ERR("PGE", "Deserialization failed: Unknown tag %u", tag);
      return nullptr;
    }
  }

  // Deserialize footnotes
  uint16_t fnCount;
  serialization::readPod(in, fnCount);
  if (fnCount > MAX_FOOTNOTES_PER_PAGE) {
    LOG_ERR("PGE", "Invalid footnote count %u", fnCount);
    return nullptr;
  }
  page->footnotes.resize(fnCount);
  for (uint16_t i = 0; i < fnCount; i++) {
    auto& entry = page->footnotes[i];
    if (in.read(entry.number, sizeof(entry.number)) != sizeof(entry.number) ||
        in.read(entry.href, sizeof(entry.href)) != sizeof(entry.href)) {
      LOG_ERR("PGE", "Failed to read footnote %u", i);
      return nullptr;
    }
    entry.number[sizeof(entry.number) - 1] = '\0';
    entry.href[sizeof(entry.href) - 1] = '\0';

    uint16_t textLen;
    serialization::readPod(in, textLen);
    if (textLen > MAX_FOOTNOTE_TEXT_BYTES) {
      LOG_ERR("PGE", "Invalid footnote text length %u", textLen);
      return nullptr;
    }
    if (textLen > 0) {
      auto buf = std::unique_ptr<char[]>(new (std::nothrow) char[textLen + 1]);
      if (!buf) {
        // Skip the body rather than fail the page: the note renders blank and its
        // reference still works from the menu. The seek keeps the stream aligned
        // for the entries after it.
        LOG_ERR("PGE", "No heap for footnote text (%u bytes); skipping body", textLen);
        if (!in.seek(in.position() + textLen)) return nullptr;
      } else if (in.read(buf.get(), textLen) != textLen) {
        LOG_ERR("PGE", "Failed to read footnote text %u", i);
        return nullptr;
      } else {
        buf[textLen] = '\0';
        entry.text = std::move(buf);
      }
    }
  }

  return page;
}
