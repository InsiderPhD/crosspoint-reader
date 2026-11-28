#include "ChapterHtmlSlimParser.h"

#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <XmlParserUtils.h>
#include <ZipFile.h>
#include <expat.h>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <new>

#include "../../Epub.h"
#include "../Page.h"
#include "../VisibleTextUtils.h"
#include "../converters/ImageDecoderFactory.h"
#include "../converters/ImageDimsProbe.h"
#include "../converters/ImageToFramebufferDecoder.h"
#include "../htmlEntities.h"

// ---------------------------------------------------------------------------
// Pre-scanner: lightweight first pass to collect id → text pairs so footnote
// body text is available when we build pages in the main parse pass.
// ---------------------------------------------------------------------------
namespace {

struct PreScanState {
  FootnoteBodyEntry* entries;
  int maxEntries;
  FootnoteBodyPool* pool = nullptr;  // backing store for captured body text
  bool poolExhausted = false;        // set once a body could not be stored
  int count = 0;
  int depth = 0;
  bool capturing = false;
  int captureDepth = -1;
  char currentId[64] = {};
  // Body text is accumulated straight into the pool's tail (see FootnoteBodyPool),
  // not a fixed scratch buffer: a 1KB buffer here used to cut long footnotes off
  // mid-sentence before the layout ever got to flow them across pages.
  char* currentText = nullptr;
  int currentTextCap = 0;
  int currentTextLen = 0;
  bool bodyTruncated = false;  // a body hit MAX_BODY_BYTES / the pool tail
  // Cross-file href collection (optional — nullptr means disabled)
  char (*crossFiles)[80] = nullptr;
  int* crossFileCount = nullptr;
  int maxCrossFiles = 0;
  // Target fragment filter: when set, only capture id elements in this list
  char (*targetFragments)[64] = nullptr;
  int targetFragmentCount = 0;
  // Target fragment collection: when set, append any href fragments found here
  char (*collectFragments)[64] = nullptr;
  int* collectFragmentCount = nullptr;
  int maxCollectFragments = 0;

  static void XMLCALL onStart(void* ud, const XML_Char* name, const XML_Char** atts) {
    auto* self = static_cast<PreScanState*>(ud);
    self->depth++;
    if (!atts) return;
    // Collect cross-file hrefs and fragment IDs from <a href="...#fragment">
    if (strcmp(name, "a") == 0) {
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "href") == 0) {
          const char* href = atts[i + 1];
          if (!href || href[0] == '\0') break;
          const char* hash = strchr(href, '#');
          // Collect fragment (same-file or cross-file) into target list
          if (hash && hash[1] != '\0' && self->collectFragments && self->collectFragmentCount) {
            const char* frag = hash + 1;
            bool found = false;
            for (int j = 0; j < *self->collectFragmentCount; j++) {
              if (strcmp(self->collectFragments[j], frag) == 0) {
                found = true;
                break;
              }
            }
            if (!found && *self->collectFragmentCount < self->maxCollectFragments) {
              strncpy(self->collectFragments[*self->collectFragmentCount], frag, 63);
              self->collectFragments[*self->collectFragmentCount][63] = '\0';
              (*self->collectFragmentCount)++;
            }
          }
          // Collect cross-file filename
          if (self->crossFiles && href[0] != '#' && hash && hash > href) {
            const size_t fnameLen = static_cast<size_t>(hash - href);
            if (fnameLen > 0 && fnameLen < 80 && *self->crossFileCount < self->maxCrossFiles) {
              bool found = false;
              for (int j = 0; j < *self->crossFileCount; j++) {
                if (strncmp(self->crossFiles[j], href, fnameLen) == 0 && self->crossFiles[j][fnameLen] == '\0') {
                  found = true;
                  break;
                }
              }
              if (!found) {
                strncpy(self->crossFiles[*self->crossFileCount], href, fnameLen);
                self->crossFiles[*self->crossFileCount][fnameLen] = '\0';
                (*self->crossFileCount)++;
              }
            }
          }
          break;
        }
      }
    }
    // Start or reset capture for each element with an id.
    // If targetFragments is set, only capture elements whose id is in the list.
    // Never capture heading elements (h1–h6) — they are chapter/section titles, not footnote bodies.
    if (self->count >= self->maxEntries) return;
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && name[2] == '\0') return;
    for (int i = 0; atts[i]; i += 2) {
      if (strcmp(atts[i], "id") == 0 && atts[i + 1][0] != '\0') {
        const char* id = atts[i + 1];
        if (self->targetFragments) {
          bool isTarget = false;
          for (int j = 0; j < self->targetFragmentCount; j++) {
            if (strcmp(self->targetFragments[j], id) == 0) {
              isTarget = true;
              break;
            }
          }
          if (!isTarget) break;  // not a target — skip without resetting capture
        }
        if (!self->pool) break;
        // Re-fetch the capture area on every start: a committed body moved the tail.
        self->currentText = self->pool->captureBuffer();
        self->currentTextCap = self->pool->captureCapacity();
        if (!self->currentText || self->currentTextCap <= 0) {
          self->poolExhausted = true;
          break;
        }
        strncpy(self->currentId, id, sizeof(self->currentId) - 1);
        self->currentId[sizeof(self->currentId) - 1] = '\0';
        self->capturing = true;
        self->captureDepth = self->depth;
        self->currentText[0] = '\0';
        self->currentTextLen = 0;
        break;
      }
    }
  }

  static void XMLCALL onChars(void* ud, const XML_Char* s, int len) {
    auto* self = static_cast<PreScanState*>(ud);
    if (!self->capturing || !self->currentText) return;
    for (int i = 0; i < len; i++) {
      if (self->currentTextLen >= self->currentTextCap) {
        self->bodyTruncated = true;
        break;
      }
      char c = s[i];
      // Normalize HTML whitespace: newlines/tabs (used for source formatting) become spaces.
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
      // Skip leading whitespace
      if (self->currentTextLen == 0 && c == ' ') continue;
      // Collapse consecutive whitespace
      if (c == ' ' && self->currentTextLen > 0 && self->currentText[self->currentTextLen - 1] == ' ') continue;
      self->currentText[self->currentTextLen++] = c;
    }
    self->currentText[self->currentTextLen] = '\0';
  }

  // No-op handler so expat does not error on HTML entities (&nbsp; etc.)
  static void XMLCALL onDefaultExpand(void* /*ud*/, const XML_Char* /*s*/, int /*len*/) {}

  // Returns the byte offset after leading whitespace (ASCII + common UTF-8 whitespace
  // sequences such as NBSP U+00A0, ZWSP U+200B, BOM U+FEFF, etc.) — these don't have
  // glyphs in the reader fonts and would render as the missing-glyph indicator.
  static int skipLeadingWhitespace(const char* s, int len) {
    int i = 0;
    while (i < len) {
      const unsigned char c = static_cast<unsigned char>(s[i]);
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x0B || c == 0x0C) {
        i++;
        continue;
      }
      // U+00A0 NO-BREAK SPACE: 0xC2 0xA0
      if (c == 0xC2 && i + 1 < len && static_cast<unsigned char>(s[i + 1]) == 0xA0) {
        i += 2;
        continue;
      }
      // U+FEFF BOM / U+FFF9-U+FFFB interlinear: 0xEF 0xBB 0xBF / 0xEF 0xBF ...
      if (c == 0xEF && i + 2 < len) {
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        if (b1 == 0xBB && b2 == 0xBF) {
          i += 3;
          continue;
        }
        if (b1 == 0xBF && (b2 == 0xB9 || b2 == 0xBA || b2 == 0xBB)) {
          i += 3;
          continue;
        }
      }
      // U+2000–U+200F (general punctuation spaces, ZWSP, joiners): 0xE2 0x80 0x80–0x8F
      // U+2028–U+202F (line/para sep, narrow nbsp): 0xE2 0x80 0xA8–0xAF
      if (c == 0xE2 && i + 2 < len && static_cast<unsigned char>(s[i + 1]) == 0x80) {
        const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        if ((b2 >= 0x80 && b2 <= 0x8F) || (b2 >= 0xA8 && b2 <= 0xAF)) {
          i += 3;
          continue;
        }
      }
      // U+3000 IDEOGRAPHIC SPACE: 0xE3 0x80 0x80
      if (c == 0xE3 && i + 2 < len && static_cast<unsigned char>(s[i + 1]) == 0x80 &&
          static_cast<unsigned char>(s[i + 2]) == 0x80) {
        i += 3;
        continue;
      }
      break;
    }
    return i;
  }

  static void XMLCALL onEnd(void* ud, const XML_Char* name) {
    auto* self = static_cast<PreScanState*>(ud);
    if (self->capturing && self->depth == self->captureDepth) {
      // Trim trailing whitespace (ASCII)
      while (self->currentTextLen > 0) {
        char last = self->currentText[self->currentTextLen - 1];
        if (last == ' ' || last == '\n' || last == '\r' || last == '\t') {
          self->currentText[--self->currentTextLen] = '\0';
        } else {
          break;
        }
      }
      // Strip leading Unicode whitespace (NBSP, BOM, etc. that have no glyph in reader fonts)
      const int leadOffset = skipLeadingWhitespace(self->currentText, self->currentTextLen);
      if (leadOffset > 0) {
        const int newLen = self->currentTextLen - leadOffset;
        memmove(self->currentText, self->currentText + leadOffset, newLen);
        self->currentText[newLen] = '\0';
        self->currentTextLen = newLen;
      }
      if (self->currentTextLen > 0 && self->count < self->maxEntries && self->pool) {
        // Commit the body to the shared pool first: an entry with no text is
        // worse than no entry at all, because lookupFootnoteText would return
        // nullptr and the reference would silently render blank. If the pool is
        // full, drop the entry so the footnote falls back to off-page display.
        const uint16_t offset = self->pool->commitCapture(static_cast<uint16_t>(self->currentTextLen));
        if (offset == FOOTNOTE_POOL_NO_TEXT) {
          self->poolExhausted = true;
        } else {
          strncpy(self->entries[self->count].id, self->currentId, sizeof(self->entries[0].id) - 1);
          self->entries[self->count].id[sizeof(self->entries[0].id) - 1] = '\0';
          self->entries[self->count].textOffset = offset;
          self->count++;
        }
      }
      self->capturing = false;
      self->captureDepth = -1;
    }
    self->depth--;
  }
};

// Largest offset at or before `maxLen` that a footnote body can be cut at without
// splitting a word. Falls back to the last UTF-8 lead byte so a hard cut can never
// leave half a multi-byte character behind (it would render as the missing-glyph box).
// Returns 0 when neither exists, letting the caller decide.
size_t lastBreakAtOrBefore(const char* text, const size_t maxLen) {
  size_t space = 0;
  size_t charStart = 0;
  for (size_t i = 0; i < maxLen && text[i]; i++) {
    if (text[i] == ' ') space = i;
    if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) charStart = i;
  }
  return space > 0 ? space : charStart;
}

}  // namespace

// Minimum file size (in bytes) to show indexing popup - smaller chapters don't benefit from it
constexpr size_t MIN_SIZE_FOR_POPUP = 10 * 1024;  // 10KB
constexpr size_t PARSE_BUFFER_SIZE = 1024;

// Hard cap on the number of anchor IDs recorded per chapter. Legitimate navigation
// anchors (TOC entries, footnotes, cross-references) rarely exceed a few hundred per
// chapter. A runaway count usually means a converter injected machine-generated IDs on
// every text fragment (e.g. Kobo KePub spans). The cap prevents unbounded heap growth
// on resource-constrained devices (~380KB heap). TOC anchors bypass this cap.
constexpr size_t MAX_ANCHORS_PER_CHAPTER = 1024;
// Staging for the anchor spill: a page-list book writes one short record per printed page.
constexpr size_t ANCHOR_SPILL_BUFFER_BYTES = 512;

// Table grid: per-ROW buffer budget. Deterministic attributed bytes rather than a heap sample
// (a heap check only trips once the memory is already committed). Charged per word, so it can
// act with a cell still open.
constexpr size_t MAX_TABLE_ROW_BUFFER_BYTES = 12 * 1024;
constexpr size_t TABLE_BUFFER_BYTES_PER_WORD = 48;  // std::string (24B) + deque slot + style/continue bits
constexpr size_t TABLE_BUFFER_SSO_CAPACITY = 15;    // longer words own a heap block
// NOT witchhunt's 128: our ParsedText holds a std::deque, and libstdc++ allocates its 8-slot
// map plus one 512B node at construction, so an EMPTY cell already holds ~700B.
constexpr size_t TABLE_BUFFER_BYTES_PER_CELL = 704;
// Row-layout gate: soft free floor, hard contiguous floor (a cell line is one small TextBlock
// arena). Slack: largest-free-block reads land a few bytes under a power of two.
constexpr uint32_t TABLE_MIN_FREE_HEAP = 18 * 1024;
constexpr uint32_t TABLE_MIN_CONTIG_HEAP = 6 * 1024 - 16;

// Grid cells: left-aligned (justifying a narrow column is all rivers), no first-line indent.
BlockStyle gridCellBlockStyle() {
  BlockStyle bs;
  bs.alignment = CssTextAlign::Left;
  bs.textAlignDefined = true;
  bs.textIndentDefined = true;  // textIndent 0 -> applyParagraphIndent adds no em-space
  return bs;
}

constexpr const char* HEADER_TAGS[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
constexpr int NUM_HEADER_TAGS = sizeof(HEADER_TAGS) / sizeof(HEADER_TAGS[0]);
// "caption" is a block so it lays out as its own paragraph above the grid (see endElement).
// "pre" was dropped from this list by an upstream merge (5bfdeca42), which left the <pre>
// handling below unreachable; restored.
// "fieldset" draws as an outlined box (reader default in startElement, publisher CSS wins).
constexpr const char* BLOCK_TAGS[] = {"p", "li", "div", "br", "blockquote", "caption", "pre", "fieldset"};
constexpr int NUM_BLOCK_TAGS = sizeof(BLOCK_TAGS) / sizeof(BLOCK_TAGS[0]);
constexpr const char* BOLD_TAGS[] = {"b", "strong"};
constexpr int NUM_BOLD_TAGS = sizeof(BOLD_TAGS) / sizeof(BOLD_TAGS[0]);
constexpr const char* ITALIC_TAGS[] = {"i", "em"};
constexpr int NUM_ITALIC_TAGS = sizeof(ITALIC_TAGS) / sizeof(ITALIC_TAGS[0]);
constexpr const char* UNDERLINE_TAGS[] = {"u", "ins"};
constexpr int NUM_UNDERLINE_TAGS = sizeof(UNDERLINE_TAGS) / sizeof(UNDERLINE_TAGS[0]);
constexpr const char* IMAGE_TAGS[] = {"img"};
constexpr int NUM_IMAGE_TAGS = sizeof(IMAGE_TAGS) / sizeof(IMAGE_TAGS[0]);

bool isWhitespace(const char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t'; }

// given the start and end of a tag, check to see if it matches a known tag
bool matches(const char* tag_name, const char* const possible_tags[], const int possible_tag_count) {
  for (int i = 0; i < possible_tag_count; i++) {
    if (strcmp(tag_name, possible_tags[i]) == 0) {
      return true;
    }
  }
  return false;
}

const char* getAttribute(const XML_Char** atts, const char* attrName) {
  if (!atts) return nullptr;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], attrName) == 0) return atts[i + 1];
  }
  return nullptr;
}

// Returns true if the HTML element is a purely inline, non-navigable wrapper.
// IDs on these elements are never meaningful navigation targets in epub content.
// Reading-system converters (Kobo KePub, Calibre, etc.) frequently inject thousands
// of such IDs for progress tracking or internal bookkeeping, and recording each one
// as a navigation anchor exhausts the heap on memory-constrained devices.
// Block-level, sectioning, and structural elements are always considered navigable.
bool isNonNavigableInlineElement(const char* name) { return strcmp(name, "span") == 0; }

// "page_12", "Page-12", "pg12", "pagebreak_12": the ids converters give page-break
// markers that carry no epub:type. Deliberately narrow -- it gates what gets
// recorded as an anchor, and only in books that ship a page list.
bool looksLikePageBreakId(const char* id) {
  const char* p = id;
  if (strncasecmp(p, "pagebreak", 9) == 0) {
    p += 9;
  } else if (strncasecmp(p, "page", 4) == 0) {
    p += 4;
  } else if (strncasecmp(p, "pg", 2) == 0) {
    p += 2;
  } else {
    return false;
  }
  if (*p == '_' || *p == '-') ++p;
  return *p >= '0' && *p <= '9';
}

bool isInternalEpubLink(const char* href) {
  if (!href || href[0] == '\0') return false;
  if (strncmp(href, "http://", 7) == 0 || strncmp(href, "https://", 8) == 0) return false;
  if (strncmp(href, "mailto:", 7) == 0) return false;
  if (strncmp(href, "ftp://", 6) == 0) return false;
  if (strncmp(href, "tel:", 4) == 0) return false;
  if (strncmp(href, "javascript:", 11) == 0) return false;
  return true;
}

bool isHeaderOrBlock(const char* name) {
  return matches(name, HEADER_TAGS, NUM_HEADER_TAGS) || matches(name, BLOCK_TAGS, NUM_BLOCK_TAGS);
}

bool isTableStructuralTag(const char* name) {
  return strcmp(name, "table") == 0 || strcmp(name, "tr") == 0 || strcmp(name, "td") == 0 || strcmp(name, "th") == 0;
}

// Update effective bold/italic/underline based on block style and inline style stack
void ChapterHtmlSlimParser::updateEffectiveInlineStyle() {
  // Start with block-level styles
  effectiveBold = currentCssStyle.hasFontWeight() && currentCssStyle.fontWeight == CssFontWeight::Bold;
  effectiveItalic = currentCssStyle.hasFontStyle() && currentCssStyle.fontStyle == CssFontStyle::Italic;
  effectiveUnderline =
      currentCssStyle.hasTextDecoration() && currentCssStyle.textDecoration == CssTextDecoration::Underline;
  effectiveDirectionDefined = currentCssStyle.hasDirection();
  effectiveDirection = currentCssStyle.direction;
  effectiveSup = false;
  effectiveSub = false;
  effectiveSmallCaps = currentCssStyle.smallCapsDefined && currentCssStyle.smallCaps;

  // Apply inline style stack in order
  for (const auto& entry : inlineStyleStack) {
    if (entry.hasBold) {
      effectiveBold = entry.bold;
    }
    if (entry.hasItalic) {
      effectiveItalic = entry.italic;
    }
    if (entry.hasUnderline) {
      effectiveUnderline = entry.underline;
    }
    if (entry.hasDirection) {
      effectiveDirectionDefined = true;
      effectiveDirection = entry.direction;
    }
    if (entry.hasSup) {
      effectiveSup = entry.sup;
      if (entry.sup) effectiveSub = false;
    }
    if (entry.hasSub) {
      effectiveSub = entry.sub;
      if (entry.sub) effectiveSup = false;
    }
    if (entry.hasSmallCaps) effectiveSmallCaps = entry.smallCaps;
  }
}

// flush the contents of partWordBuffer to currentTextBlock
void ChapterHtmlSlimParser::flushPartWordBuffer() {
  // Determine font style from depth-based tracking and CSS effective style
  const bool isBold = boldUntilDepth < depth || effectiveBold;
  const bool isItalic = italicUntilDepth < depth || effectiveItalic;
  const bool isUnderline = underlineUntilDepth < depth || effectiveUnderline;

  // Combine style flags using bitwise OR
  EpdFontFamily::Style fontStyle = EpdFontFamily::REGULAR;
  if (isBold) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::BOLD);
  }
  if (isItalic) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::ITALIC);
  }
  if (isUnderline) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::UNDERLINE);
  }
  if (effectiveSup) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUP);
  } else if (effectiveSub) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SUB);
  }
  if (effectiveSmallCaps) {
    fontStyle = static_cast<EpdFontFamily::Style>(fontStyle | EpdFontFamily::SMALL_CAPS);
  }

  // flush the buffer
  partWordBuffer[partWordBufferIndex] = '\0';
  if (currentTableCell && currentTableCell->text) {
    currentTableCell->text->addWord(partWordBuffer, fontStyle, false, nextWordContinues, partWordVisibleOffset);
    // Charge only rows still headed for the grid; degraded cells drain at </td>.
    if (currentTable && !currentTable->degraded && !currentTable->rowDegraded) {
      currentTable->pendingRowBytes += TABLE_BUFFER_BYTES_PER_WORD;
      if (static_cast<size_t>(partWordBufferIndex) > TABLE_BUFFER_SSO_CAPACITY) {
        currentTable->pendingRowBytes += partWordBufferIndex + 1;
      }
      // A one-cell row has no next <td> to switch at: drain now, with the cell open.
      if (currentTable->pendingRowBytes >= MAX_TABLE_ROW_BUFFER_BYTES) degradeRowAtOpenCell("row size budget");
    }
  } else if (currentTextBlock) {
    resolveLeadingImageAsInline();
    currentTextBlock->addWord(partWordBuffer, fontStyle, false, nextWordContinues, partWordVisibleOffset);
  }
  partWordBufferIndex = 0;
  nextWordContinues = false;
}

BlockStyle ChapterHtmlSlimParser::neutralBlockStyle() const {
  BlockStyle style;
  style.alignment = (paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                        ? CssTextAlign::Justify
                        : static_cast<CssTextAlign>(paragraphAlignment);
  return style;
}

void ChapterHtmlSlimParser::completeCurrentPage() {
  for (uint8_t i = 0; i < boxScopeCount; ++i) {
    BoxScope& box = boxScopes[i];
    emitBoxSegment(box, false);
    if (box.top >= 0) box.continued = true;
    box.top = box.bottom = -1;
  }
  // A page nothing claimed an offset for (only spacing or a frame on it) starts where parsing is.
  setCurrentPageVisibleOffset(visibleTextOffset);
  completePageFn(std::move(currentPage), xpathParagraphIndex, xpathListItemIndex, currentPageVisibleOffset);
  completedPageCount++;
  currentPageVisibleOffsetSet = false;
  paragraphLinesOnPage = 0;
}

size_t ChapterHtmlSlimParser::linesToCarry() const {
  // Only plain runs of PageLines are moved: a box frame, an inline image, footnotes already
  // attached to this page or a table row would all be split from their lines.
  const size_t onPage = paragraphLinesOnPage;
  if (onPage == 0 || !currentPage || !currentTextBlock || currentTable || boxScopeCount > 0 ||
      paragraphHasInlineImages || !currentPage->footnotes.empty()) {
    return 0;
  }
  size_t carry = 0;
  const uint16_t after = currentTextBlock->linesAfterCurrentLine();
  if (after != ParsedText::LINES_AFTER_UNKNOWN) {
    const size_t arriving = static_cast<size_t>(after) + 1;  // this line and the rest
    if (arriving < blockWidows) carry = blockWidows - arriving;
  }
  if (carry > onPage) carry = onPage;
  if (onPage - carry < blockOrphans) carry = onPage;  // too few left behind: move them all
  if (carry == 0 || carry > MAX_CARRIED_LINES) return 0;
  const auto& elements = currentPage->elements;
  // Something must stay on this page, and every element moved must be one of these lines.
  if (carry >= elements.size()) return 0;
  for (size_t i = elements.size() - carry; i < elements.size(); ++i) {
    if (elements[i]->getTag() != TAG_PageLine) return 0;
  }
  return carry;
}

void ChapterHtmlSlimParser::breakPageCarryingLines(const size_t carry) {
  // carry <= MAX_CARRIED_LINES (linesToCarry): a fixed array of owners, no allocation.
  std::unique_ptr<PageElement> moved[MAX_CARRIED_LINES];
  auto& elements = currentPage->elements;
  const size_t first = elements.size() - carry;
  const int top = elements[first]->yPos;
  for (size_t i = 0; i < carry; ++i) moved[i] = std::move(elements[first + i]);
  elements.resize(first);
  const uint32_t firstOffset = recentLineOffsets[(recentLineHead + MAX_CARRIED_LINES - carry) % MAX_CARRIED_LINES];
  const int carriedHeight = currentPageNextY - top;

  completeCurrentPage();
  currentPage.reset(new (std::nothrow) Page());
  if (!currentPage) {
    LOG_ERR("EHP", "OOM: page for carried lines");
    return;
  }
  setCurrentPageVisibleOffset(firstOffset);
  if (currentPage->elements.capacity() < carry) currentPage->elements.reserve(carry);
  for (size_t i = 0; i < carry; ++i) {
    moved[i]->yPos = static_cast<int16_t>(moved[i]->yPos - top);
    currentPage->elements.push_back(std::move(moved[i]));
  }
  currentPageNextY = static_cast<int16_t>(carriedHeight);
  previousBlockBottomMargin = 0;
  paragraphLinesOnPage = static_cast<uint8_t>(carry);
}

void ChapterHtmlSlimParser::setCurrentPageVisibleOffset(const uint32_t offset) {
  if (currentPageVisibleOffsetSet) return;
  // The first page always begins at the start of the body, even when the XHTML
  // contains leading formatting whitespace before its first rendered word.
  currentPageVisibleOffset = completedPageCount == 0 ? 0 : offset;
  currentPageVisibleOffsetSet = true;
}

void ChapterHtmlSlimParser::forcePageBreak() {
  if (partWordBufferIndex > 0) flushPartWordBuffer();
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    makePages();
    currentTextBlock->setBlockStyle(neutralBlockStyle());
  }
  if (!currentPage || currentPage->elements.empty()) return;  // already at the top of a page
  completeCurrentPage();
  currentPage.reset(new (std::nothrow) Page());
  if (!currentPage) LOG_ERR("EHP", "Failed to create page after forced break");
  currentPageNextY = 0;
  previousBlockBottomMargin = 0;
}

// Something was placed on the page between `top` and `bottom`: every open box grows to hold it.
void ChapterHtmlSlimParser::noteContent(const int top, const int bottom) {
  for (uint8_t i = 0; i < boxScopeCount; ++i) {
    BoxScope& box = boxScopes[i];
    if (box.top < 0) box.top = static_cast<int16_t>(top);
    box.bottom = static_cast<int16_t>(std::max<int>(box.bottom, bottom));
  }
}

// Called for a block element before its style joins the stack. When the element has a visible
// border or a shade, widens its padding so text clears the frame and starts tracking its extent.
void ChapterHtmlSlimParser::openBoxScope(BlockStyle& ownStyle, const CssStyle& cssStyle) {
  const bool shaded = cssStyle.defined.shaded;
  if (currentTable || boxScopeCount >= MAX_BOX_SCOPES || (!cssStyle.hasVisibleBorder() && !shaded)) return;

  // What came before must not end up inside the frame.
  if (partWordBufferIndex > 0) flushPartWordBuffer();
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    makePages();
    currentTextBlock->setBlockStyle(neutralBlockStyle());
  }

  BoxScope box;
  box.depth = static_cast<int16_t>(depth);
  box.shaded = shaded;
  for (uint8_t edge = 0; edge < 4; ++edge) {
    if (cssStyle.borders[edge].visible()) {
      box.sides[edge] = cssStyle.borders[edge];
    } else {
      box.sides[edge].width = 0;
      box.sides[edge].setStyle(CssBorderStyle::None);
    }
  }
  const BlockStyle& parent = blockStyleStack.back();
  box.left = static_cast<int16_t>(parent.leftInset() + ownStyle.marginLeft);
  box.right = static_cast<int16_t>(viewportWidth - parent.rightInset() - ownStyle.marginRight);
  if (box.right - box.left < 8) return;

  // The border sits between margin and padding, so its width joins the padding; text also
  // keeps a small gap from the frame when the book sets no padding of its own.
  static constexpr int16_t MIN_FRAME_GAP = 4;
  const auto pad = [&box](int16_t& padding, const CssBorderSide& side) {
    if (!side.visible() && !box.shaded) return;
    padding = static_cast<int16_t>(std::max(padding, MIN_FRAME_GAP) + (side.visible() ? side.width : 0));
  };
  pad(ownStyle.paddingTop, box.sides[0]);
  pad(ownStyle.paddingRight, box.sides[1]);
  pad(ownStyle.paddingBottom, box.sides[2]);
  pad(ownStyle.paddingLeft, box.sides[3]);
  box.padTop = ownStyle.paddingTop;
  box.padBottom = ownStyle.paddingBottom;
  boxScopes[boxScopeCount++] = box;
}

void ChapterHtmlSlimParser::closeBoxScope() {
  if (boxScopeCount == 0) return;
  BoxScope box = boxScopes[--boxScopeCount];
  if (box.top < 0 && !box.continued) {
    // An element with no content (a rule drawn with a border) still gets its own height. Its
    // spacing is sitting on the empty text block; spend it here.
    const int height = box.padTop + box.padBottom;
    if (height <= 0) return;
    int above = 0;
    int below = 0;
    if (currentTextBlock && currentTextBlock->isEmpty()) {
      const BlockStyle pending = currentTextBlock->getBlockStyle();
      above = pending.marginTop;
      below = pending.marginBottom;
      currentTextBlock->setBlockStyle(neutralBlockStyle());
    }
    if (!currentPage) {
      currentPage.reset(new (std::nothrow) Page());
      if (!currentPage) return;
      currentPageNextY = 0;
      previousBlockBottomMargin = 0;
    }
    if (!currentPage->elements.empty() && currentPageNextY + above + height > viewportHeight) {
      completeCurrentPage();
      currentPage.reset(new (std::nothrow) Page());
      if (!currentPage) return;
      currentPageNextY = 0;
      previousBlockBottomMargin = 0;
      above = 0;
    }
    const int top = currentPageNextY + above;
    box.top = static_cast<int16_t>(top + box.padTop);
    box.bottom = box.top;
    currentPageNextY = static_cast<int16_t>(top + height + below);
    previousBlockBottomMargin = 0;
  }
  // The frame is content of any box that encloses this one.
  if (box.top >= 0) noteContent(box.top - box.padTop, box.bottom + box.padBottom);
  emitBoxSegment(box, true);
  // Tight line spacing lets the last line's glyphs (and so the frame) reach below the line
  // step: what follows starts below the frame, counting bottom spacing still pending.
  if (box.top >= 0) {
    const int pending =
        currentTextBlock && currentTextBlock->isEmpty()
            ? currentTextBlock->getBlockStyle().paddingBottom + currentTextBlock->getBlockStyle().marginBottom
            : 0;
    const int raise = std::min<int>(viewportHeight, box.bottom + box.padBottom) - (currentPageNextY + pending);
    if (raise > 0) currentPageNextY = static_cast<int16_t>(currentPageNextY + raise);
  }
}

void ChapterHtmlSlimParser::emitBoxSegment(const BoxScope& box, const bool closing) {
  if (box.top < 0 || !currentPage) return;
  const int top = std::max(0, box.top - (box.continued ? 0 : box.padTop));
  const int bottom = std::min<int>(viewportHeight, box.bottom + (closing ? box.padBottom : 0));
  if (bottom <= top) return;
  // A page break slices the box: the edges at the break are left open.
  CssBorderSide open;
  open.width = 0;
  const CssBorderSide sides[4] = {box.continued ? open : box.sides[0], box.sides[1], closing ? box.sides[2] : open,
                                  box.sides[3]};
  auto element =
      makeUniqueNoThrow<PageBorderBox>(static_cast<uint16_t>(box.right - box.left), static_cast<uint16_t>(bottom - top),
                                       sides, box.shaded, box.left, static_cast<int16_t>(top));
  if (!element) {
    LOG_ERR("EHP", "OOM: PageBorderBox");
    return;
  }
  // In front of the content it frames, so the shade is painted first and text lands on it.
  currentPage->elements.insert(currentPage->elements.begin(), std::move(element));
}

// A newline inside a preformatted block: the line so far is laid out as a block of its own,
// without the paragraph spacing a real paragraph end would add.
void ChapterHtmlSlimParser::preLineBreak() {
  if (partWordBufferIndex > 0) flushPartWordBuffer();
  nextWordContinues = false;
  preAtLineStart = true;
  if (!currentTextBlock) return;
  if (currentTextBlock->isEmpty()) {
    // A blank source line. Held back until text follows, so the newline after the opening
    // tag and the ones before the closing tag add no space.
    if (preLinesEmitted && prePendingBlankLines < 3) ++prePendingBlankLines;
    return;
  }
  // Lines after the first keep the block's insets but not its top spacing or indent.
  BlockStyle next = currentTextBlock->getBlockStyle();
  next.marginTop = 0;
  next.paddingTop = 0;
  next.textIndent = 0;
  next.textIndentDefined = true;
  suppressParagraphSpacing = true;
  makePages();
  suppressParagraphSpacing = false;
  recordPendingAnchor();
  currentTextBlock->setBlockStyle(next);
  preLinesEmitted = true;
}

// First glyph (or first kept space) of a preformatted line: spend the blank lines before it.
void ChapterHtmlSlimParser::beginPreLine() {
  if (prePendingBlankLines > 0 && currentTextBlock && currentTextBlock->isEmpty()) {
    BlockStyle style = currentTextBlock->getBlockStyle();
    const int lineHeight = renderer.getLineHeight(fontId, lineCompression);
    style.marginTop = static_cast<int16_t>(style.marginTop + prePendingBlankLines * lineHeight);
    currentTextBlock->setBlockStyle(style);
  }
  prePendingBlankLines = 0;
}

// Indentation at the start of a preformatted line: each space is kept as a no-break space
// token glued to the line's first word (the same token &nbsp; produces).
void ChapterHtmlSlimParser::preLeadingSpace(const int count, const uint32_t visibleOffset) {
  if (!currentTextBlock) return;
  beginPreLine();
  for (int i = 0; i < count; ++i) {
    currentTextBlock->addWord(" ", EpdFontFamily::REGULAR, false, !currentTextBlock->isEmpty(), visibleOffset);
  }
  nextWordContinues = true;
}

#if CROSSPOINT_EPUB_BLOCK_FONT_SIZES
int ChapterHtmlSlimParser::fontLadderIndex(const int id) const {
  if (id == 0) return -1;
  for (int i = 0; i < TextLayoutOptions::FONT_SIZE_STEPS; ++i) {
    if (textLayout.fontSizeLadder[i] == id) return i;
  }
  return -1;
}

int ChapterHtmlSlimParser::blockFontFor(const char* tag, const CssStyle& cssStyle, const int parentFontOverride) const {
  const int base = fontLadderIndex(fontId);
  if (base < 0) return 0;  // no ladder, or the reader font is not on it: nothing to choose from
  const uint8_t* points = textLayout.fontSizeLadderPoints;
  if (points[base] == 0) return 0;
  const int parentIndex = fontLadderIndex(parentFontOverride);
  // Sizes in hundredths of the body size. Once per block element, never per glyph.
  const int parentScale = points[parentIndex >= 0 ? parentIndex : base] * 100 / points[base];
  int scale = parentScale;
  if (cssStyle.defined.fontSize) {
    const CssFontSize& size = cssStyle.fontSize;
    float resolved = static_cast<float>(parentScale);
    switch (size.unit) {
      case CssUnit::Em:
        resolved = parentScale * size.value();
        break;
      case CssUnit::Percent:
        resolved = parentScale * size.value() / 100.0f;
        break;
      case CssUnit::Rem:
        resolved = 100.0f * size.value();
        break;
      // CSS `medium` (16px / 12pt) is the size the reader chose for body text.
      case CssUnit::Points:
        resolved = size.value() * 100.0f / 12.0f;
        break;
      case CssUnit::Pixels:
        resolved = size.value() * 100.0f / 16.0f;
        break;
    }
    scale = static_cast<int>(std::clamp(resolved, 25.0f, 400.0f));
  } else if (tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '3' && tag[2] == '\0') {
    // Browser defaults for h1..h3. h4 is body size; h5 and h6 would be smaller than the
    // text they head, which reads badly on a small page, so they stay at body size too.
    static constexpr int HEADING_SCALE[3] = {200, 150, 117};
    scale = parentScale * HEADING_SCALE[tag[1] - '1'] / 100;
  }

  // Nearest available size; a tie goes to the step closer to the body size.
  const int target = points[base] * scale;  // hundredths of a point
  int best = base;
  int bestError = std::abs(points[base] * 100 - target);
  for (int i = 0; i < TextLayoutOptions::FONT_SIZE_STEPS; ++i) {
    if (textLayout.fontSizeLadder[i] == 0 || points[i] == 0) continue;
    const int error = std::abs(points[i] * 100 - target);
    if (error < bestError || (error == bestError && std::abs(i - base) < std::abs(best - base))) {
      best = i;
      bestError = error;
    }
  }
  return best == base ? 0 : textLayout.fontSizeLadder[best];
}
#endif

int ChapterHtmlSlimParser::lineMetricsFontId(const BlockStyle& blockStyle) const {
#if CROSSPOINT_EPUB_BLOCK_FONT_SIZES
  // Only for a size override: a <pre> block's monospace font keeps the reader font's line
  // metrics, as it always has.
  if (fontLadderIndex(blockStyle.fontOverride) >= 0) return blockStyle.fontOverride;
#else
  (void)blockStyle;
#endif
  return fontId;
}

// Places an image as a block of its own: the paragraph before it is laid out, the image is
// centred in the column and takes the vertical margins of its container.
void ChapterHtmlSlimParser::placeBlockImage(std::unique_ptr<ImageBlock> imageBlock) {
  const int displayWidth = imageBlock->getWidth();
  const int displayHeight = imageBlock->getHeight();

  // Flush any pending text block so it appears before the image
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }
  if (currentTextBlock && !currentTextBlock->isEmpty()) {
    const BlockStyle parentBlockStyle = currentTextBlock->getBlockStyle();
    startNewTextBlock(parentBlockStyle);
  }

  // Apply vertical margins from the container to the image.
  // Top margin lives on the empty text block (deposited via vertical merge
  // in startNewTextBlock). Bottom margin was stripped by withoutBottom() for
  // deferred application at element close, so read it from the stack.
  int16_t imageMarginTop = 0;
  int16_t imageMarginBottom = 0;
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    const auto& bs = currentTextBlock->getBlockStyle();
    imageMarginTop = bs.topInset();
    if (blockStyleStack.size() > 1) {
      imageMarginBottom = blockStyleStack.back().bottomInset();
    }
  }

  // Create page for image - only break if image won't fit remaining space
  if (currentPage && !currentPage->elements.empty() &&
      (currentPageNextY + imageMarginTop + displayHeight + imageMarginBottom > viewportHeight)) {
    completeCurrentPage();
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      LOG_ERR("EHP", "Failed to create new page");
      return;
    }
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  } else if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      LOG_ERR("EHP", "Failed to create initial page");
      return;
    }
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  }

  // Apply top margin from container block
  currentPageNextY += imageMarginTop;

  // Add the image to the page
  int xPos = (viewportWidth - displayWidth) / 2;
  auto pageImage = makeUniqueNoThrow<PageImage>(std::move(imageBlock), xPos, currentPageNextY);
  if (!pageImage) {
    LOG_ERR("EHP", "Failed to create PageImage");
    return;
  }
  currentPage->elements.push_back(std::move(pageImage));
  setCurrentPageVisibleOffset(visibleTextOffset);
  noteContent(currentPageNextY, currentPageNextY + displayHeight);
  currentPageNextY += displayHeight + imageMarginBottom;
  previousBlockBottomMargin = 0;

  // The image consumed the empty block's accumulated vertical spacing.
  // Reset the block so the Vertical merge in startNewTextBlock doesn't
  // re-apply the same margins to the next text paragraph.
  if (currentTextBlock && currentTextBlock->isEmpty()) {
    BlockStyle resetStyle;
    resetStyle.alignment = (paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                               ? CssTextAlign::Justify
                               : static_cast<CssTextAlign>(paragraphAlignment);
    currentTextBlock->setBlockStyle(resetStyle);
  }
}

// Adds an image to the open paragraph as an inline token. False when no more can wait on the
// paragraph's unfinished line; the caller then places the image as a block.
bool ChapterHtmlSlimParser::addInlineImage(std::unique_ptr<ImageBlock> imageBlock, const bool attachToPrevious) {
  if (!currentTextBlock || !imageBlock) return false;
  if (pendingInlineImages.size() >= MAX_PENDING_INLINE_IMAGES) {
    // Lay out every finished line; their images move onto pages and leave the list.
    makePages(/*includeLastLine=*/false);
    if (pendingInlineImages.size() >= MAX_PENDING_INLINE_IMAGES) return false;
  }
  const uint16_t id = nextInlineImageId++;
  const auto width = static_cast<uint16_t>(imageBlock->getWidth());
  const auto height = static_cast<uint16_t>(imageBlock->getHeight());
  if (pendingInlineImages.empty()) pendingInlineImages.reserve(4);
  pendingInlineImages.push_back({id, std::move(imageBlock)});
  currentTextBlock->addInlineImage(id, width, height, attachToPrevious, visibleTextOffset);
  return true;
}

// A block boundary arrived with no text after the image: it stands alone, so it is the block
// image it would have been before inline images existed, placed with the parser in the same
// state (nothing but whitespace and inline tags has been seen since it was parsed).
void ChapterHtmlSlimParser::resolveLeadingImageAsBlock() {
  if (!leadingImage.block) return;
  auto imageBlock = std::move(leadingImage.block);
  // Whitespace since the image has already cleared the flag; otherwise restore what it was.
  if (nextWordContinues) nextWordContinues = leadingImage.savedNextWordContinues;
  placeBlockImage(std::move(imageBlock));
}

// The first word of the paragraph arrived: the image flows in front of it.
void ChapterHtmlSlimParser::resolveLeadingImageAsInline() {
  if (!leadingImage.block) return;
  auto imageBlock = std::move(leadingImage.block);
  if (!addInlineImage(std::move(imageBlock), /*attachToPrevious=*/false)) {
    LOG_ERR("EHP", "Leading inline image dropped: no text block");
  }
}

// start a new text block if needed
void ChapterHtmlSlimParser::startNewTextBlock(const BlockStyle& blockStyle) {
  resolveLeadingImageAsBlock();  // safety net; block boundaries normally resolve it first
  paragraphClosed = false;
  nextWordContinues = false;  // New block = new paragraph, no continuation
  if (currentTextBlock) {
    // already have a text block running and it is empty - just reuse it
    if (currentTextBlock->isEmpty()) {
      // The stack accumulates horizontal margins and text properties from ancestors.
      // Vertical margins are per-element and not inherited through the stack, but
      // container elements deposit their vertical margins on the empty block when they
      // open. Merge those into the new style so the first child in a container inherits
      // the container's vertical spacing.
      const auto style = currentTextBlock->getBlockStyle();
      currentTextBlock->setBlockStyle(style.getCombinedBlockStyle(blockStyle, BlockStyle::CombineAxis::Vertical));

      recordPendingAnchor();
      return;
    }

    makePages();
  }
  // Record deferred anchor after previous block is flushed
  recordPendingAnchor();
  // nothrow: one of these per paragraph, and a throwing new aborts under
  // -fno-exceptions. A null block is tolerated by the emit paths below.
  currentTextBlock.reset(new (std::nothrow)
                             ParsedText(extraParagraphSpacing, hyphenationEnabled, blockStyle, bionicReadingEnabled));
  if (!currentTextBlock) {
    LOG_ERR("EHP", "Out of memory allocating text block");
  }
  wordsExtractedInBlock = 0;
}

void ChapterHtmlSlimParser::emitHorizontalRule(const BlockStyle& blockStyle) {
  if (partWordBufferIndex > 0) {
    flushPartWordBuffer();
  }

  if (currentTextBlock) {
    const BlockStyle parentBlockStyle = currentTextBlock->getBlockStyle();
    startNewTextBlock(parentBlockStyle);
  }

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      LOG_ERR("EHP", "Failed to create page for horizontal rule");
      return;
    }
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  }

  const int16_t lineHeight = static_cast<int16_t>(renderer.getLineHeight(fontId, lineCompression));
  const int16_t defaultVerticalSpacing = static_cast<int16_t>(lineHeight / 2);
  const int16_t topSpacing =
      static_cast<int16_t>((blockStyle.marginTop > 0 ? blockStyle.marginTop : defaultVerticalSpacing) +
                           (blockStyle.paddingTop > 0 ? blockStyle.paddingTop : 0));
  const int16_t bottomSpacing =
      static_cast<int16_t>((blockStyle.marginBottom > 0 ? blockStyle.marginBottom : defaultVerticalSpacing) +
                           (blockStyle.paddingBottom > 0 ? blockStyle.paddingBottom : 0));
  constexpr uint8_t ruleThickness = 2;
  const int16_t availableWidth =
      std::max<int16_t>(1, static_cast<int16_t>(viewportWidth - blockStyle.totalHorizontalInset()));
  const int16_t width = std::max<int16_t>(1, static_cast<int16_t>(availableWidth / 4));
  const int16_t xPos = static_cast<int16_t>(blockStyle.leftInset() + ((availableWidth - width) / 2));
  const int16_t totalHeight = static_cast<int16_t>(topSpacing + ruleThickness + bottomSpacing);

  if (!currentPage->elements.empty() && currentPageNextY + totalHeight > viewportHeight) {
    completeCurrentPage();
    currentPage.reset(new (std::nothrow) Page());
    if (!currentPage) {
      LOG_ERR("EHP", "Failed to create page after horizontal-rule page break");
      return;
    }
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  }

  currentPageNextY += topSpacing;

  auto pageRule = std::unique_ptr<PageHorizontalRule>(
      new (std::nothrow) PageHorizontalRule(width, ruleThickness, xPos, currentPageNextY));
  if (!pageRule) {
    LOG_ERR("EHP", "Failed to create PageHorizontalRule");
    return;
  }
  currentPage->elements.push_back(std::move(pageRule));
  setCurrentPageVisibleOffset(visibleTextOffset);
  noteContent(currentPageNextY, currentPageNextY + ruleThickness);
  currentPageNextY = static_cast<int16_t>(currentPageNextY + ruleThickness + bottomSpacing);
  previousBlockBottomMargin = 0;

  recordPendingAnchor();
}

namespace {
// Keeps ChapterHtmlSlimParser::ancestorStack in step with the element tree without touching
// startElement's many early returns: on the way out of startElement, an element that opened a
// depth level is pushed (after its own style was resolved against its ancestors); on the way
// out of endElement, everything at or below the closed depth is popped.
struct AncestorPush {
  CssAncestorStack* stack;
  const int& depth;
  const int depthBefore;
  const XML_Char* name;
  const XML_Char** atts;
  ~AncestorPush() {
    if (!stack || depth <= depthBefore) return;
    std::string_view classes;
    std::string_view id;
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcmp(atts[i], "class") == 0) classes = atts[i + 1];
      if (strcmp(atts[i], "id") == 0) id = atts[i + 1];
    }
    stack->push(depthBefore, name, classes, id);
  }
};
struct AncestorPop {
  CssAncestorStack* stack;
  const int& depth;
  ~AncestorPop() {
    if (stack) stack->popTo(depth);
  }
};
}  // namespace

void XMLCALL ChapterHtmlSlimParser::startElement(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  const AncestorPush ancestorPush{self->tracksAncestors() ? &self->ancestorStack : nullptr, self->depth, self->depth,
                                  name, atts};
  // Visible-text bookkeeping runs before every early return, so skipped content (display:none,
  // nested tables, page-break markers) still counts exactly as upstream counts it.
  if (strcasecmp(name, "body") == 0) {
    // Case-insensitive to match ProgressMapper's paragraph streamer: a mismatch would leave
    // every page at offset 0 while the sync resolver counts a non-zero offset.
    self->insideBody = true;
  }
  if (self->insideBody && (self->nonVisibleTextDepth > 0 || VisibleTextUtils::isNonVisibleElement(name))) {
    self->nonVisibleTextDepth++;
  }

  // Track the first non-div text element after <body>.
  // <div> wrappers (e.g. class="MAIN_PAGE") are treated as transparent — we step inside them
  // to find the first real text element (p, h1-h6, etc.), which often holds TOC/nav links.
  if (strcmp(name, "body") == 0) {
    self->bodyChildDepth = self->depth + 1;
  } else if (self->bodyChildDepth >= 0 && !self->inFirstBodyElement && self->depth == self->bodyChildDepth) {
    if (strcmp(name, "div") == 0) {
      self->bodyChildDepth = self->depth + 1;  // step inside the div wrapper
    } else {
      self->inFirstBodyElement = true;
    }
  }

  // Middle of skip
  if (self->skipUntilDepth < self->depth) {
    self->depth += 1;
    return;
  }

  // An image waiting to learn whether it is inline (see LeadingImage) stays undecided across
  // inline wrappers only. Any block, table part, rule or further image means no text followed
  // it. Ahead of the paragraph counters, so a page it completes is stamped as it used to be.
  if (self->leadingImage.block && (isHeaderOrBlock(name) || isTableStructuralTag(name) || strcmp(name, "hr") == 0 ||
                                   matches(name, IMAGE_TAGS, NUM_IMAGE_TAGS))) {
    self->resolveLeadingImageAsBlock();
  }

  if (strcmp(name, "p") == 0) {
    self->xpathParagraphIndex++;
  }
  if (strcmp(name, "li") == 0) {
    self->xpathListItemIndex++;
  }

  // Extract class, style, and id attributes
  std::string classAttr;
  std::string styleAttr;
  std::string dirAttr;
  std::string_view idAttr;  // into atts, valid for this call
  if (atts != nullptr) {
    for (int i = 0; atts[i]; i += 2) {
      if (strcmp(atts[i], "class") == 0) {
        classAttr = atts[i + 1];
      } else if (strcmp(atts[i], "style") == 0) {
        styleAttr = atts[i + 1];
      } else if (strcmp(atts[i], "id") == 0) {
        // Defer both anchor recording and TOC page breaks until startNewTextBlock,
        // after the previous block is flushed to pages via makePages().
        //
        // Skip IDs on non-navigable inline elements (e.g. <span>): these are never
        // link targets in epub content, but reading-system converters can inject tens
        // of thousands of them per chapter, exhausting the heap. TOC anchors are
        // always recorded regardless of element type, since they drive page breaks.
        const char* idValue = atts[i + 1];
        idAttr = idValue;
        const bool isTocAnchor =
            std::find(self->tocAnchors.begin(), self->tocAnchors.end(), idValue) != self->tocAnchors.end();
        if (isTocAnchor || (!isNonNavigableInlineElement(name) && self->anchorCount_ < MAX_ANCHORS_PER_CHAPTER)) {
          self->pendingAnchorId = idValue;
        }
      } else if (strcmp(atts[i], "dir") == 0) {
        dirAttr = atts[i + 1];
      }
    }

    // Publisher page-break markers (<span epub:type="pagebreak" id="page_12"/>),
    // the targets of the book's page list. Recorded only when the book has one
    // (recordPageBreakAnchors), under the same per-chapter cap as every other
    // anchor. Unlike a block's id this is recorded at once, against the page
    // being filled: a marker sits mid-paragraph, and deferring it to the next
    // block would both land a page late and lose it to that block's own id.
    if (self->recordPageBreakAnchors && self->anchorCount_ < MAX_ANCHORS_PER_CHAPTER) {
      const char* idValue = nullptr;
      bool isPageBreak = false;
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "id") == 0) {
          idValue = atts[i + 1];
        } else if (strcmp(atts[i], "epub:type") == 0) {
          isPageBreak = isPageBreak || strstr(atts[i + 1], "pagebreak") != nullptr;
        } else if (strcmp(atts[i], "role") == 0) {
          isPageBreak = isPageBreak || strcmp(atts[i + 1], "doc-pagebreak") == 0;
        }
      }
      // EPUB 2 books (NCX pageList) have no epub:type to go by; their targets
      // are bare <a>/<span> ids named for the page.
      isPageBreak = isPageBreak || (idValue && looksLikePageBreakId(idValue));
      if (isPageBreak && idValue && idValue[0] != '\0') {
        if (self->pendingAnchorId == idValue) self->pendingAnchorId.clear();
        self->recordAnchor(idValue, strlen(idValue), static_cast<uint16_t>(self->completedPageCount));
      }
    }
  }

  auto centeredBlockStyle = BlockStyle();
  centeredBlockStyle.textAlignDefined = true;
  centeredBlockStyle.alignment = CssTextAlign::Center;

  // Compute CSS style for this element early so display:none can short-circuit
  // before tag-specific branches emit any content or metadata.
  CssStyle cssStyle;
  if (strcmp(name, "fieldset") == 0) {
    // Reader default below the publisher's CSS: a crisp 1px outline (not a browser's
    // groove) with padding, drawn by the bounded box renderer that continues across pages.
    // Applies with embedded styles off too, like a browser's user-agent sheet.
    for (auto& side : cssStyle.borders) {
      side.width = 1;
      side.setStyle(CssBorderStyle::Solid);
    }
    cssStyle.defined.borderStyle = cssStyle.defined.borderWidth = 0x0F;
    cssStyle.marginLeft = cssStyle.marginRight = CssLength(2);
    cssStyle.defined.marginLeft = cssStyle.defined.marginRight = 1;
    cssStyle.paddingTop = CssLength(0.35f, CssUnit::Em);
    cssStyle.paddingBottom = CssLength(0.625f, CssUnit::Em);
    cssStyle.paddingLeft = cssStyle.paddingRight = CssLength(0.75f, CssUnit::Em);
    cssStyle.defined.paddingTop = cssStyle.defined.paddingBottom = 1;
    cssStyle.defined.paddingLeft = cssStyle.defined.paddingRight = 1;
  }
  if (self->cssParser) {
    cssStyle.applyOver(self->cssParser->resolveStyle(name, classAttr, idAttr,
                                                     self->tracksAncestors() ? &self->ancestorStack : nullptr));
    if (!styleAttr.empty()) {
      CssStyle inlineStyle = CssParser::parseInlineStyle(styleAttr);
      cssStyle.applyOver(inlineStyle);
    }
  }

  // HTML dir attribute overrides CSS direction (case-insensitive per HTML spec)
  if (!dirAttr.empty()) {
    if (strcasecmp(dirAttr.c_str(), "rtl") == 0) {
      cssStyle.direction = CssTextDirection::Rtl;
      cssStyle.defined.direction = 1;
    } else if (strcasecmp(dirAttr.c_str(), "ltr") == 0) {
      cssStyle.direction = CssTextDirection::Ltr;
      cssStyle.defined.direction = 1;
    }
  }
  // Direction is inherited. If this element does not define one, carry the active inherited direction.
  if (!cssStyle.hasDirection() && self->effectiveDirectionDefined) {
    cssStyle.direction = self->effectiveDirection;
    cssStyle.defined.direction = 1;
  }

  // Resolve explicit inheritance after the cascade, before this element changes the
  // active style: `inherit` takes the parent's current emphasis instead of resetting it.
  switch (cssStyle.fontWeight) {
    case CssFontWeight::Normal:
    case CssFontWeight::Bold:
      break;
    case CssFontWeight::Inherit:
      cssStyle.fontWeight =
          (self->effectiveBold || self->boldUntilDepth < self->depth) ? CssFontWeight::Bold : CssFontWeight::Normal;
      break;
  }
  switch (cssStyle.fontStyle) {
    case CssFontStyle::Normal:
    case CssFontStyle::Italic:
      break;
    case CssFontStyle::Inherit:
      cssStyle.fontStyle =
          (self->effectiveItalic || self->italicUntilDepth < self->depth) ? CssFontStyle::Italic : CssFontStyle::Normal;
      break;
  }

  // Skip elements with display:none before all fast paths (tables, links, etc.).
  if (cssStyle.hasDisplay() && cssStyle.display == CssDisplay::None) {
    self->skipUntilDepth = self->depth;
    self->depth += 1;
    return;
  }

  // Streaming table grid: buffer one row, lay it out at </tr> into a PageTableFragment.
  if (strcmp(name, "table") == 0) {
    if (self->currentTable) {
      // Nested: the outer grid can't represent it; its text is dropped (characterData), as before.
      // Like the old flattening, a nested <table> does not touch depth (see its endElement).
      if (self->partWordBufferIndex > 0) self->flushPartWordBuffer();
      // A nested table sits in an open cell; degradeRow() alone would destroy that cell.
      if (self->currentTableCell) self->degradeRowAtOpenCell("nested table");
      self->degradeTable("nested table");
      self->currentTable->depth += 1;
      return;
    }
    if (self->partWordBufferIndex > 0) self->flushPartWordBuffer();
    if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) self->makePages();
    self->recordPendingAnchor();  // id before/on <table>: lands on the page the grid starts on
    self->currentTable.reset(new (std::nothrow) BufferedTable());
    if (!self->currentTable) {
      LOG_ERR("EHP", "OOM: table state; cells flow as text");
      self->depth += 1;
      return;
    }
    auto& t = *self->currentTable;
    t.depth = 1;
    if (atts != nullptr) {
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "border") == 0 && strcmp(atts[i + 1], "0") == 0) t.hasBorder = false;
      }
    }
    // The table's own CSS box plus ancestor horizontal insets.
    const float tableEm = static_cast<float>(self->renderer.getFontAscenderSize(self->fontId));
    const BlockStyle tableBs = self->blockStyleStack.back().getCombinedBlockStyle(
        BlockStyle::fromCssStyle(cssStyle, tableEm, static_cast<CssTextAlign>(self->paragraphAlignment),
                                 self->viewportWidth, self->viewportHeight),
        BlockStyle::CombineAxis::Horizontal);
    const int16_t inset = tableBs.totalHorizontalInset();
    t.contentWidth = (inset > 0 && inset < self->viewportWidth) ? static_cast<uint16_t>(self->viewportWidth - inset)
                                                                : self->viewportWidth;
    t.packer.totalWidth = t.contentWidth;
    t.packer.xInset = (t.contentWidth < self->viewportWidth) ? tableBs.leftInset() : 0;
    t.packer.hasBorder = t.hasBorder;
    t.pendingRow.cells.reserve(MAX_TABLE_COLS + 1);  // once per table; the overflow check allows 9
    self->depth += 1;
    return;
  }

  if (self->currentTable && self->currentTable->depth == 1 && strcmp(name, "tr") == 0) {
    auto& t = *self->currentTable;
    t.pendingRow.cells.clear();
    t.pendingRow.effectiveCols = 0;
    t.pendingRow.isHeaderRow = false;
    t.pendingRowBytes = 0;
    t.rowDegraded = false;  // a bad row costs one row, not the table
    t.rowOverflowed = false;
    self->depth += 1;
    return;
  }

  if (self->currentTable && self->currentTable->depth == 1 && (strcmp(name, "td") == 0 || strcmp(name, "th") == 0)) {
    if (self->partWordBufferIndex > 0) self->flushPartWordBuffer();
    auto& t = *self->currentTable;
    if (!t.degraded && !t.rowDegraded) {
      if (t.pendingRowBytes >= MAX_TABLE_ROW_BUFFER_BYTES) {
        self->degradeRow("row size budget");
      } else if (t.rowOverflowed) {
        self->degradeRow("column overflow");  // deferred from the previous (open) cell
      }
    }
    const bool isHeader = strcmp(name, "th") == 0;
    uint8_t colSpan = 1;
    if (atts != nullptr) {
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "colspan") == 0) {
          char* end;
          const long v = std::strtol(atts[i + 1], &end, 10);
          if (end != atts[i + 1] && v >= 1 && v <= MAX_TABLE_COLS) colSpan = static_cast<uint8_t>(v);
        } else if (strcmp(atts[i], "rowspan") == 0) {
          char* end;
          const long v = std::strtol(atts[i + 1], &end, 10);
          if (end != atts[i + 1] && v != 1) self->degradeTable("rowspan");  // would mis-render every row it covers
        }
      }
    }
    BufferedTableRow& row = t.pendingRow;
    row.cells.emplace_back();
    row.cells.back().isHeader = isHeader;
    row.cells.back().colSpan = colSpan;
    row.cells.back().text = self->newCellText();  // null on OOM: words fall back to currentTextBlock
    t.pendingRowBytes += TABLE_BUFFER_BYTES_PER_CELL;
    row.effectiveCols = static_cast<uint8_t>(row.effectiveCols + colSpan);
    if (row.cells.size() > MAX_TABLE_COLS || row.effectiveCols > MAX_TABLE_COLS) t.rowOverflowed = true;
    self->currentTableCell = &row.cells.back();
    if (isHeader) self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    self->depth += 1;
    return;
  }

  if (self->currentTable && self->currentTable->depth == 1 && strcmp(name, "hr") == 0) {
    self->depth += 1;
    return;
  }

  if (matches(name, IMAGE_TAGS, NUM_IMAGE_TAGS)) {
    std::string src;
    std::string alt;
    if (atts != nullptr) {
      for (int i = 0; atts[i]; i += 2) {
        if (strcmp(atts[i], "src") == 0) {
          src = atts[i + 1];
        } else if (strcmp(atts[i], "alt") == 0) {
          alt = atts[i + 1];
        }
      }

      // imageRendering: 0=display, 1=placeholder (alt text only), 2=suppress entirely
      if (self->imageRendering == 2) {
        self->skipUntilDepth = self->depth;
        self->depth += 1;
        return;
      }

      // Skip image if CSS display:none
      if (self->cssParser) {
        CssStyle imgDisplayStyle = self->cssParser->resolveStyle("img", classAttr);
        if (!styleAttr.empty()) {
          imgDisplayStyle.applyOver(CssParser::parseInlineStyle(styleAttr));
        }
        if (imgDisplayStyle.hasDisplay() && imgDisplayStyle.display == CssDisplay::None) {
          self->skipUntilDepth = self->depth;
          self->depth += 1;
          return;
        }
      }

      // Grid cells cannot carry images yet. Give up the grid for this ROW with the cell open, so
      // the words before the image, the image itself (placed by the normal path below) and the
      // words after it stay in document order.
      if (self->currentTableCell && self->currentTable && !self->currentTable->degraded &&
          !self->currentTable->rowDegraded && !src.empty() && self->imageRendering != 1) {
        if (self->partWordBufferIndex > 0) self->flushPartWordBuffer();
        self->degradeRowAtOpenCell("image in cell");
      }

      if (!src.empty() && self->imageRendering != 1) {
        LOG_DBG("EHP", "Found image: src=%s", src.c_str());

        {
          // Resolve the image path relative to the HTML file
          std::string resolvedPath = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(self->contentBase + src));

          if (ImageDecoderFactory::isFormatSupported(resolvedPath)) {
            // Create a unique filename for the cached image
            std::string ext;
            size_t extPos = resolvedPath.rfind('.');
            if (extPos != std::string::npos) {
              ext = resolvedPath.substr(extPos);
            }
            // Keyed on the archive entry, not parse order: the name is stable across layout
            // changes, rebuilds and spines, so each image is extracted once per book instead of
            // on every section build.
            char hashHex[17];
            snprintf(hashHex, sizeof(hashHex), "%016llx",
                     static_cast<unsigned long long>(ZipFile::fnvHash64(resolvedPath.c_str(), resolvedPath.size())));
            std::string cachedImagePath = self->imageBasePath + hashHex + ext;

            bool extractSuccess = Storage.exists(cachedImagePath.c_str());
            if (!extractSuccess) {
              // Extract to .part and rename, so an interrupted extract never leaves a
              // truncated file that a later build would trust.
              const std::string partPath = cachedImagePath + ".part";
              FsFile cachedImageFile;
              if (Storage.openFileForWrite("EHP", partPath, cachedImageFile)) {
                extractSuccess = self->epub->readItemContentsToStream(resolvedPath, cachedImageFile, 4096);
                cachedImageFile.flush();
                cachedImageFile.close();
                if (extractSuccess) extractSuccess = Storage.rename(partPath.c_str(), cachedImagePath.c_str());
                if (!extractSuccess) Storage.remove(partPath.c_str());
              }
            }

            if (extractSuccess) {
              // Read the dimensions straight out of the file header rather than
              // asking a decoder to open it. A decoder open is a much stricter
              // gate than layout needs: PNGdec rejects interlaced and 16-bit
              // PNGs outright, and a failure here used to delete the image and
              // drop it from the layout permanently (the drop is baked into the
              // section cache, so it never retried). Header probing keeps the
              // image in the flow with the right box reserved; if the decoder
              // still can't handle it at render time, that degrades to an empty
              // box on the page instead of silently vanishing.
              ImageDimensions dims = {0, 0};
              ImageDimsProbe headerProbe;
              {
                HalFile probeFile;
                if (Storage.openFileForRead("EHP", cachedImagePath, probeFile)) {
                  uint8_t probeBuf[256];
                  int readBytes;
                  while ((readBytes = probeFile.read(probeBuf, sizeof(probeBuf))) > 0) {
                    // A short write means the probe has finished (found or failed).
                    if (headerProbe.write(probeBuf, readBytes) != static_cast<size_t>(readBytes)) break;
                  }
                  probeFile.close();
                }
              }
              bool gotDimensions = headerProbe.getDimensions(dims);

              if (!gotDimensions) {
                // Unrecognised header (rare) - fall back to the decoder. Retried
                // to absorb SD-card sync latency on slow cards, which otherwise
                // produced the same permanent silent drop. This retry is the only
                // wait now: the blanket delay(50) after every extraction is gone.
                ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(cachedImagePath);
                for (int attempt = 0; attempt < 3 && !gotDimensions; attempt++) {
                  if (attempt > 0) {
                    delay(50);  // Give a slow SD card time to finish syncing before retrying
                  }
                  gotDimensions = decoder && decoder->getDimensions(cachedImagePath, dims);
                }
              }

              if (gotDimensions) {
                LOG_DBG("EHP", "Image dimensions: %dx%d", dims.width, dims.height);

                int displayWidth = 0;
                int displayHeight = 0;
                const float emSize = static_cast<float>(self->renderer.getFontAscenderSize(self->fontId));
                CssStyle imgStyle = self->cssParser ? self->cssParser->resolveStyle("img", classAttr) : CssStyle{};
                // Merge inline style (e.g. style="height: 2em") so it overrides stylesheet rules
                if (!styleAttr.empty()) {
                  imgStyle.applyOver(CssParser::parseInlineStyle(styleAttr));
                }
                const bool hasCssHeight = imgStyle.hasImageHeight();
                const bool hasCssWidth = imgStyle.hasImageWidth();

                // Compute effective container width for percentage-based image sizes.
                // If the image is inside a block with horizontal margins/padding (e.g.
                // <div style="margin: 1em 40%">), percentage widths like width:100%
                // should resolve against the container width, not the full viewport.
                int containerWidth = self->viewportWidth;
                if (self->currentTextBlock) {
                  const int inset = self->currentTextBlock->getBlockStyle().totalHorizontalInset();
                  if (inset > 0 && inset < self->viewportWidth) {
                    containerWidth = self->viewportWidth - inset;
                  }
                }
                // One line with every input to the sizing decision below, so a serial
                // capture shows at a glance whether an odd-looking image came from CSS or
                // from the scale-to-fit branch.
                LOG_DBG("EHP",
                        "Image sizing: %s intrinsic %dx%d container %d viewport %d em %.1f class='%s' "
                        "cssW=%d(%.2f/u%d) cssH=%d(%.2f/u%d)",
                        cachedImagePath.c_str(), dims.width, dims.height, containerWidth, self->viewportHeight,
                        static_cast<double>(emSize), classAttr.c_str(), hasCssWidth ? 1 : 0,
                        static_cast<double>(imgStyle.imageWidth.value), static_cast<int>(imgStyle.imageWidth.unit),
                        hasCssHeight ? 1 : 0, static_cast<double>(imgStyle.imageHeight.value),
                        static_cast<int>(imgStyle.imageHeight.unit));

                if (hasCssHeight && hasCssWidth && dims.width > 0 && dims.height > 0) {
                  // Both CSS height and width set: resolve both, then clamp to viewport preserving requested ratio
                  displayHeight = static_cast<int>(
                      imgStyle.imageHeight.toPixels(emSize, static_cast<float>(self->viewportHeight)) + 0.5f);
                  displayWidth =
                      static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
                  if (displayHeight < 1) displayHeight = 1;
                  if (displayWidth < 1) displayWidth = 1;
                  if (displayWidth > containerWidth || displayHeight > self->viewportHeight) {
                    float scaleX =
                        (displayWidth > containerWidth) ? static_cast<float>(containerWidth) / displayWidth : 1.0f;
                    float scaleY = (displayHeight > self->viewportHeight)
                                       ? static_cast<float>(self->viewportHeight) / displayHeight
                                       : 1.0f;
                    float scale = (scaleX < scaleY) ? scaleX : scaleY;
                    displayWidth = static_cast<int>(displayWidth * scale + 0.5f);
                    displayHeight = static_cast<int>(displayHeight * scale + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                    if (displayHeight < 1) displayHeight = 1;
                  }
                  LOG_DBG("EHP", "Display size from CSS height+width: %dx%d", displayWidth, displayHeight);
                } else if (hasCssHeight && !hasCssWidth && dims.width > 0 && dims.height > 0) {
                  // Use CSS height (resolve % against viewport height) and derive width from aspect ratio
                  displayHeight = static_cast<int>(
                      imgStyle.imageHeight.toPixels(emSize, static_cast<float>(self->viewportHeight)) + 0.5f);
                  if (displayHeight < 1) displayHeight = 1;
                  displayWidth =
                      static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                  if (displayHeight > self->viewportHeight) {
                    displayHeight = self->viewportHeight;
                    // Rescale width to preserve aspect ratio when height is clamped
                    displayWidth =
                        static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                  }
                  if (displayWidth > containerWidth) {
                    displayWidth = containerWidth;
                    // Rescale height to preserve aspect ratio when width is clamped
                    displayHeight =
                        static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
                    if (displayHeight < 1) displayHeight = 1;
                  }
                  if (displayWidth < 1) displayWidth = 1;
                  LOG_DBG("EHP", "Display size from CSS height: %dx%d", displayWidth, displayHeight);
                } else if (hasCssWidth && !hasCssHeight && dims.width > 0 && dims.height > 0) {
                  // Use CSS width (resolve % against container width) and derive height from aspect ratio
                  displayWidth =
                      static_cast<int>(imgStyle.imageWidth.toPixels(emSize, static_cast<float>(containerWidth)) + 0.5f);
                  if (displayWidth > containerWidth) displayWidth = containerWidth;
                  if (displayWidth < 1) displayWidth = 1;
                  displayHeight =
                      static_cast<int>(displayWidth * (static_cast<float>(dims.height) / dims.width) + 0.5f);
                  if (displayHeight > self->viewportHeight) {
                    displayHeight = self->viewportHeight;
                    // Rescale width to preserve aspect ratio when height is clamped
                    displayWidth =
                        static_cast<int>(displayHeight * (static_cast<float>(dims.width) / dims.height) + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                  }
                  if (displayHeight < 1) displayHeight = 1;
                  LOG_DBG("EHP", "Display size from CSS width: %dx%d", displayWidth, displayHeight);
                } else {
                  // Scale to fit container while maintaining aspect ratio
                  int maxWidth = containerWidth;
                  int maxHeight = self->viewportHeight;
                  float scaleX = (dims.width > maxWidth) ? (float)maxWidth / dims.width : 1.0f;
                  float scaleY = (dims.height > maxHeight) ? (float)maxHeight / dims.height : 1.0f;
                  float scale = (scaleX < scaleY) ? scaleX : scaleY;
                  if (scale > 1.0f) scale = 1.0f;

                  displayWidth = (int)(dims.width * scale);
                  displayHeight = (int)(dims.height * scale);
                  LOG_DBG("EHP", "Display size: %dx%d (scale %.2f)", displayWidth, displayHeight, scale);
                }

                // Never enlarge an image beyond its own pixels. A CSS size is usually a
                // percentage of a wrapper box we don't model (Unsouled nests its 69x80
                // scene-break ornament in <div width:11.2em><div width:10.8%>, so the
                // image's own `width: 100%` means ~27px, not the full column), and an
                // upscale adds no detail while its interpolation is plainly visible on
                // e-ink. Scaling down to fit is unchanged; the requested aspect ratio is
                // preserved rather than snapping back to the intrinsic one.
                if (dims.width > 0 && dims.height > 0) {
                  const float capX = (displayWidth > dims.width) ? static_cast<float>(dims.width) / displayWidth : 1.0f;
                  const float capY =
                      (displayHeight > dims.height) ? static_cast<float>(dims.height) / displayHeight : 1.0f;
                  const float cap = (capX < capY) ? capX : capY;
                  if (cap < 1.0f) {
                    LOG_DBG("EHP", "Capping %dx%d to intrinsic %dx%d", displayWidth, displayHeight, dims.width,
                            dims.height);
                    displayWidth = static_cast<int>(displayWidth * cap + 0.5f);
                    displayHeight = static_cast<int>(displayHeight * cap + 0.5f);
                    if (displayWidth < 1) displayWidth = 1;
                    if (displayHeight < 1) displayHeight = 1;
                  }
                }

                auto imageBlock = makeUniqueNoThrow<ImageBlock>(cachedImagePath, displayWidth, displayHeight);
                if (!imageBlock) {
                  LOG_ERR("EHP", "Failed to create ImageBlock");
                  return;
                }

                // Inline or block? Inline needs an image small enough to sit in a line (at most
                // two line heights tall, or told to by CSS display:inline, and narrower than
                // the column) inside a paragraph that is still open. CSS display:block always
                // wins. Table cells never take inline images: the grid has no image support
                // and has already given this row up (see "image in cell" above).
                const bool cssInline = imgStyle.hasDisplay() && imgStyle.display == CssDisplay::Inline;
                const bool cssBlock = imgStyle.hasDisplay() && imgStyle.display == CssDisplay::Block;
                const int textLineHeight = self->renderer.getLineHeight(self->fontId, self->lineCompression);
                const bool inlineSized = displayWidth > 0 && displayHeight > 0 && displayWidth < containerWidth &&
                                         (cssInline || displayHeight <= textLineHeight * 2);
                if (inlineSized && !cssBlock && self->currentTextBlock && !self->currentTable &&
                    !self->paragraphClosed) {
                  if (self->partWordBufferIndex > 0 || !self->currentTextBlock->isEmpty()) {
                    // Text already on the paragraph: the image joins the line.
                    const bool attachToPrevious = self->partWordBufferIndex > 0 || self->nextWordContinues;
                    if (self->partWordBufferIndex > 0) self->flushPartWordBuffer();
                    if (self->addInlineImage(std::move(imageBlock), attachToPrevious)) {
                      self->nextWordContinues = true;  // until whitespace says otherwise
                      self->depth += 1;
                      return;
                    }
                    // Too many images waiting on one line: this one is placed as a block.
                  } else {
                    // Opens its paragraph: wait for what follows (see LeadingImage).
                    self->leadingImage.block = std::move(imageBlock);
                    self->leadingImage.savedNextWordContinues = self->nextWordContinues;
                    self->nextWordContinues = true;
                    self->depth += 1;
                    return;
                  }
                }

                self->placeBlockImage(std::move(imageBlock));
                self->depth += 1;
                return;
              } else {
                LOG_ERR("EHP", "Failed to get image dimensions");
                Storage.remove(cachedImagePath.c_str());
              }
            } else {
              LOG_ERR("EHP", "Failed to extract image");
            }
          }  // isFormatSupported
        }
      }

      // Fallback to alt text if image processing fails
      if (!alt.empty()) {
        alt = "[Image: " + alt + "]";
        self->startNewTextBlock(self->blockStyleStack.back()
                                    .getCombinedBlockStyle(centeredBlockStyle, BlockStyle::CombineAxis::Horizontal)
                                    .withoutBottom());
        self->italicUntilDepth = std::min(self->italicUntilDepth, self->depth);
        self->depth += 1;
        self->syntheticCharacterData = true;
        self->characterData(userData, alt.c_str(), alt.length());
        self->syntheticCharacterData = false;
        // Skip any child content (skip until parent as we pre-advanced depth above)
        self->skipUntilDepth = self->depth - 1;
        return;
      }

      // No alt text, skip
      self->skipUntilDepth = self->depth;
      self->depth += 1;
      return;
    }
  }

  // head/style/script/title/rp: never rendered, and never counted as visible text.
  if (VisibleTextUtils::isNonVisibleElement(name)) {
    // start skip
    self->skipUntilDepth = self->depth;
    self->depth += 1;
    return;
  }

  // Skip blocks with role="doc-pagebreak" and epub:type="pagebreak"
  if (atts != nullptr) {
    for (int i = 0; atts[i]; i += 2) {
      if (strcmp(atts[i], "role") == 0 && strcmp(atts[i + 1], "doc-pagebreak") == 0 ||
          strcmp(atts[i], "epub:type") == 0 && strcmp(atts[i + 1], "pagebreak") == 0) {
        self->skipUntilDepth = self->depth;
        self->depth += 1;
        return;
      }
    }
  }

  // Detect internal <a href="..."> links (footnotes, cross-references)
  // Note: <aside epub:type="footnote"> elements are rendered as normal content
  // without special handling. Links pointing to them are collected as footnotes.
  if (strcmp(name, "a") == 0) {
    const char* href = getAttribute(atts, "href");

    bool isInternalLink = isInternalEpubLink(href);

    // Special case: javascript:void(0) links with data attributes
    // Example: <a href="javascript:void(0)"
    // data-xyz="{&quot;name&quot;:&quot;OPS/ch2.xhtml&quot;,&quot;frag&quot;:&quot;id46&quot;}">
    if (href && strncmp(href, "javascript:", 11) == 0) {
      isInternalLink = false;
      // TODO: Parse data-* attributes to extract actual href
    }

    if (isInternalLink && !self->inFirstBodyElement) {
      // Flush buffer before style change
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        self->nextWordContinues = true;
      }
      self->insideFootnoteLink = true;
      self->footnoteLinkDepth = self->depth;
      strncpy(self->currentFootnoteLinkHref, href, sizeof(self->currentFootnoteLinkHref) - 1);
      self->currentFootnoteLinkHref[sizeof(self->currentFootnoteLinkHref) - 1] = '\0';
      self->currentFootnoteLinkText[0] = '\0';
      self->currentFootnoteLinkTextLen = 0;

      // Apply underline style to visually indicate the link
      self->underlineUntilDepth = std::min(self->underlineUntilDepth, self->depth);
      StyleStackEntry entry;
      entry.depth = self->depth;
      entry.hasUnderline = true;
      entry.underline = true;
      self->inlineStyleStack.push_back(entry);
      self->updateEffectiveInlineStyle();

      // Skip CSS resolution — we already handled styling for this <a> tag
      self->depth += 1;
      return;
    }
  }

  // 0 = the reader font. Boards with block font sizes pick the size of a heading or of a
  // block the book's CSS sizes; em lengths on the element then resolve against that size.
  int blockFontOverride = 0;
#if CROSSPOINT_EPUB_BLOCK_FONT_SIZES
  if (isHeaderOrBlock(name) && strcmp(name, "br") != 0 && !self->currentTable) {
    blockFontOverride = self->blockFontFor(name, cssStyle, self->blockStyleStack.back().fontOverride);
  }
#endif
  const float emSize =
      static_cast<float>(self->renderer.getFontAscenderSize(blockFontOverride != 0 ? blockFontOverride : self->fontId));
  const auto userAlignmentBlockStyle = BlockStyle::fromCssStyle(
      cssStyle, emSize, static_cast<CssTextAlign>(self->paragraphAlignment), self->viewportWidth, self->viewportHeight);

  if (strcmp(name, "hr") == 0) {
    auto hrBlockStyle =
        BlockStyle::fromCssStyle(cssStyle, emSize, CssTextAlign::Left, self->viewportWidth, self->viewportHeight);
    if (!self->embeddedStyle) {
      hrBlockStyle.marginLeft = 0;
      hrBlockStyle.marginRight = 0;
      hrBlockStyle.marginTop = 0;
      hrBlockStyle.marginBottom = 0;
      hrBlockStyle.paddingLeft = 0;
      hrBlockStyle.paddingRight = 0;
      hrBlockStyle.paddingTop = 0;
      hrBlockStyle.paddingBottom = 0;
      hrBlockStyle.textIndentDefined = false;
      hrBlockStyle.textIndent = 0;
    }
    self->emitHorizontalRule(hrBlockStyle);
    self->depth += 1;
    return;
  }

  // Publisher decorations apply to real block elements outside tables (the grid has its own
  // geometry). cssStyle is empty unless embedded styles are on.
  const bool decoratedBlock = isHeaderOrBlock(name) && strcmp(name, "br") != 0 && !self->currentTable;
  if (decoratedBlock && cssStyle.defined.pageBreakBefore) {
    self->forcePageBreak();
  }

  if (matches(name, HEADER_TAGS, NUM_HEADER_TAGS)) {
    // Text running straight into a block ("text<h3>...") is still in the part-word
    // buffer; flush it into the block it belongs to before that block is replaced
    // (startNewTextBlock reuses an empty block, which would otherwise take it).
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
    }
    self->currentCssStyle = cssStyle;
    auto headerBlockStyle =
        BlockStyle::fromCssStyle(cssStyle, emSize, CssTextAlign::Center, self->viewportWidth, self->viewportHeight);
    headerBlockStyle.textAlignDefined = true;
    if (self->embeddedStyle && cssStyle.hasTextAlign()) {
      headerBlockStyle.alignment = cssStyle.textAlign;
    }
    headerBlockStyle.fontOverride = blockFontOverride;
    self->blockOrphans = cssStyle.orphans ? cssStyle.orphans : 2;
    self->blockWidows = cssStyle.widows ? cssStyle.widows : 2;
    if (decoratedBlock) self->openBoxScope(headerBlockStyle, cssStyle);
    const auto accumulated =
        self->blockStyleStack.back().getCombinedBlockStyle(headerBlockStyle, BlockStyle::CombineAxis::Horizontal);
    self->blockStyleStack.push_back(accumulated);
    self->startNewTextBlock(accumulated.withoutBottom());
    self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    self->updateEffectiveInlineStyle();
  } else if (matches(name, BLOCK_TAGS, NUM_BLOCK_TAGS)) {
    if (strcmp(name, "br") == 0) {
      if (self->partWordBufferIndex > 0) {
        // flush word preceding <br/> to currentTextBlock before calling startNewTextBlock
        self->flushPartWordBuffer();
      }
      self->startNewTextBlock(self->blockStyleStack.back().withoutBottom());
    } else {
      // Flush pending text before the new block, as the header and <br/> branches do.
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
      }
      self->currentCssStyle = cssStyle;
      BlockStyle ownBlockStyle = userAlignmentBlockStyle;
      ownBlockStyle.fontOverride = blockFontOverride;
      self->blockOrphans = cssStyle.orphans ? cssStyle.orphans : 2;
      self->blockWidows = cssStyle.widows ? cssStyle.widows : 2;
      if (decoratedBlock) self->openBoxScope(ownBlockStyle, cssStyle);
      const bool preformatted = decoratedBlock && (cssStyle.defined.whiteSpacePre || strcmp(name, "pre") == 0);
      if (preformatted) {
        // Preformatted text has no first-line indent: its lines start where the source put them.
        ownBlockStyle.textIndent = 0;
        ownBlockStyle.textIndentDefined = true;
      }
      auto accumulated =
          self->blockStyleStack.back().getCombinedBlockStyle(ownBlockStyle, BlockStyle::CombineAxis::Horizontal);
      // <pre> renders in the monospace code font. fontOverride must be set before the block
      // is created so layout (ParsedText::layoutAndExtractLines) measures in the same font
      // that TextBlock::render will draw with — otherwise wrapping uses the wrong glyph widths.
      if (strcmp(name, "pre") == 0 && self->codeFontId != 0) {
        accumulated.fontOverride = self->codeFontId;
      }
      self->blockStyleStack.push_back(accumulated);
      self->startNewTextBlock(accumulated.withoutBottom());
      self->updateEffectiveInlineStyle();

      if (strcmp(name, "li") == 0) {
        if (self->currentTableCell && self->currentTableCell->text) {
          self->currentTableCell->text->addWord("\xe2\x80\xa2", EpdFontFamily::REGULAR, false, false,
                                                self->visibleTextOffset);
        } else if (self->currentTextBlock) {
          self->currentTextBlock->addWord("\xe2\x80\xa2", EpdFontFamily::REGULAR, false, false,
                                          self->visibleTextOffset);
        }
      } else if (strcmp(name, "pre") == 0) {
        // Track depth so characterData() can treat newlines as hard line breaks inside <pre>.
        self->preUntilDepth = std::min(self->preUntilDepth, self->depth);
      }
      if (preformatted && self->preUntilDepth >= self->depth) {
        // <pre>, or CSS white-space: pre* on a block: start of a preformatted run.
        self->preUntilDepth = self->depth;
        self->preAtLineStart = true;
        self->preLinesEmitted = false;
        self->prePendingBlankLines = 0;
      }
    }
  } else if (matches(name, UNDERLINE_TAGS, NUM_UNDERLINE_TAGS)) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      self->nextWordContinues = true;
    }
    self->underlineUntilDepth = std::min(self->underlineUntilDepth, self->depth);
    // Push inline style entry for underline tag
    StyleStackEntry entry;
    entry.depth = self->depth;  // Track depth for matching pop
    entry.hasUnderline = true;
    entry.underline = true;
    if (cssStyle.hasFontWeight()) {
      entry.hasBold = true;
      entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
    }
    if (cssStyle.hasFontStyle()) {
      entry.hasItalic = true;
      entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
    }
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (matches(name, BOLD_TAGS, NUM_BOLD_TAGS)) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      self->nextWordContinues = true;
    }
    self->boldUntilDepth = std::min(self->boldUntilDepth, self->depth);
    // Push inline style entry for bold tag
    StyleStackEntry entry;
    entry.depth = self->depth;  // Track depth for matching pop
    entry.hasBold = true;
    entry.bold = true;
    if (cssStyle.hasFontStyle()) {
      entry.hasItalic = true;
      entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
    }
    if (cssStyle.hasTextDecoration()) {
      entry.hasUnderline = true;
      entry.underline = cssStyle.textDecoration == CssTextDecoration::Underline;
    }
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (matches(name, ITALIC_TAGS, NUM_ITALIC_TAGS)) {
    // Flush buffer before style change so preceding text gets current style
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      self->nextWordContinues = true;
    }
    self->italicUntilDepth = std::min(self->italicUntilDepth, self->depth);
    // Push inline style entry for italic tag
    StyleStackEntry entry;
    entry.depth = self->depth;  // Track depth for matching pop
    entry.hasItalic = true;
    entry.italic = true;
    if (cssStyle.hasFontWeight()) {
      entry.hasBold = true;
      entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
    }
    if (cssStyle.hasTextDecoration()) {
      entry.hasUnderline = true;
      entry.underline = cssStyle.textDecoration == CssTextDecoration::Underline;
    }
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (strcmp(name, "sup") == 0 || strcmp(name, "sub") == 0) {
    if (self->partWordBufferIndex > 0) {
      self->flushPartWordBuffer();
      self->nextWordContinues = true;
    }
    StyleStackEntry entry;
    entry.depth = self->depth;
    if (strcmp(name, "sup") == 0) {
      entry.hasSup = true;
      entry.sup = true;
    } else {
      entry.hasSub = true;
      entry.sub = true;
    }
    self->inlineStyleStack.push_back(entry);
    self->updateEffectiveInlineStyle();
  } else if (strcmp(name, "span") == 0 || !isHeaderOrBlock(name)) {
    // Handle span and other inline elements for CSS styling
    if (cssStyle.hasFontWeight() || cssStyle.hasFontStyle() || cssStyle.hasTextDecoration() ||
        cssStyle.hasVerticalAlign() || cssStyle.smallCapsDefined) {
      // Flush buffer before style change so preceding text gets current style
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
        self->nextWordContinues = true;
      }
      StyleStackEntry entry;
      entry.depth = self->depth;  // Track depth for matching pop
      if (cssStyle.hasFontWeight()) {
        entry.hasBold = true;
        entry.bold = cssStyle.fontWeight == CssFontWeight::Bold;
      }
      if (cssStyle.hasFontStyle()) {
        entry.hasItalic = true;
        entry.italic = cssStyle.fontStyle == CssFontStyle::Italic;
      }
      if (cssStyle.hasTextDecoration()) {
        entry.hasUnderline = true;
        entry.underline = cssStyle.textDecoration == CssTextDecoration::Underline;
      }
      if (cssStyle.hasVerticalAlign()) {
        if (cssStyle.verticalAlign == CssVerticalAlign::Super) {
          entry.hasSup = true;
          entry.sup = true;
        } else if (cssStyle.verticalAlign == CssVerticalAlign::Sub) {
          entry.hasSub = true;
          entry.sub = true;
        }
      }
      if (cssStyle.smallCapsDefined) {
        entry.hasSmallCaps = true;
        entry.smallCaps = cssStyle.smallCaps;
      }
      self->inlineStyleStack.push_back(entry);
      self->updateEffectiveInlineStyle();
    }
  }

  // Unprocessed tag, just increasing depth and continue forward
  self->depth += 1;
}

void XMLCALL ChapterHtmlSlimParser::characterData(void* userData, const XML_Char* s, const int len) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  // Count first: text this parser skips (nested tables, display:none) is still visible text
  // to the content-offset definition shared with upstream and the sync resolver.
  const bool countVisibleOffsets = self->insideBody && self->nonVisibleTextDepth == 0 && !self->syntheticCharacterData;
  const uint32_t callbackVisibleOffset = self->visibleTextOffset;
  if (countVisibleOffsets) {
    const auto* ptr = reinterpret_cast<const unsigned char*>(s);
    const auto* const end = ptr + len;
    while (ptr < end) {
      utf8NextCodepoint(&ptr);
      self->visibleTextOffset++;
    }
  }

  // Skip content of nested table
  if (self->currentTable && self->currentTable->depth > 1) {
    return;
  }

  // Middle of skip
  if (self->skipUntilDepth < self->depth) {
    return;
  }

  // Collect footnote link display text (for the number label)
  // Skip whitespace and brackets to normalize noterefs like "[1]" → "1"
  if (self->insideFootnoteLink) {
    int start = 0;
    int end = len - 1;

    // Example input and output texts:
    // "     [  12  ]   " => "12"
    // "   turn to 256  " => "turn to 256"

    // Ignore leading whitespaces and left square brackets
    while (start < len && (isWhitespace(s[start]) || (s[start] == '['))) {
      ++start;
    }

    // Ignore trailing whitespaces and right square brackets
    while (end >= start && (isWhitespace(s[end]) || (s[end] == ']'))) {
      --end;
    }

    // Extract footnote link text
    for (int i = start; (self->currentFootnoteLinkTextLen < sizeof(self->currentFootnoteLinkText) - 1) && (i <= end);
         ++i) {
      self->currentFootnoteLinkText[self->currentFootnoteLinkTextLen++] = s[i];
    }
    self->currentFootnoteLinkText[self->currentFootnoteLinkTextLen] = '\0';
  }

  uint32_t nextCodepointOffset = callbackVisibleOffset;
  for (int i = 0; i < len; i++) {
    // Offset of the codepoint starting at s[i]. Advanced per lead byte, so the multi-byte
    // skips below (i += n) leave it on the following codepoint.
    const uint32_t codepointOffset = nextCodepointOffset;
    if (countVisibleOffsets && (static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) {
      nextCodepointOffset++;
    }

    if (isWhitespace(s[i])) {
      // Inside <pre>: a newline is a hard line break rather than collapsible whitespace.
      // Flush the pending word and start a fresh block that inherits the <pre> block style
      // (including the monospace fontOverride) so each source line renders on its own line.
      if (self->preUntilDepth < self->depth && self->currentTextBlock && !self->currentTableCell) {
        if (s[i] == '\n') {
          self->preLineBreak();
          continue;
        }
        if ((s[i] == ' ' || s[i] == '\t') && self->preAtLineStart && self->partWordBufferIndex == 0) {
          self->preLeadingSpace(s[i] == '\t' ? 4 : 1, codepointOffset);
          continue;
        }
      } else if (s[i] == '\n' && self->preUntilDepth < self->depth && self->currentTextBlock) {
        // Inside a table cell: words go to the cell, so only the outer block is split.
        if (self->partWordBufferIndex > 0) {
          self->flushPartWordBuffer();
        }
        self->startNewTextBlock(self->currentTextBlock->getBlockStyle());
        self->nextWordContinues = false;
        continue;
      }
      // Currently looking at whitespace, if there's anything in the partWordBuffer, flush it
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
      }
      // Whitespace is a real word boundary — reset continuation state
      self->nextWordContinues = false;
      // Skip the whitespace char
      continue;
    }

    // Detect U+00A0 (non-breaking space, UTF-8: 0xC2 0xA0) or
    //        U+202F (narrow no-break space, UTF-8: 0xE2 0x80 0xAF).
    //
    // Both are rendered as a visible space but must never allow a line break around them.
    // We split the no-break space into its own word token and link the surrounding words
    // with continuation flags so the layout engine treats them as an indivisible group.
    //
    // Example: "200&#xA0;Quadratkilometer" or "200&#x202F;Quadratkilometer"
    //   Input bytes:  "200\xC2\xA0Quadratkilometer"  (or 0xE2 0x80 0xAF for U+202F)
    //   Tokens produced:
    //     [0] "200"               continues=false
    //     [1] " "                 continues=true   (attaches to "200", no gap)
    //     [2] "Quadratkilometer"  continues=true   (attaches to " ", no gap)
    //
    //   The continuation flags prevent the line-breaker from inserting a line break
    //   between "200" and "Quadratkilometer". However, "Quadratkilometer" is now a
    //   standalone word for hyphenation purposes, so Liang patterns can produce
    //   "200 Quadrat-" / "kilometer" instead of the unusable "200" / "Quadratkilometer".
    if (static_cast<uint8_t>(s[i]) == 0xC2 && i + 1 < len && static_cast<uint8_t>(s[i + 1]) == 0xA0) {
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
      }

      self->partWordBuffer[0] = ' ';
      self->partWordBuffer[1] = '\0';
      self->partWordBufferIndex = 1;
      self->partWordVisibleOffset = codepointOffset;
      self->nextWordContinues = true;  // Attach space to previous word (no break).
      self->flushPartWordBuffer();

      self->nextWordContinues = true;  // Next real word attaches to this space (no break).

      i++;  // Skip the second byte (0xA0)
      continue;
    }

    // U+202F (narrow no-break space) — identical logic to U+00A0 above.
    if (static_cast<uint8_t>(s[i]) == 0xE2 && i + 2 < len && static_cast<uint8_t>(s[i + 1]) == 0x80 &&
        static_cast<uint8_t>(s[i + 2]) == 0xAF) {
      if (self->partWordBufferIndex > 0) {
        self->flushPartWordBuffer();
      }

      self->partWordBuffer[0] = ' ';
      self->partWordBuffer[1] = '\0';
      self->partWordBufferIndex = 1;
      self->partWordVisibleOffset = codepointOffset;
      self->nextWordContinues = true;
      self->flushPartWordBuffer();

      self->nextWordContinues = true;

      i += 2;  // Skip the remaining two bytes (0x80 0xAF)
      continue;
    }

    // Skip Zero Width No-Break Space / BOM (U+FEFF) = 0xEF 0xBB 0xBF
    const XML_Char FEFF_BYTE_1 = static_cast<XML_Char>(0xEF);
    const XML_Char FEFF_BYTE_2 = static_cast<XML_Char>(0xBB);
    const XML_Char FEFF_BYTE_3 = static_cast<XML_Char>(0xBF);

    if (s[i] == FEFF_BYTE_1) {
      // Check if the next two bytes complete the 3-byte sequence
      if ((i + 2 < len) && (s[i + 1] == FEFF_BYTE_2) && (s[i + 2] == FEFF_BYTE_3)) {
        // Sequence 0xEF 0xBB 0xBF found!
        i += 2;    // Skip the next two bytes
        continue;  // Move to the next iteration
      }
    }

    // If we're about to run out of space, then cut the word off and start a new one.
    // For CJK text (no spaces), this is the primary word-breaking mechanism.
    // We must avoid splitting multi-byte UTF-8 sequences across word boundaries,
    // otherwise the trailing bytes become orphaned continuation bytes that the
    // decoder can't interpret.
    if (self->partWordBufferIndex >= MAX_WORD_SIZE) {
      int safeLen = utf8SafeTruncateBuffer(self->partWordBuffer, self->partWordBufferIndex);

      if (safeLen < self->partWordBufferIndex && safeLen > 0) {
        // Incomplete UTF-8 sequence at the end — save it before flushing
        int overflow = self->partWordBufferIndex - safeLen;
        // The carried-over bytes start after the flushed part's codepoints.
        uint32_t overflowVisibleOffset = self->partWordVisibleOffset;
        const auto* offsetPtr = reinterpret_cast<const unsigned char*>(self->partWordBuffer);
        const auto* const safeEnd = offsetPtr + safeLen;
        while (offsetPtr < safeEnd) {
          utf8NextCodepoint(&offsetPtr);
          overflowVisibleOffset++;
        }
        char saved[4];
        for (int j = 0; j < overflow; j++) {
          saved[j] = self->partWordBuffer[safeLen + j];
        }
        self->partWordBufferIndex = safeLen;
        self->flushPartWordBuffer();
        for (int j = 0; j < overflow; j++) {
          self->partWordBuffer[j] = saved[j];
        }
        self->partWordBufferIndex = overflow;
        self->partWordVisibleOffset = overflowVisibleOffset;
      } else {
        self->flushPartWordBuffer();
      }
    }

    if (self->preAtLineStart) {
      self->preAtLineStart = false;
      self->beginPreLine();
    }
    if (self->partWordBufferIndex == 0) {
      self->partWordVisibleOffset = codepointOffset;
    }
    self->partWordBuffer[self->partWordBufferIndex++] = s[i];
  }

  // If we have > 750 words buffered up, perform the layout and consume out all but the last line
  // There should be enough here to build out 1-2 full pages and doing this will free up a lot of
  // memory.
  // Spotted when reading Intermezzo, there are some really long text blocks in there.
  if (self->currentTextBlock->size() > 750) {
    LOG_DBG("EHP", "Text block too long, splitting into multiple pages");
    // Through makePages so the paragraph's top spacing lands before its first line here,
    // not in front of the continuation when the block is finalised (upstream d5693c321).
    self->makePages(/*includeLastLine=*/false);
  }
}

void XMLCALL ChapterHtmlSlimParser::defaultHandlerExpand(void* userData, const XML_Char* s, const int len) {
  // Check if this looks like an entity reference (&...;)
  if (len >= 3 && s[0] == '&' && s[len - 1] == ';') {
    const char* utf8Value = lookupHtmlEntity(s, static_cast<size_t>(len));
    if (utf8Value != nullptr) {
      // Known entity: expand to its UTF-8 value
      characterData(userData, utf8Value, strlen(utf8Value));
      return;
    }
    // Unknown entity: preserve original &...; sequence
    characterData(userData, s, len);
    return;
  }
  // Not an entity we recognize - skip it
}

void XMLCALL ChapterHtmlSlimParser::endElement(void* userData, const XML_Char* name) {
  auto* self = static_cast<ChapterHtmlSlimParser*>(userData);
  const AncestorPop ancestorPop{self->tracksAncestors() ? &self->ancestorStack : nullptr, self->depth};
  if (self->nonVisibleTextDepth > 0) {
    self->nonVisibleTextDepth--;
  }
  if (strcmp(name, "body") == 0) {
    self->insideBody = false;
  }

  // Set before any early return below: once the root element has closed, whatever
  // follows is not part of the document (see the parse loop in parseAndBuildPages).
  if (strcmp(name, "html") == 0) {
    self->htmlEnded = true;
  }

  // Check if any style state will change after we decrement depth
  // If so, we MUST flush the partWordBuffer with the CURRENT style first
  // Note: depth hasn't been decremented yet, so we check against (depth - 1)
  const bool willPopStyleStack =
      !self->inlineStyleStack.empty() && self->inlineStyleStack.back().depth == self->depth - 1;
  const bool willClearBold = self->boldUntilDepth == self->depth - 1;
  const bool willClearItalic = self->italicUntilDepth == self->depth - 1;
  const bool willClearUnderline = self->underlineUntilDepth == self->depth - 1;

  const bool styleWillChange = willPopStyleStack || willClearBold || willClearItalic || willClearUnderline;
  const bool headerOrBlockTag = isHeaderOrBlock(name);
  const bool tableStructuralTag = isTableStructuralTag(name);

  if (self->currentTable && self->currentTable->depth > 1 && strcmp(name, "table") == 0) {
    // get rid of all text inside the nested table (its start did not touch depth either)
    self->partWordBufferIndex = 0;
    self->currentTable->depth -= 1;
    LOG_DBG("EHP", "nested table detected, get rid of its content");
    return;
  }

  // The block closed with nothing after its leading image: it is a block image. Before the
  // closing element's bottom margin is folded into the text block below.
  if ((headerOrBlockTag || tableStructuralTag) && self->partWordBufferIndex == 0) {
    self->resolveLeadingImageAsBlock();
  }

  // Flush buffer with current style BEFORE any style changes
  if (self->partWordBufferIndex > 0) {
    // Flush if style will change OR if we're closing a block/structural element
    const bool isInlineTag =
        !headerOrBlockTag && !tableStructuralTag && !matches(name, IMAGE_TAGS, NUM_IMAGE_TAGS) && self->depth != 1;
    const bool shouldFlush = styleWillChange || headerOrBlockTag || matches(name, BOLD_TAGS, NUM_BOLD_TAGS) ||
                             matches(name, ITALIC_TAGS, NUM_ITALIC_TAGS) ||
                             matches(name, UNDERLINE_TAGS, NUM_UNDERLINE_TAGS) || tableStructuralTag ||
                             matches(name, IMAGE_TAGS, NUM_IMAGE_TAGS) || self->depth == 1;

    if (shouldFlush) {
      self->flushPartWordBuffer();
      // If closing an inline element, the next word fragment continues the same visual word
      if (isInlineTag) {
        self->nextWordContinues = true;
      }
    }
  }

  self->depth -= 1;

  // Clear first-body-element flag when its closing tag is reached
  if (self->inFirstBodyElement && self->depth == self->bodyChildDepth) {
    self->inFirstBodyElement = false;
    self->bodyChildDepth = -1;
  }

  // Closing a footnote link — create entry from collected text and href
  if (self->insideFootnoteLink && self->depth == self->footnoteLinkDepth) {
    if (self->currentFootnoteLinkText[0] != '\0' && self->currentFootnoteLinkHref[0] != '\0' &&
        strstr(self->currentFootnoteLinkText, "hapter") == nullptr) {
      FootnoteRef entry;
      strncpy(entry.number, self->currentFootnoteLinkText, sizeof(entry.number) - 1);
      strncpy(entry.href, self->currentFootnoteLinkHref, sizeof(entry.href) - 1);
      int wordIndex =
          self->wordsExtractedInBlock + (self->currentTextBlock ? static_cast<int>(self->currentTextBlock->size()) : 0);
      self->pendingFootnotes.push_back({wordIndex, entry});
    }
    self->insideFootnoteLink = false;
  }

  // Leaving skip
  if (self->skipUntilDepth == self->depth) {
    self->skipUntilDepth = INT_MAX;
  }

  if (self->currentTable && self->currentTable->depth == 1 && (strcmp(name, "td") == 0 || strcmp(name, "th") == 0)) {
    // partWord was already flushed into the cell above (tableStructuralTag forces the flush).
    auto& row = self->currentTable->pendingRow;
    if (self->currentTable->degraded || self->currentTable->rowDegraded) {
      self->streamClosedCell(row);
    } else {
      bool allHeaders = !row.cells.empty();
      for (const auto& c : row.cells) {
        if (!c.isHeader) {
          allHeaders = false;
          break;
        }
      }
      row.isHeaderRow = allHeaders;
    }
    self->currentTableCell = nullptr;
    self->nextWordContinues = false;  // no early return: the bold reset below must still run for <th>
  }

  if (self->currentTable && self->currentTable->depth == 1 && strcmp(name, "tr") == 0) {
    self->currentTableCell = nullptr;
    self->commitPendingRow();
    self->nextWordContinues = false;
  }

  if (self->currentTable && self->currentTable->depth == 1 && strcmp(name, "table") == 0) {
    self->currentTableCell = nullptr;
    self->commitPendingRow();  // last row without </tr>, or <td>s with no <tr>
    self->flushTableFragment(self->currentTable->packer);
    self->currentTable.reset();
    self->nextWordContinues = false;
    // The paragraph drained at <table> survives empty; don't let its spacing merge into the
    // next paragraph (same reset the image path does after placing an image).
    if (self->currentTextBlock && self->currentTextBlock->isEmpty()) {
      BlockStyle resetStyle;
      resetStyle.alignment = (self->paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                                 ? CssTextAlign::Justify
                                 : static_cast<CssTextAlign>(self->paragraphAlignment);
      self->currentTextBlock->setBlockStyle(resetStyle);
    }
  }

  // Leaving bold tag
  if (self->boldUntilDepth == self->depth) {
    self->boldUntilDepth = INT_MAX;
  }

  // Leaving italic tag
  if (self->italicUntilDepth == self->depth) {
    self->italicUntilDepth = INT_MAX;
  }

  // Leaving underline tag
  if (self->underlineUntilDepth == self->depth) {
    self->underlineUntilDepth = INT_MAX;
  }

  // Leaving <pre> block
  if (self->preUntilDepth == self->depth) {
    self->preUntilDepth = INT_MAX;
    self->preAtLineStart = false;
    self->preLinesEmitted = false;
    self->prePendingBlankLines = 0;
  }

  // Pop from inline style stack if we pushed an entry at this depth
  // This handles all inline elements: b, i, u, span, etc.
  if (!self->inlineStyleStack.empty() && self->inlineStyleStack.back().depth == self->depth) {
    self->inlineStyleStack.pop_back();
    self->updateEffectiveInlineStyle();
  }

  // Clear block style when leaving header or block elements
  if (headerOrBlockTag) {
    if (strcmp(name, "br") != 0) self->paragraphClosed = true;
    self->currentCssStyle.reset();
    self->updateEffectiveInlineStyle();

    // br is self-closing and not a container — it doesn't push/pop the stack.
    if (strcmp(name, "br") != 0 && self->blockStyleStack.size() > 1) {
      // Apply closing element's bottom margin to the current text block so
      // container spacing appears after the element's content (on the last child),
      // not on the first child via the empty-block merge in startNewTextBlock.
      if (self->currentTextBlock) {
        const auto style = self->currentTextBlock->getBlockStyle();
        self->currentTextBlock->setBlockStyle(style.addBottom(self->blockStyleStack.back()));
      }
      // A bordered / shaded element ends here: lay out what it still holds, then draw the frame.
      if (self->boxScopeCount > 0 && self->boxScopes[self->boxScopeCount - 1].depth == self->depth) {
        if (self->currentTextBlock && !self->currentTextBlock->isEmpty()) {
          self->makePages();
          self->currentTextBlock->setBlockStyle(self->neutralBlockStyle());
        }
        self->closeBoxScope();
      }
      // page-break-after on an element whose last text is already laid out (or that had
      // none): makePages() will not see this block again with the flag, so break here.
      if (self->currentTextBlock && self->currentTextBlock->isEmpty() &&
          self->currentTextBlock->getBlockStyle().pageBreakAfter) {
        self->currentTextBlock->getBlockStyle().pageBreakAfter = false;
        self->forcePageBreak();
      }
      self->blockStyleStack.pop_back();
    }
  }

  // The grid is placed at </tr>; a caption still in currentTextBlock would land BELOW its table.
  if (self->currentTable && self->currentTable->depth == 1 && strcmp(name, "caption") == 0 && self->currentTextBlock &&
      !self->currentTextBlock->isEmpty()) {
    self->makePages();
    self->nextWordContinues = false;
  }
}

bool ChapterHtmlSlimParser::beginStreaming() {
  // Initialize block style stack with a root entry representing "no ancestor block elements".
  // The user's paragraph alignment is set as the default so child elements without explicit
  // text-align inherit it correctly through getCombinedBlockStyle.
  BlockStyle rootBlockStyle;
  rootBlockStyle.alignment = (this->paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                                 ? CssTextAlign::Justify
                                 : static_cast<CssTextAlign>(this->paragraphAlignment);
  blockStyleStack.clear();
  blockStyleStack.reserve(8);
  blockStyleStack.push_back(rootBlockStyle);

  // The footnote pre-scan store is now two allocations: a small index array
  // (32 x ~68 bytes = ~2.2KB) and the shared body-text pool (12KB). It was one
  // ~35KB contiguous block when each entry carried an inline `char text[1024]`
  // — the biggest single allocation a section build made. Three rules:
  //   1. Only allocate when on-page footnotes are actually enabled. Every reader
  //      of this array is either inside `if (footnoteDisplayOnPage)` or
  //      null-guarded, so leaving it null is safe — and it hands the heap back
  //      to every build for users with the feature off.
  //   2. Allocate nothrow. This was a throwing `new`, and under -fno-exceptions a
  //      failure here goes straight to std::terminate -> abort(), crashing the
  //      device mid-build.
  //   3. Failure still aborts the build. Section.cpp stamps the *requested*
  //      footnoteDisplay into the cache header, so a silent downgrade would be
  //      cached as "footnotes on" and never invalidate. Whether on-page
  //      footnotes are possible must be decided before the build starts, not
  //      discovered halfway through it.
  footnoteBodyEntryCount = 0;
  if (footnoteDisplayOnPage) {
    footnoteBodyEntries.reset(new (std::nothrow) FootnoteBodyEntry[MAX_FOOTNOTE_BODY_ENTRIES]);
    if (!footnoteBodyEntries) {
      LOG_ERR("EHP", "No room for footnote index (%u bytes, largest block %u); aborting build",
              static_cast<unsigned>(sizeof(FootnoteBodyEntry) * MAX_FOOTNOTE_BODY_ENTRIES),
              static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT)));
      return false;
    }
    if (!footnoteBodyPool.allocate()) {
      LOG_ERR("EHP", "No room for footnote body pool (%u bytes, largest block %u); aborting build",
              static_cast<unsigned>(FootnoteBodyPool::POOL_BYTES),
              static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT)));
      footnoteBodyEntries.reset();
      return false;
    }
  }

  // Trigger indexing popup early so it's visible during pre-scan phases too.
  // Open the file briefly to check size, then close — main parse re-opens below.
  bool popupShown = false;
  if (popupFn) {
    FsFile sizeCheck;
    if (Storage.openFileForRead("EHP", filepath, sizeCheck)) {
      if (sizeCheck.size() >= MIN_SIZE_FOR_POPUP) {
        popupFn();
        popupShown = true;
      }
      sizeCheck.close();
    }
  }

  // Heap-allocate fragment buffer to stay within stack budget (32 × 64 = 2KB).
  // Allocated before the phase block so a failure can cleanly downgrade to
  // off-page footnotes: nothrow, because a throwing new aborts the device.
  struct FragBuf {
    char ids[MAX_TARGET_FRAGMENTS][64];
  };
  std::unique_ptr<FragBuf> fragBuf;
  if (footnoteDisplayOnPage) {
    fragBuf.reset(new (std::nothrow) FragBuf());
    if (!fragBuf) {
      // Same reasoning as the footnote table above: no silent downgrade, or the
      // cache header ends up describing a chapter that was never built.
      LOG_ERR("EHP", "No room for the fragment scan buffer; aborting build");
      footnoteBodyEntries.reset();
      footnoteBodyPool.reset();
      return false;
    }
  }

  if (footnoteDisplayOnPage) {
    // Phase 1: collect all href fragment IDs and cross-file filenames — no id→text capture.
    int fragCount = 0;
    char crossFiles[MAX_CROSS_FILES][MAX_CROSS_FILE_NAME_LEN] = {};
    int crossFileCount = 0;
    preScanAnchors(filepath, footnoteBodyEntries.get(), 0, &footnoteBodyPool, crossFiles, &crossFileCount,
                   MAX_CROSS_FILES, fragBuf->ids, &fragCount, MAX_TARGET_FRAGMENTS);

    // Phase 2: scan cross-files, filtering to only the target fragment IDs.
    if (crossFileCount > 0 && epub) {
      const std::string cfTmpPath = filepath + ".cf.html";
      for (int i = 0; i < crossFileCount && footnoteBodyEntryCount < MAX_FOOTNOTE_BODY_ENTRIES; i++) {
        const std::string epubPath = contentBase + crossFiles[i];
        FsFile cfFile;
        if (!Storage.openFileForWrite("EHP", cfTmpPath, cfFile)) continue;
        const bool ok = epub->readItemContentsToStream(epubPath, cfFile, 512);
        cfFile.close();
        if (ok) {
          const int extra = preScanAnchors(cfTmpPath, footnoteBodyEntries.get() + footnoteBodyEntryCount,
                                           MAX_FOOTNOTE_BODY_ENTRIES - footnoteBodyEntryCount, &footnoteBodyPool,
                                           nullptr, nullptr, 0, nullptr, nullptr, 0, fragBuf->ids, fragCount);
          footnoteBodyEntryCount += extra;
        }
        Storage.remove(cfTmpPath.c_str());
      }
    }

    // Phase 3: scan current file with the fragment filter (handles same-file footnotes).
    // Must be a separate pass because Phase 1 needs to collect all fragment IDs first.
    if (fragCount > 0 && footnoteBodyEntryCount < MAX_FOOTNOTE_BODY_ENTRIES) {
      const int extra = preScanAnchors(filepath, footnoteBodyEntries.get() + footnoteBodyEntryCount,
                                       MAX_FOOTNOTE_BODY_ENTRIES - footnoteBodyEntryCount, &footnoteBodyPool, nullptr,
                                       nullptr, 0, nullptr, nullptr, 0, fragBuf->ids, fragCount);
      footnoteBodyEntryCount += extra;
    }

    // Prewarm SD-card font glyph metrics for every footnote body once. countWrappedLines()
    // is re-run per footnote on every line added to the page (see addLineToPage) plus once
    // per reference in lookupFootnoteLineCount; the persistent advance table survives those
    // calls. Without this prewarm each measurement re-loads glyphs through the 8-slot
    // on-demand overflow ring (one SD read + LOG_DBG per glyph — the footnote-text flood).
    // ensureSdCardFontReady() is a no-op for flash-resident fonts.
    for (int i = 0; i < footnoteBodyEntryCount; i++) {
      const char* body = footnoteBodyPool.get(footnoteBodyEntries[i].textOffset);
      if (body) {
        renderer.ensureSdCardFontReady(fontId, body);
      }
    }

    LOG_DBG("EHP", "Footnote pre-scan: %d bodies, %u/%u pool bytes", footnoteBodyEntryCount,
            static_cast<unsigned>(footnoteBodyPool.bytesUsed()), static_cast<unsigned>(FootnoteBodyPool::POOL_BYTES));
  }

  auto paragraphAlignmentBlockStyle = BlockStyle();
  paragraphAlignmentBlockStyle.textAlignDefined = true;
  const auto align = rootBlockStyle.alignment;
  paragraphAlignmentBlockStyle.alignment = align;
  startNewTextBlock(paragraphAlignmentBlockStyle);

  anchorCount_ = 0;
  anchorData.clear();
  if (!anchorSpillPath.empty()) {
    if (Storage.openFileForWrite("EHP", anchorSpillPath, anchorSpillFile)) {
      anchorSpill.emplace(anchorSpillFile, ANCHOR_SPILL_BUFFER_BYTES);
    } else {
      LOG_ERR("EHP", "Could not open anchor spill %s; holding anchors in RAM", anchorSpillPath.c_str());
    }
  }

  streamParser_ = XML_ParserCreate(nullptr);
  htmlEnded = false;

  if (!streamParser_) {
    LOG_ERR("EHP", "Couldn't allocate memory for parser");
    return false;
  }

  // Handle HTML entities (like &nbsp;) that aren't in XML spec or DTD
  // Using DefaultHandlerExpand preserves normal entity expansion from DOCTYPE
  XML_SetDefaultHandlerExpand(streamParser_, defaultHandlerExpand);

  if (!Storage.openFileForRead("EHP", filepath, streamFile_)) {
    destroyXmlParser(streamParser_);
    streamParser_ = nullptr;
    return false;
  }

  // Show indexing popup if not already shown before pre-scan.
  if (!popupShown && popupFn && streamFile_.size() >= MIN_SIZE_FOR_POPUP) {
    popupFn();
  }

  XML_SetUserData(streamParser_, this);
  XML_SetElementHandler(streamParser_, startElement, endElement);
  XML_SetCharacterDataHandler(streamParser_, characterData);

  streamTotalBytes_ = streamFile_.size();
  streamBytesFed_ = 0;
  // Compute the time taken to parse and build pages
  streamStartMs_ = millis();
  return true;
}

ChapterHtmlSlimParser::StreamStep ChapterHtmlSlimParser::stepStreaming(const uint32_t budgetMs) {
  if (!streamParser_) {
    LOG_ERR("EHP", "stepStreaming without a live stream");
    return StreamStep::Failed;
  }
  const uint32_t sliceStart = millis();
  int done;
  do {
    void* const buf = XML_GetBuffer(streamParser_, PARSE_BUFFER_SIZE);
    if (!buf) {
      LOG_ERR("EHP", "Couldn't allocate memory for buffer");
      dropStream();
      return StreamStep::Failed;
    }

    const size_t len = streamFile_.read(buf, PARSE_BUFFER_SIZE);

    if (len == 0 && streamFile_.available() > 0) {
      LOG_ERR("EHP", "File read error");
      dropStream();
      return StreamStep::Failed;
    }
    streamBytesFed_ += len;

    done = streamFile_.available() == 0;

    if (XML_ParseBuffer(streamParser_, static_cast<int>(len), done) == XML_STATUS_ERROR) {
      if (htmlEnded) {
        // Junk after </html> (stray markup, a second document, NULs) is "junk after
        // document element" to expat. Every page is already laid out, so finish the
        // chapter normally instead of throwing the whole section away.
        LOG_DBG("EHP", "Ignoring trailing data after </html>: %s", XML_ErrorString(XML_GetErrorCode(streamParser_)));
        break;
      }
      LOG_ERR("EHP", "Parse error at line %lu:\n%s", XML_GetCurrentLineNumber(streamParser_),
              XML_ErrorString(XML_GetErrorCode(streamParser_)));
      dropStream();
      return StreamStep::Failed;
    }
    // Yield between chunks, never inside one: a chunk's layout work and its page writes are
    // complete here, so a resumed slice picks up at a clean boundary.
    if (!done && budgetMs != 0 && millis() - sliceStart >= budgetMs) {
      return StreamStep::More;
    }
  } while (!done);
  LOG_DBG("EHP", "Time to parse and build pages: %lu ms", millis() - streamStartMs_);
  streamBytesFed_ = streamTotalBytes_;
  dropStream();
  return StreamStep::Done;
}

bool ChapterHtmlSlimParser::finishStreaming() {
  // Unterminated table at EOF: its buffered row and packed fragment would otherwise be lost.
  if (currentTable) {
    currentTableCell = nullptr;
    commitPendingRow();
    if (currentTable) flushTableFragment(currentTable->packer);
    currentTable.reset();
  }

  // Process last page if there is still text
  resolveLeadingImageAsBlock();
  if (currentTextBlock) {
    makePages();
    recordPendingAnchor();
    completeCurrentPage();
    currentPage.reset();
    currentTextBlock.reset();
  }

  // Free pre-scan data — no longer needed once all pages are serialized.
  // Every page has already copied the body text it needs into its own
  // FootnoteEntry, so releasing the pool here cannot dangle.
  footnoteBodyEntries.reset();
  footnoteBodyPool.reset();

  return true;
}

void ChapterHtmlSlimParser::dropStream() {
  closeAnchorSpill();
  if (streamParser_) {
    destroyXmlParser(streamParser_);
    streamParser_ = nullptr;
  }
  if (streamFile_) {
    streamFile_.close();
  }
}

ChapterHtmlSlimParser::~ChapterHtmlSlimParser() { dropStream(); }

bool ChapterHtmlSlimParser::parseAndBuildPages() {
  if (!beginStreaming()) {
    return false;
  }
  if (stepStreaming(0) != StreamStep::Done) {
    return false;
  }
  return finishStreaming();
}

bool ChapterHtmlSlimParser::lookupAnchorInActiveBuild(const std::string& id, uint16_t& page) const {
  for (const auto& entry : anchorData) {
    if (entry.first == id) {
      page = entry.second;
      return true;
    }
  }
  if (!anchorSpill || anchorCount_ == 0) return false;
  // Spilled: read what has been written so far through a second handle (the writer is
  // flushed first). Rare -- a link into the chapter being built -- so a linear scan is fine.
  const_cast<serialization::BufferedFileWriter&>(*anchorSpill).flush();
  const_cast<FsFile&>(anchorSpillFile).flush();
  FsFile in;
  if (!Storage.openFileForRead("EHP", anchorSpillPath, in)) return false;
  bool found = false;
  char name[128];
  for (uint16_t i = 0; i < anchorCount_ && !found; i++) {
    uint32_t len = 0;
    uint16_t p = 0;
    if (in.read(&len, sizeof(len)) != sizeof(len) || len > sizeof(name)) break;
    if (in.read(name, len) != static_cast<int>(len) || in.read(&p, sizeof(p)) != sizeof(p)) break;
    if (len == id.size() && memcmp(name, id.data(), len) == 0) {
      page = p;
      found = true;
    }
  }
  in.close();
  return found;
}

int ChapterHtmlSlimParser::preScanAnchors(const std::string& filepath, FootnoteBodyEntry* entries, int maxEntries,
                                          FootnoteBodyPool* pool, char (*crossFiles)[MAX_CROSS_FILE_NAME_LEN],
                                          int* crossFileCount, int maxCrossFiles, char (*collectFragments)[64],
                                          int* collectFragmentCount, int maxCollectFragments,
                                          char (*filterFragments)[64], int filterFragmentCount) {
  PreScanState state;
  state.entries = entries;
  state.maxEntries = maxEntries;
  state.pool = pool;
  state.crossFiles = crossFiles;
  state.crossFileCount = crossFileCount;
  state.maxCrossFiles = maxCrossFiles;
  state.collectFragments = collectFragments;
  state.collectFragmentCount = collectFragmentCount;
  state.maxCollectFragments = maxCollectFragments;
  state.targetFragments = filterFragments;
  state.targetFragmentCount = filterFragmentCount;

  const XML_Parser parser = XML_ParserCreate(nullptr);
  if (!parser) return 0;

  XML_SetUserData(parser, &state);
  XML_SetElementHandler(parser, PreScanState::onStart, PreScanState::onEnd);
  XML_SetCharacterDataHandler(parser, PreScanState::onChars);
  XML_SetDefaultHandlerExpand(parser, PreScanState::onDefaultExpand);

  FsFile file;
  if (!Storage.openFileForRead("EHP", filepath, file)) {
    XML_ParserFree(parser);
    return 0;
  }

  bool done = false;
  do {
    void* const buf = XML_GetBuffer(parser, PARSE_BUFFER_SIZE);
    if (!buf) break;
    const size_t len = file.read(buf, PARSE_BUFFER_SIZE);
    done = file.available() == 0;
    if (XML_ParseBuffer(parser, static_cast<int>(len), done) == XML_STATUS_ERROR) break;
  } while (!done);

  XML_SetElementHandler(parser, nullptr, nullptr);
  XML_SetCharacterDataHandler(parser, nullptr);
  XML_ParserFree(parser);
  file.close();

  if (state.poolExhausted) {
    // Not fatal: the dropped footnotes fall back to off-page display. Logged so a
    // chapter that silently loses its later footnotes is diagnosable.
    LOG_DBG("EHP", "Footnote body pool full after %d bodies; remainder fall back to off-page", state.count);
  }
  if (state.bodyTruncated) {
    // A single body hit FootnoteBodyPool::MAX_BODY_BYTES (or the pool tail). The note
    // still renders and still flows across pages — it just stops early.
    LOG_DBG("EHP", "Footnote body exceeded %u bytes and was truncated", FootnoteBodyPool::MAX_BODY_BYTES);
  }

  return state.count;
}

const char* ChapterHtmlSlimParser::lookupFootnoteText(const char* href) const {
  if (!footnoteBodyEntries || !href || href[0] == '\0') return nullptr;
  // Find the fragment: "#fn1" or "chapter.xhtml#fn1" → "fn1"
  const char* fragment = strchr(href, '#');
  if (!fragment || fragment[1] == '\0') return nullptr;
  fragment++;  // skip '#'
  for (int i = 0; i < footnoteBodyEntryCount; i++) {
    if (strcmp(footnoteBodyEntries[i].id, fragment) == 0) {
      // Pool-owned and null-terminated; valid until footnoteBodyPool.reset().
      return footnoteBodyPool.get(footnoteBodyEntries[i].textOffset);
    }
  }
  return nullptr;
}

int ChapterHtmlSlimParser::lookupFootnoteLineCount(const char* href, const int width) const {
  if (!footnoteBodyEntries || !href || href[0] == '\0') return 0;
  const char* fragment = strchr(href, '#');
  if (!fragment || fragment[1] == '\0') return 0;
  fragment++;
  for (int i = 0; i < footnoteBodyEntryCount; i++) {
    if (strcmp(footnoteBodyEntries[i].id, fragment) == 0) {
      const char* body = footnoteBodyPool.get(footnoteBodyEntries[i].textOffset);
      if (!body) return 0;
      if (footnoteBodyEntries[i].cachedLineCount < 0) {
        footnoteBodyEntries[i].cachedLineCount =
            static_cast<int16_t>(Page::countWrappedLines(renderer, fontId, body, width, textLayout));
      }
      return footnoteBodyEntries[i].cachedLineCount;
    }
  }
  return 0;
}

void ChapterHtmlSlimParser::addLineToPage(std::unique_ptr<TextBlock> line, const uint32_t visibleOffset) {
  // Spacing (the insets) lives on the ParsedText that produced this line, not on the line: a
  // TextBlock keeps only its render slice (RenderStyle), because by the time a line is resident
  // its spacing has been baked into its xpos / y here. The only caller is the processLine
  // callback of currentTextBlock->layoutAndExtractLines (makePages), so this is the style the
  // line was laid out from; the table grid lays its cells out through its own sink and never
  // reaches here.
  static const BlockStyle kNoBlockStyle;
  const BlockStyle& lineStyle = currentTextBlock ? currentTextBlock->getBlockStyle() : kNoBlockStyle;
  const int metricsFontId = lineMetricsFontId(lineStyle);
  const int textLineHeight = renderer.getLineHeight(metricsFontId, lineCompression);
  // Inline images on this line. They sit on the text baseline, as CSS places an inline image
  // by default; one taller than the font's ascent pushes the line's text down by the excess,
  // so the line grows upwards-in-effect and nothing overlaps the line above.
  static const std::vector<ParsedText::InlineImagePlacement> kNoLineImages;
  const auto& lineImages =
      (currentTextBlock && !pendingInlineImages.empty()) ? currentTextBlock->currentLineImages() : kNoLineImages;
  int imageRise = 0;
  if (!lineImages.empty()) {
    const int ascender = renderer.getFontAscenderSize(metricsFontId);
    for (const auto& image : lineImages) imageRise = std::max(imageRise, static_cast<int>(image.height) - ascender);
  }
  const int lineHeight = textLineHeight + imageRise;
  // Spacing below the font's own line height (0% / +10% on most fonts) lets glyphs reach past
  // the line's step: fit and frame the full glyphs, so the last line never crosses the
  // bottom of the page or of a box.
  const int contentHeight = lineHeight + std::max(0, renderer.getLineHeight(metricsFontId) - textLineHeight);

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  }

  // Compute word total including this line to know which pending footnotes arrive with it.
  // Inline images were counted as words when footnote references recorded their position.
  const int newWordTotal = wordsExtractedInBlock + line->wordCount() + static_cast<int>(lineImages.size());

  // Reserve space for footnotes already on the page PLUS any pending footnotes that will
  // be assigned by this line. This ensures the reference line itself is never placed where
  // it would overlap its own footnote block — if it doesn't fit, a page break fires first
  // and both the reference and its footnote land together on the next page.
  // Use the same effective width and bottom padding as renderFootnotes so the reservation matches.
  int footnoteBlockH = 0;
  bool forceBreakForAnchorAlignment = false;
  if (footnoteDisplayOnPage) {
    const int footnoteLineH = renderer.getLineHeight(fontId);
    int existingLines = 0;
    int deferredLines = 0;
    int pendingLines = 0;
    bool hasNewPending = false;
    for (const auto& fn : currentPage->footnotes) {
      if (!fn.hasText()) continue;
      existingLines += Page::countWrappedLines(renderer, fontId, fn.text.get(), viewportWidth, textLayout);
    }
    for (const auto& fn : deferredFootnotes) {
      if (!fn.text || fn.text[0] == '\0') continue;
      deferredLines += Page::countWrappedLines(renderer, fontId, fn.text, viewportWidth, textLayout);
    }
    for (const auto& [idx, entry] : pendingFootnotes) {
      if (idx > newWordTotal) break;
      const int lines = lookupFootnoteLineCount(entry.href, viewportWidth);
      if (lines > 0) pendingLines += lines;
      if (idx > wordsExtractedInBlock) hasNewPending = true;
    }
    const int totalFnLines = existingLines + deferredLines + pendingLines;
    footnoteBlockH = totalFnLines > 0 ? 4 + totalFnLines * footnoteLineH + footnoteLineH / 2 : 0;
    const int maxFnLinesForCap = (viewportHeight / 2 - 4) / footnoteLineH;
    const int maxFootnoteBlockH = 4 + maxFnLinesForCap * footnoteLineH + footnoteLineH / 2;
    if (footnoteBlockH > maxFootnoteBlockH) footnoteBlockH = maxFootnoteBlockH;
    // Keep anchor and body on the same page: if footnote area is already full of carry-over,
    // defer this line (and its anchor) along with its body to the next page.
    if (hasNewPending && existingLines + deferredLines >= maxFnLinesForCap) {
      forceBreakForAnchorAlignment = true;
    }
  }
  const int effectiveViewportH = viewportHeight - footnoteBlockH;

  if (currentPageNextY + contentHeight > effectiveViewportH || forceBreakForAnchorAlignment) {
    const size_t carry = forceBreakForAnchorAlignment ? 0 : linesToCarry();
    if (carry > 0) {
      breakPageCarryingLines(carry);
      if (!currentPage) return;
    } else {
      // Nothing on the page claimed an offset yet: it ends where this line begins.
      setCurrentPageVisibleOffset(visibleOffset);
      completeCurrentPage();
      currentPage.reset(new (std::nothrow) Page());
      currentPageNextY = 0;
      previousBlockBottomMargin = 0;
    }
  }
  setCurrentPageVisibleOffset(visibleOffset);

  // Track cumulative words to assign footnotes to the page containing their anchor
  wordsExtractedInBlock = newWordTotal;
  const int footnoteLineH = renderer.getLineHeight(fontId);
  const int maxFnLines = (viewportHeight / 2 - 4) / footnoteLineH;

  auto deferFootnote = [&](const char* number, const char* href, const char* text) {
    FootnoteRef ref;
    strncpy(ref.number, number, sizeof(ref.number) - 1);
    strncpy(ref.href, href, sizeof(ref.href) - 1);
    ref.text = text;
    deferredFootnotes.push_back(ref);
  };

  // Fit as much of a footnote body onto the current page as its footnote area holds,
  // and push the rest to the next page. `text` points into the pool-resident body, so
  // the remainder resumes at the exact byte the copied part stopped at — a body that
  // spans several pages loses nothing at the seams. The page's own copy is right-sized
  // to that slice, so what a page carries is what it shows.
  auto fitOrDeferFootnote = [&](const char* number, const char* href, const char* text) {
    if (!footnoteDisplayOnPage || !text || text[0] == '\0') {
      currentPage->addFootnote(number, href, text);
      return;
    }
    int currentFnLines = 0;
    for (const auto& fn : currentPage->footnotes) {
      if (!fn.hasText()) continue;
      currentFnLines += Page::countWrappedLines(renderer, fontId, fn.text.get(), viewportWidth, textLayout);
    }
    const int availableLines = maxFnLines - currentFnLines;
    if (availableLines <= 0) {
      deferFootnote(number, href, text);
      return;
    }

    const size_t textLen = strlen(text);
    const int textLines = Page::countWrappedLines(renderer, fontId, text, viewportWidth, textLayout);
    size_t splitAt = textLen;
    if (textLines > availableLines) {
      splitAt = Page::splitWrappedAtLine(renderer, fontId, text, availableLines, viewportWidth, textLayout);
    }
    // Guard rail only: the line cap decides the split in practice, but a pathological
    // body (no spaces, or one the pre-scan let run long) must not produce an entry
    // beyond what deserialize will accept. Back off to a word boundary rather than
    // cutting a word — or a UTF-8 sequence — in half.
    if (splitAt > MAX_FOOTNOTE_TEXT_BYTES) splitAt = lastBreakAtOrBefore(text, MAX_FOOTNOTE_TEXT_BYTES);
    if (splitAt == 0) splitAt = std::min(textLen, MAX_FOOTNOTE_TEXT_BYTES);  // no break found: never stall

    currentPage->addFootnote(number, href, text, splitAt);
    if (splitAt >= textLen) return;

    const char* remainder = text + splitAt;
    while (*remainder == ' ') remainder++;
    if (*remainder != '\0') deferFootnote(number, href, remainder);
  };

  // Process any deferred footnotes from the previous page first (they wrap before new ones)
  std::vector<FootnoteRef> carryOver;
  carryOver.swap(deferredFootnotes);
  for (const auto& fn : carryOver) {
    fitOrDeferFootnote(fn.number, fn.href, fn.text);
  }

  auto footnoteIt = pendingFootnotes.begin();
  while (footnoteIt != pendingFootnotes.end() && footnoteIt->first <= wordsExtractedInBlock) {
    fitOrDeferFootnote(footnoteIt->second.number, footnoteIt->second.href, lookupFootnoteText(footnoteIt->second.href));
    ++footnoteIt;
  }
  pendingFootnotes.erase(pendingFootnotes.begin(), footnoteIt);

  // Apply horizontal left inset (margin + padding) as x position offset
  const int16_t xOffset = lineStyle.leftInset();
  if (!lineImages.empty()) {
    const int baselineY = currentPageNextY + imageRise + renderer.getFontAscenderSize(metricsFontId);
    for (const auto& image : lineImages) {
      const auto it = std::find_if(pendingInlineImages.begin(), pendingInlineImages.end(),
                                   [&image](const PendingInlineImage& pending) { return pending.id == image.id; });
      if (it == pendingInlineImages.end()) {
        LOG_ERR("EHP", "Missing inline image %u", image.id);
        continue;
      }
      auto pageImage = makeUniqueNoThrow<PageImage>(std::move(it->block), static_cast<int16_t>(xOffset + image.x),
                                                    static_cast<int16_t>(baselineY - image.height));
      pendingInlineImages.erase(it);
      if (!pageImage) {
        LOG_ERR("EHP", "Failed to create inline PageImage");
        continue;
      }
      // At the front of the page, not between this line and its neighbours: page elements
      // are otherwise in reading order, and FootnoteMarkers follows an underlined link from
      // one PageLine to the next, treating an image in between as the end of the run.
      currentPage->elements.insert(currentPage->elements.begin(), std::move(pageImage));
    }
  }
  // A line holding nothing but images has no words to draw.
  if (!line->isEmpty()) {
    auto pageLine =
        makeUniqueNoThrow<PageLine>(std::move(line), xOffset, static_cast<int16_t>(currentPageNextY + imageRise));
    if (!pageLine) {
      LOG_ERR("EHP", "Failed to create PageLine");
      return;
    }
    currentPage->elements.push_back(std::move(pageLine));
  }
  noteContent(currentPageNextY, currentPageNextY + contentHeight);
  currentPageNextY += lineHeight;
  if (!lineImages.empty()) paragraphHasInlineImages = true;
  if (paragraphLinesOnPage < UINT8_MAX) paragraphLinesOnPage++;
  recentLineOffsets[recentLineHead] = visibleOffset;
  recentLineHead = static_cast<uint8_t>((recentLineHead + 1) % MAX_CARRIED_LINES);
}

void ChapterHtmlSlimParser::makePages(const bool includeLastLine) {
  if (!currentTextBlock) {
    LOG_ERR("EHP", "!! No text block to make pages for !!");
    return;
  }

  if (!currentPage) {
    currentPage.reset(new (std::nothrow) Page());
    currentPageNextY = 0;
    previousBlockBottomMargin = 0;
  }
  // A new paragraph (not the tail of a soft-flushed one): its lines start counting afresh.
  if (!currentTextBlock->isContinuation()) {
    paragraphLinesOnPage = 0;
    paragraphHasInlineImages = false;
  }

  const int lineHeight = renderer.getLineHeight(fontId, lineCompression);

  // Apply top spacing before the paragraph (stored in pixels).
  //
  // Adjacent siblings COLLAPSE their margins in CSS: the gap between two blocks
  // is max(previous marginBottom, this marginTop), never their sum. This used to
  // add both, which doubled the gap for the extremely common `p { margin: 1em 0 }`
  // -- and with the Paragraph Spacing setting on top that put roughly two and a
  // half line heights between every paragraph. On a ~27-line portrait page that
  // reads as merely loose; on a ~15-line landscape page the gaps dominate the
  // screen, which is where it was first noticed.
  //
  // The previous block's marginBottom is already in currentPageNextY, so add only
  // what this block's marginTop asks for beyond it. Doing it as an excess rather
  // than deferring the bottom margin keeps the page-break behaviour identical:
  // a gap that overruns the page is still discarded by the reset in
  // addLineToPage(), exactly as before.
  //
  // Padding never collapses in CSS, so it stays a plain addition.
  //
  // Once per paragraph: a long paragraph reaches here several times (soft flushes,
  // then the finalising call), and only the pass that emits its opening line may add
  // the top spacing. Re-adding it on a later pass opened a gap mid-paragraph. The
  // block itself knows whether its opening line is gone; wordsExtractedInBlock cannot
  // be used for this, it is not reset when an emptied block is reused.
  const BlockStyle& blockStyle = currentTextBlock->getBlockStyle();
  bool topSpacingPending = !currentTextBlock->isContinuation();
  const auto applyTopSpacing = [this, &blockStyle, &topSpacingPending] {
    topSpacingPending = false;
    const int16_t collapsedTopMargin =
        static_cast<int16_t>(std::max(0, blockStyle.marginTop - previousBlockBottomMargin));
    previousBlockBottomMargin = 0;
    if (collapsedTopMargin > 0) {
      currentPageNextY += collapsedTopMargin;
    }
    if (blockStyle.paddingTop > 0) {
      currentPageNextY += blockStyle.paddingTop;
    }
  };
  // A finalising pass applies it up front, exactly as before (an empty block still
  // contributes its spacing). A soft flush waits for a line to actually come out, so a
  // flush that extracts nothing cannot charge the spacing twice.
  if (topSpacingPending && includeLastLine) applyTopSpacing();

  // Calculate effective width accounting for horizontal margins/padding
  const int horizontalInset = blockStyle.totalHorizontalInset();
  const uint16_t effectiveWidth =
      (horizontalInset < viewportWidth) ? static_cast<uint16_t>(viewportWidth - horizontalInset) : viewportWidth;

  currentTextBlock->layoutAndExtractLines(
      renderer, fontId, effectiveWidth,
      [this, &topSpacingPending, &applyTopSpacing](std::unique_ptr<TextBlock> textBlock, const uint32_t offset) {
        if (topSpacingPending) applyTopSpacing();
        addLineToPage(std::move(textBlock), offset);
      },
      includeLastLine, /*preserveSource=*/false, textLayout);

  // Bottom spacing, the footnote fallback and paragraph spacing belong to the END of the
  // paragraph: a soft flush leaves the block open, with its last line still to come.
  if (!includeLastLine) {
    return;
  }

  // Fallback: transfer any remaining pending footnotes to current page.
  // Normally addLineToPage handles this via word-index tracking, but this catches
  // edge cases where a footnote's word index equals the exact block size.
  if (!pendingFootnotes.empty() && currentPage) {
    for (const auto& [idx, fn] : pendingFootnotes) {
      currentPage->addFootnote(fn.number, fn.href);
    }
    pendingFootnotes.clear();
  }

  // Apply bottom spacing after the paragraph (stored in pixels). Remembered as
  // well as applied, so the next block collapses its top margin against it.
  if (blockStyle.marginBottom > 0) {
    currentPageNextY += blockStyle.marginBottom;
    previousBlockBottomMargin = blockStyle.marginBottom;
  }
  if (blockStyle.paddingBottom > 0) {
    currentPageNextY += blockStyle.paddingBottom;
  }

  // Extra paragraph spacing if enabled (default behavior). Not between the lines of one
  // preformatted block (see preLineBreak).
  if (extraParagraphSpacing && !suppressParagraphSpacing) {
    currentPageNextY += lineHeight / 2;
  }

  // CSS page-break-after on the element this paragraph closes.
  if (blockStyle.pageBreakAfter) {
    currentTextBlock->getBlockStyle().pageBreakAfter = false;
    if (currentPage && !currentPage->elements.empty()) {
      completeCurrentPage();
      currentPage.reset(new (std::nothrow) Page());
      currentPageNextY = 0;
      previousBlockBottomMargin = 0;
    }
  }
}

// ---------------------------------------------------------------------------
// Table grid (ported from witchhunt-reader, adapted: no in-cell images yet, lineStep stored
// in the fragment, paragraph fallback routed through makePages()).
// ---------------------------------------------------------------------------

bool ChapterHtmlSlimParser::heapAllowsTableRowLayout() const {
  const uint32_t freeHeap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  const uint32_t contig = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_DEFAULT);
  const bool ok = freeHeap >= TABLE_MIN_FREE_HEAP && contig >= TABLE_MIN_CONTIG_HEAP;
  if (!ok) {
    LOG_DBG("EHP", "Table row layout skipped (%u free, %u contig); row -> paragraphs", static_cast<unsigned>(freeHeap),
            static_cast<unsigned>(contig));
  }
  return ok;
}

bool ChapterHtmlSlimParser::ensurePage() {
  if (currentPage) return true;
  currentPage.reset(new (std::nothrow) Page());
  currentPageNextY = 0;
  previousBlockBottomMargin = 0;
  if (!currentPage) LOG_ERR("EHP", "OOM: page for table");
  return currentPage != nullptr;
}

// Every table page break goes through here so completedPageCount stays in step with the LUT.
void ChapterHtmlSlimParser::breakPage() {
  if (currentPage) {
    completeCurrentPage();
  }
  ensurePage();
}

void ChapterHtmlSlimParser::recordPendingAnchor() {
  if (pendingAnchorId.empty()) return;
  recordAnchor(pendingAnchorId.data(), pendingAnchorId.size(), static_cast<uint16_t>(completedPageCount));
  pendingAnchorId.clear();
}

void ChapterHtmlSlimParser::recordAnchor(const char* id, const size_t idLen, const uint16_t page) {
  if (anchorSpill) {
    // The section file's anchor record: writeString (uint32 length + bytes) then the page.
    const auto len = static_cast<uint32_t>(idLen);
    anchorSpill->write(&len, sizeof(len));
    anchorSpill->write(id, idLen);
    anchorSpill->write(&page, sizeof(page));
  } else {
    anchorData.push_back({std::string(id, idLen), page});
  }
  anchorCount_++;
}

bool ChapterHtmlSlimParser::finishAnchorSpill() {
  if (!anchorSpill) return true;
  const bool ok = anchorSpill->flush();
  closeAnchorSpill();
  return ok;
}

void ChapterHtmlSlimParser::closeAnchorSpill() {
  anchorSpill.reset();  // the writer flushes on destruction; it must go before the file
  if (anchorSpillFile) anchorSpillFile.close();
}

// A footnote ref inside a grid cell never reaches addLineToPage (the only place that assigns
// refs to a page by word index), so hand it to the page its row landed on. No body text: the
// grid reserved no footnote area, so an on-page body would overlap the table. This is the same
// fallback makePages() uses for refs it could not place.
void ChapterHtmlSlimParser::attachPendingFootnotesToPage() {
  if (pendingFootnotes.empty() || !currentPage) return;
  for (const auto& [idx, fn] : pendingFootnotes) currentPage->addFootnote(fn.number, fn.href);
  pendingFootnotes.clear();
}

// Same truncation as addLineToPage(), so a cell line steps exactly like a body line.
int ChapterHtmlSlimParser::tableLineStep() const {
  return std::max(1, renderer.getLineHeight(fontId, lineCompression));
}

std::unique_ptr<ParsedText> ChapterHtmlSlimParser::newCellText() const {
  // No paragraph spacing and no hyphenation, so the word stream is identical between the grid
  // and the paragraph fallback. Bionic follows the book (ours is applied at line-extract time).
  return std::unique_ptr<ParsedText>(new (std::nothrow)
                                         ParsedText(false, false, gridCellBlockStyle(), bionicReadingEnabled));
}

void ChapterHtmlSlimParser::commitPendingRow() {
  if (!currentTable) return;
  auto& t = *currentTable;
  if (t.degraded || t.rowDegraded) {
    t.pendingRow.cells.clear();
    t.pendingRowBytes = 0;
    return;
  }
  if (t.pendingRow.cells.empty()) return;
  if (t.rowOverflowed) {
    degradeRow("column overflow");
    return;
  }

  // The column count only widens as rows arrive; a narrower row is padded.
  const uint8_t columnCount = std::max(t.columnCount, t.pendingRow.effectiveCols);
  if (columnCount == 0 || columnCount > MAX_TABLE_COLS) {
    degradeRow("column count out of range");
    return;
  }
  const uint16_t colWidth = t.contentWidth / columnCount;
  const uint16_t innerColWidth =
      (colWidth > 2 * TABLE_CELL_PADDING) ? static_cast<uint16_t>(colWidth - 2 * TABLE_CELL_PADDING) : 0;
  if (innerColWidth < MIN_COL_INNER_WIDTH) {
    degradeRow("columns too narrow");
    return;
  }
  if (!heapAllowsTableRowLayout()) {
    degradeRow("low heap at row layout");
    return;
  }

  LayoutRow lr;
  if (!layoutTableRow(t.pendingRow, columnCount, lr)) {
    degradeRow("row cannot be a grid row");
    return;
  }
  t.columnCount = columnCount;

  if (!t.repeatHeaderResolved) {
    t.repeatHeaderResolved = true;
    if (lr.isHeaderRow && lr.height <= viewportHeight / 3) {
      // Keep the BUFFERED row (moved, not copied) and re-lay it out per continuation fragment,
      // so every fragment owns its own lines. preserveSource keeps its words intact.
      auto header = std::unique_ptr<BufferedTableRow>(new (std::nothrow) BufferedTableRow(std::move(t.pendingRow)));
      if (header) {
        t.repeatHeader = std::move(header);
        t.repeatHeaderHeight = lr.height;
        // The move took the row's storage; restore the capacity currentTableCell relies on
        // (a reallocating emplace_back would leave it dangling).
        t.pendingRow.cells.reserve(MAX_TABLE_COLS + 1);
      }
    }
  }

  if (!ensurePage()) return;
  if (!t.packer.rows.empty() && lr.renderCols != t.packer.cols) flushTableFragment(t.packer);
  if (t.packer.cols == 0) t.packer.cols = lr.renderCols;

  const uint16_t rowContrib = t.packer.hasBorder ? static_cast<uint16_t>(lr.height + 1) : lr.height;
  const bool repeatHeaderHere = t.repeatHeader && !lr.isHeaderRow && t.repeatHeaderHeight > 0;
  const uint16_t headerContrib =
      repeatHeaderHere ? (t.packer.hasBorder ? static_cast<uint16_t>(t.repeatHeaderHeight + 1) : t.repeatHeaderHeight)
                       : 0;

  if (!t.packer.rows.empty() &&
      (t.packer.rows.size() >= MAX_TABLE_ROWS || currentPageNextY + t.packer.height + rowContrib > viewportHeight)) {
    flushTableFragment(t.packer);
    t.packer.cols = lr.renderCols;
  }
  // Don't open a fragment in the last few pixels of a page (it would arrive as a 1-row box).
  if (t.packer.rows.empty() && currentPageNextY > 0 && currentPageNextY + headerContrib + rowContrib > viewportHeight) {
    breakPage();
    if (!currentPage) return;
  }
  if (t.packer.rows.empty()) {
    // The fragment starts at its first own row; a repeated header is not new content.
    t.packer.visibleOffset = lr.visibleOffset != UINT32_MAX ? lr.visibleOffset : visibleTextOffset;
  }
  if (repeatHeaderHere && t.packer.rows.empty()) {
    LayoutRow hdrLayout;
    if (layoutTableRow(*t.repeatHeader, columnCount, hdrLayout) && hdrLayout.renderCols == lr.renderCols) {
      TableRow hdr;
      hdr.isHeaderRow = hdrLayout.isHeaderRow;
      hdr.height = hdrLayout.height;
      hdr.cells = std::move(hdrLayout.cells);
      t.packer.rows.push_back(std::move(hdr));
      t.packer.height += headerContrib;
    }
  }

  TableRow tr;
  tr.isHeaderRow = lr.isHeaderRow;
  tr.height = lr.height;
  tr.cells = std::move(lr.cells);
  t.packer.rows.push_back(std::move(tr));
  t.packer.height += rowContrib;

  recordPendingAnchor();
  attachPendingFootnotesToPage();

  t.pendingRow.cells.clear();  // capacity kept: reused by the next <tr> (alloc-once)
  t.pendingRowBytes = 0;
}

bool ChapterHtmlSlimParser::layoutTableRow(BufferedTableRow& bufRow, const uint8_t columnCount, LayoutRow& out) {
  const uint16_t colWidth = currentTable->contentWidth / columnCount;
  const int lineStep = tableLineStep();
  out.cells.clear();
  out.visibleOffset = UINT32_MAX;
  out.isHeaderRow = bufRow.isHeaderRow;
  out.renderCols = columnCount;
  out.cells.reserve(columnCount);  // spans sum to columnCount after padding
  uint16_t maxContentHeight = 0;
  uint8_t col = 0;
  for (auto& bufCell : bufRow.cells) {
    TableCell cell;
    cell.isHeader = bufCell.isHeader;
    const uint8_t span = bufCell.colSpan ? bufCell.colSpan : 1;
    if (col + span > columnCount) {
      LOG_DBG("EHP", "Table row spans past its %u columns - paragraphs", static_cast<unsigned>(columnCount));
      return false;
    }
    cell.colSpan = span;
    const uint16_t renderColWidth = static_cast<uint16_t>(span * colWidth);
    const uint16_t renderInnerWidth =
        (renderColWidth > 2 * TABLE_CELL_PADDING) ? static_cast<uint16_t>(renderColWidth - 2 * TABLE_CELL_PADDING) : 0;
    col = static_cast<uint8_t>(col + span);

    if (bufCell.text && !bufCell.text->isEmpty()) {
      // Everything the callback touches behind ONE reference: small enough for std::function's
      // inline storage (no heap).
      struct CellSink {
        TableCell& cell;
        LayoutRow& row;
        size_t producedLines;
      } sink{cell, out, 0};
      bufCell.text->layoutAndExtractLines(
          renderer, fontId, renderInnerWidth,
          [&sink](std::unique_ptr<TextBlock> tb, const uint32_t offset) {
            ++sink.producedLines;  // count past the cap: the overflow is the signal
            if (offset < sink.row.visibleOffset) sink.row.visibleOffset = offset;
            if (sink.cell.lines.size() < MAX_CELL_LINES) sink.cell.lines.push_back(std::move(tb));
          },
          /*includeLastLine=*/true, /*preserveSource=*/true, textLayout);
      // Never truncate (that silently deleted words in witchhunt): the source is intact thanks
      // to preserveSource, so the caller can still emit it as paragraphs.
      const size_t producedLines = sink.producedLines;
      if (producedLines > MAX_CELL_LINES) {
        LOG_DBG("EHP", "Table cell needs %u lines (max %u) - paragraphs", static_cast<unsigned>(producedLines),
                static_cast<unsigned>(MAX_CELL_LINES));
        return false;
      }
    }
    const uint16_t contentHeight = static_cast<uint16_t>(cell.lines.size() * lineStep);
    if (contentHeight + 2 * TABLE_CELL_PADDING > viewportHeight) {
      LOG_DBG("EHP", "Table cell %u px > viewport %u - paragraphs", static_cast<unsigned>(contentHeight),
              static_cast<unsigned>(viewportHeight));
      return false;
    }
    if (contentHeight > maxContentHeight) maxContentHeight = contentHeight;
    out.cells.push_back(std::move(cell));
  }
  while (col < columnCount) {  // pad a short row so spans always sum to columnCount
    out.cells.emplace_back();
    ++col;
  }
  if (maxContentHeight == 0) maxContentHeight = static_cast<uint16_t>(lineStep);
  out.height = static_cast<uint16_t>(maxContentHeight + 2 * TABLE_CELL_PADDING);
  return true;
}

void ChapterHtmlSlimParser::flushTableFragment(TableFragmentPacker& packer) {
  if (packer.rows.empty()) return;
  // Bordered: separators (+1/row) are already in packer.height; +1 for the bottom border.
  const uint16_t fragTotalHeight = packer.hasBorder ? static_cast<uint16_t>(packer.height + 1) : packer.height;
  if (currentPageNextY > 0 && currentPageNextY + fragTotalHeight > viewportHeight) breakPage();
  if (ensurePage()) {
    auto fragment = makeUniqueNoThrow<PageTableFragment>(packer.cols, static_cast<uint16_t>(tableLineStep()),
                                                         packer.totalWidth, fragTotalHeight, std::move(packer.rows),
                                                         packer.xInset, currentPageNextY, packer.hasBorder);
    if (fragment) {
      currentPage->elements.push_back(std::move(fragment));
      setCurrentPageVisibleOffset(packer.visibleOffset);
      noteContent(currentPageNextY, currentPageNextY + fragTotalHeight);
      currentPageNextY += fragTotalHeight;
      previousBlockBottomMargin = 0;  // nothing collapses across a table
    } else {
      LOG_ERR("EHP", "Dropping table fragment: allocation failed");
    }
  }
  packer.rows.clear();
  packer.height = 0;
  packer.cols = 0;
}

// Paragraph fallback. Runs the cell through makePages() (by swapping it in as the current
// block) so margins, footnotes and paragraph spacing behave exactly as for a <p>.
void ChapterHtmlSlimParser::emitCellAsParagraph(BufferedTableCell& cell) {
  std::unique_ptr<ParsedText> text = std::move(cell.text);  // released on return either way
  if (!text || text->isEmpty()) return;
  if (currentTextBlock && !currentTextBlock->isEmpty()) makePages();  // the cell lands after it
  BlockStyle bs;
  bs.textAlignDefined = true;
  bs.alignment = (paragraphAlignment == static_cast<uint8_t>(CssTextAlign::None))
                     ? CssTextAlign::Justify
                     : static_cast<CssTextAlign>(paragraphAlignment);
  bs.textIndentDefined = true;  // no em-space indent on a flattened cell
  text->setBlockStyle(bs);
  std::unique_ptr<ParsedText> outer = std::move(currentTextBlock);
  currentTextBlock = std::move(text);
  wordsExtractedInBlock = 0;
  makePages();
  currentTextBlock = std::move(outer);
  wordsExtractedInBlock = 0;
}

void ChapterHtmlSlimParser::emitRowAsParagraphs(BufferedTableRow& row) {
  for (auto& cell : row.cells) emitCellAsParagraph(cell);
}

void ChapterHtmlSlimParser::degradeRow(const char* reason) {
  if (!currentTable) return;
  auto& t = *currentTable;
  if (t.rowDegraded) return;
  LOG_DBG("EHP", "Table row degraded to paragraphs (%s): %u cell(s), %u byte(s)", reason,
          static_cast<unsigned>(t.pendingRow.cells.size()), static_cast<unsigned>(t.pendingRowBytes));
  flushTableFragment(t.packer);  // packed rows come BEFORE these paragraphs
  t.rowDegraded = true;
  t.pendingRowBytes = 0;
  emitRowAsParagraphs(t.pendingRow);
  t.pendingRow.cells.clear();
  currentTableCell = nullptr;  // only reached with no cell open; mid-cell goes via degradeRowAtOpenCell
}

void ChapterHtmlSlimParser::degradeTable(const char* reason) {
  if (!currentTable) return;
  degradeRow(reason);
  currentTable->degraded = true;
}

void ChapterHtmlSlimParser::degradeRowAtOpenCell(const char* reason) {
  if (!currentTable || currentTable->rowDegraded || currentTable->degraded || !currentTableCell) return;
  auto& t = *currentTable;
  if (t.pendingRow.cells.empty()) return;
  // degradeRow() would destroy the cell still being filled: lift it out, degrade the rest,
  // emit the open cell's words so far, and hand it back EMPTY so parsing continues into it.
  BufferedTableCell open = std::move(t.pendingRow.cells.back());
  t.pendingRow.cells.pop_back();
  currentTableCell = nullptr;
  degradeRow(reason);
  emitCellAsParagraph(open);  // moves the text out
  open.text = newCellText();  // null on OOM: later words fall through to currentTextBlock
  t.pendingRow.cells.push_back(std::move(open));
  t.pendingRow.effectiveCols = 0;
  currentTableCell = &t.pendingRow.cells.back();
}

void ChapterHtmlSlimParser::streamClosedCell(BufferedTableRow& row) {
  if (row.cells.empty()) return;
  emitCellAsParagraph(row.cells.back());
  row.cells.pop_back();  // fully consumed; degraded rows never accumulate
}
