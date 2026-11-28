#include "ParsedText.h"

#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#include "InlineImageToken.h"
#include "hyphenation/HyphenationCommon.h"
#include "hyphenation/Hyphenator.h"

constexpr int MAX_COST = std::numeric_limits<int>::max();

namespace {

// Returns true if a Unicode codepoint is a letter for bionic-reading purposes.
// Apostrophe and smart quotes are included (common in contractions).
// Digits and punctuation are excluded so trailing commas/periods stay unbolded.
static bool isBionicWordChar(const uint32_t cp) {
  if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z')) return true;
  if (cp == '\'' || cp == 0x2018u || cp == 0x2019u) return true;  // apostrophe + smart quotes
  return cp >= 0x00C0u;                                           // accented Latin and non-Latin scripts
}

// Soft hyphen byte pattern used throughout EPUBs (UTF-8 for U+00AD).
constexpr char SOFT_HYPHEN_UTF8[] = "\xC2\xAD";
constexpr size_t SOFT_HYPHEN_BYTES = 2;

// Returns the first rendered codepoint of a word (skipping leading soft hyphens).
uint32_t firstCodepoint(const std::string& word) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.c_str());
  while (true) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    if (cp == 0) return 0;
    if (cp != 0x00AD) return cp;  // skip soft hyphens
  }
}

// Returns the last codepoint of a word by scanning backward for the start of the last UTF-8 sequence.
uint32_t lastCodepoint(const std::string& word) {
  if (word.empty()) return 0;
  // UTF-8 continuation bytes start with 10xxxxxx; scan backward to find the leading byte.
  size_t i = word.size() - 1;
  while (i > 0 && (static_cast<uint8_t>(word[i]) & 0xC0) == 0x80) {
    --i;
  }
  const auto* ptr = reinterpret_cast<const unsigned char*>(word.c_str() + i);
  return utf8NextCodepoint(&ptr);
}

bool containsSoftHyphen(const std::string& word) { return word.find(SOFT_HYPHEN_UTF8) != std::string::npos; }

// A visible hyphen or dash a line may break after. A soft hyphen only shows when its
// conditional break is taken, and U+2011 exists to forbid a break.
bool allowsBreakAfterExplicitHyphen(const uint32_t cp) {
  constexpr uint32_t NON_BREAKING_HYPHEN_CP = 0x2011;
  return isExplicitHyphen(cp) && !isSoftHyphen(cp) && cp != NON_BREAKING_HYPHEN_CP;
}

bool endsWithBreakableHyphen(const std::string& token) {
  return !token.empty() && allowsBreakAfterExplicitHyphen(lastCodepoint(token));
}

// Removes every soft hyphen in-place so rendered glyphs match measured widths.
void stripSoftHyphensInPlace(std::string& word) {
  size_t pos = 0;
  while ((pos = word.find(SOFT_HYPHEN_UTF8, pos)) != std::string::npos) {
    word.erase(pos, SOFT_HYPHEN_BYTES);
  }
}

// Returns the advance width for a word while ignoring soft hyphen glyphs and optionally appending a visible hyphen.
// Uses advance width (sum of glyph advances + kerning) rather than bounding box width so that italic glyph overhangs
// don't inflate inter-word spacing.
//
// `layout` carries the user's spacing controls: letter spacing is applied inside the word, and
// a lone " " token (a non-breaking space kept as its own word) is a word gap, so it scales
// with word spacing like every other gap.
uint16_t measureWordWidth(const GfxRenderer& renderer, const int fontId, const std::string& word,
                          const EpdFontFamily::Style style, const TextLayoutOptions& layout,
                          const bool appendHyphen = false) {
  // An inline image is as wide as it is drawn; no font is involved.
  if (uint16_t id, width, height; parseInlineImageToken(word, id, width, height)) {
    return width;
  }
  if (word.size() == 1 && word[0] == ' ' && !appendHyphen) {
    return static_cast<uint16_t>(std::max(0, layout.scaleSpace(renderer.getSpaceWidth(fontId, style))));
  }
  const int8_t tracking = layout.characterSpacing;
  const bool hasSoftHyphen = containsSoftHyphen(word);
  if (!hasSoftHyphen && !appendHyphen) {
    return static_cast<uint16_t>(std::max(0, renderer.getTextAdvanceX(fontId, word.c_str(), style, tracking)));
  }

  std::string sanitized = word;
  if (hasSoftHyphen) {
    stripSoftHyphensInPlace(sanitized);
  }
  if (appendHyphen) {
    sanitized.push_back('-');
  }
  return static_cast<uint16_t>(std::max(0, renderer.getTextAdvanceX(fontId, sanitized.c_str(), style, tracking)));
}

// measureWordWidth for the first `bytes` of `word` (a hyphenation candidate), the prefix built in
// `scratch`: a caller measuring several prefixes of one word reuses it, so no allocation per
// prefix (witchhunt-reader 6811a3022). The same bytes measureWordWidth(word.substr(0, bytes))
// would measure, so the widths are identical.
uint16_t measureWordPrefixWidth(const GfxRenderer& renderer, const int fontId, const std::string& word,
                                const size_t bytes, const EpdFontFamily::Style style, const TextLayoutOptions& layout,
                                const bool appendHyphen, std::string& scratch) {
  scratch.assign(word, 0, bytes);
  return measureWordWidth(renderer, fontId, scratch, style, layout, appendHyphen);
}

// The inter-word advances a layout pass has already asked for (witchhunt-reader 126bb9639, in a
// shape that stays inside ParsedText). GfxRenderer::getSpaceAdvance looks up the font, the space
// glyph and its kerning with both neighbours every time, and the line breaker, the force-split
// check and every extracted line ask for the same gaps again: 7% of a Latin chapter's build on
// the X3 in witchhunt's profile. The answer is a pure function of (font, style, left, right)
// while the font set holds still, so remembering it is exact. Direct-mapped, 128 entries of
// 8 B (1 KB static DRAM), cleared at every layoutAndExtractLines() so a font reloaded between
// passes is never read stale; neighbours past U+07FF (CJK, which rarely has spaces) and a font
// change bypass or clear it.
class SpaceAdvanceMemo {
 public:
  void clear() {
    for (Entry& e : entries_) e.key = 0;
  }

  int advance(const GfxRenderer& renderer, const int fontId, const EpdFontFamily::Style style, const uint32_t leftCp,
              const uint32_t rightCp) {
    if (leftCp >= 0x800 || rightCp >= 0x800) return renderer.getSpaceAdvance(fontId, leftCp, rightCp, style);
    if (fontId != fontId_) {
      clear();
      fontId_ = fontId;
    }
    // Never 0 (bit 31 set), so an empty slot never matches.
    const uint32_t key =
        (1u << 31) | (static_cast<uint32_t>(static_cast<uint8_t>(style)) << 22) | (leftCp << 11) | rightCp;
    Entry& e = entries_[(key * 2654435761u) >> (32 - kIndexBits)];
    if (e.key != key) {
      e.key = key;
      e.advance = static_cast<int16_t>(renderer.getSpaceAdvance(fontId, leftCp, rightCp, style));
    }
    return e.advance;
  }

 private:
  struct Entry {
    uint32_t key = 0;
    int16_t advance = 0;
  };
  static constexpr unsigned kIndexBits = 7;
  Entry entries_[1u << kIndexBits];
  int fontId_ = -1;
};
SpaceAdvanceMemo spaceAdvanceMemo;

// Natural gap in front of a word that is not first on its line: the (word-spacing scaled)
// space advance, or for a continuation the cross-boundary kerning plus letter spacing.
// The single definition every layout stage uses, so the line breaker and the positioner
// cannot disagree about a line's width.
int gapBetween(const GfxRenderer& renderer, const int fontId, const std::string& left, const std::string& right,
               const EpdFontFamily::Style leftStyle, const bool continues, const TextLayoutOptions& layout) {
  // Beside an inline image there are no glyphs to kern against: glued means touching, and a
  // real word gap is the plain (word-spacing scaled) space.
  if (isInlineImageToken(left) || isInlineImageToken(right)) {
    return continues ? 0 : layout.scaleSpace(renderer.getSpaceWidth(fontId, leftStyle));
  }
  const uint32_t leftCp = lastCodepoint(left);
  const uint32_t rightCp = firstCodepoint(right);
  if (continues) {
    return renderer.getKerning(fontId, leftCp, rightCp, leftStyle, layout.characterSpacing);
  }
  return layout.scaleSpace(spaceAdvanceMemo.advance(renderer, fontId, leftStyle, leftCp, rightCp));
}

// One render fragment of a bionic-split word. Bionic reading stores whole words and expands
// them into these fragments on demand (at width-measure and line-extract time) so the
// long-lived per-paragraph vectors stay half the size. Reproduces the previous
// ParsedText::addBionicWord split exactly: each letter run -> bold prefix + regular suffix,
// each non-letter run -> a single regular fragment.
struct BionicFrag {
  std::string text;
  EpdFontFamily::Style style;
  bool isSuffix;  // true = regular tail that merges back into the preceding bold-prefix word at extract
};

void appendBionicFrags(const std::string& word, const EpdFontFamily::Style baseStyle, std::vector<BionicFrag>& out) {
  const auto* const wordEnd = reinterpret_cast<const unsigned char*>(word.c_str()) + word.size();
  const auto* p = reinterpret_cast<const unsigned char*>(word.c_str());

  while (p < wordEnd) {
    const auto* segStart = p;
    const bool segIsWord = isBionicWordChar(utf8NextCodepoint(&p));
    while (p < wordEnd) {
      const auto* peek = p;
      if (isBionicWordChar(utf8NextCodepoint(&peek)) != segIsWord) break;
      p = peek;
    }

    const size_t segBytes = static_cast<size_t>(p - segStart);
    if (segBytes == 0) break;

    if (!segIsWord) {
      out.push_back({std::string(reinterpret_cast<const char*>(segStart), segBytes), baseStyle, false});
      continue;
    }

    // Count codepoints to compute the bold-prefix length (43%, min 1, cap 9).
    size_t cpCount = 0;
    const auto* cp = segStart;
    while (cp < p) {
      utf8NextCodepoint(&cp);
      ++cpCount;
    }
    const size_t boldCps = std::clamp((cpCount * 43u + 99u) / 100u, size_t{1}, size_t{9});
    const auto* splitAt = segStart;
    for (size_t i = 0; i < boldCps; ++i) utf8NextCodepoint(&splitAt);
    const size_t boldBytes = static_cast<size_t>(splitAt - segStart);

    out.push_back({std::string(reinterpret_cast<const char*>(segStart), boldBytes),
                   static_cast<EpdFontFamily::Style>(baseStyle | EpdFontFamily::BOLD), false});
    if (boldBytes < segBytes) {
      out.push_back(
          {std::string(reinterpret_cast<const char*>(segStart) + boldBytes, segBytes - boldBytes), baseStyle, true});
    }
  }
}

// Composite advance width of a bionic word: sum of its fragments' widths plus the
// inter-fragment kerning that the old per-fragment layout accumulated as gaps. Matches the
// pre-refactor line width so the line-break DP makes identical decisions.
uint16_t measureBionicWordWidth(const GfxRenderer& renderer, const int fontId, const std::string& word,
                                const EpdFontFamily::Style baseStyle, const TextLayoutOptions& layout) {
  std::vector<BionicFrag> frags;
  appendBionicFrags(word, baseStyle, frags);
  if (frags.empty()) return measureWordWidth(renderer, fontId, word, baseStyle, layout);

  int total = 0;
  for (size_t i = 0; i < frags.size(); ++i) {
    total += measureWordWidth(renderer, fontId, frags[i].text, frags[i].style, layout);
    if (i + 1 < frags.size()) {
      total += gapBetween(renderer, fontId, frags[i].text, frags[i + 1].text, frags[i].style, true, layout);
    }
  }
  return static_cast<uint16_t>(std::max(0, total));
}

}  // namespace

// Per-paragraph scratch for extractLine. clear() keeps each vector's capacity, so a paragraph
// pays one allocation per vector instead of ~25-30 grow/free cycles on every line it emits --
// less allocator churn and fragmentation during section builds. Peak is the same as the old
// per-line peak; the buffers just live until layoutAndExtractLines returns.
struct ParsedText::LineScratch {
  std::vector<std::string> ew, outWords;
  std::vector<EpdFontFamily::Style> es, outStyles;
  std::vector<bool> ec, esuf;
  std::vector<uint16_t> eww, outSuffixX;
  std::vector<int16_t> lineXPos, outXPos;
  std::vector<uint8_t> outBoundary;
  std::vector<BionicFrag> frags;

  void reserve(const size_t n) {
    ew.reserve(n);
    es.reserve(n);
    ec.reserve(n);
    esuf.reserve(n);
    eww.reserve(n);
    lineXPos.reserve(n);
    outWords.reserve(n);
    outXPos.reserve(n);
    outStyles.reserve(n);
    outBoundary.reserve(n);
    outSuffixX.reserve(n);
  }
  void clear() {
    ew.clear();
    es.clear();
    ec.clear();
    esuf.clear();
    eww.clear();
    lineXPos.clear();
    outWords.clear();
    outXPos.clear();
    outStyles.clear();
    outBoundary.clear();
    outSuffixX.clear();
  }
};

uint32_t ParsedText::visibleOffsetBaseAt(const size_t wordIndex) const {
  uint32_t base = visibleOffsetBase;
  for (const auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex > wordIndex) break;
    base = rebase.base;
  }
  return base;
}

uint32_t ParsedText::visibleOffsetAt(const size_t wordIndex) const {
  if (wordIndex >= wordVisibleOffsetDeltas.size()) return 0;
  return visibleOffsetBaseAt(wordIndex) + wordVisibleOffsetDeltas[wordIndex];
}

void ParsedText::pushVisibleOffset(const uint32_t offset) {
  uint32_t base = visibleOffsetBase;
  if (wordVisibleOffsetDeltas.empty()) {
    visibleOffsetBase = offset;
    base = offset;
  } else if (!visibleOffsetRebases.empty()) {
    base = visibleOffsetRebases.back().base;
  }

  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    visibleOffsetRebases.push_back({static_cast<uint32_t>(wordVisibleOffsetDeltas.size()), offset});
    base = offset;
  }
  wordVisibleOffsetDeltas.push_back(static_cast<uint16_t>(offset - base));
}

void ParsedText::insertVisibleOffset(const size_t wordIndex, const uint32_t offset) {
  const uint32_t base = wordIndex > 0 ? visibleOffsetBaseAt(wordIndex - 1) : visibleOffsetBase;
  for (auto& rebase : visibleOffsetRebases) {
    if (rebase.wordIndex >= wordIndex) rebase.wordIndex++;
  }

  uint32_t insertionBase = base;
  if (offset < base || offset - base > std::numeric_limits<uint16_t>::max()) {
    const auto rebaseIt = std::find_if(visibleOffsetRebases.begin(), visibleOffsetRebases.end(),
                                       [wordIndex](const auto& rebase) { return rebase.wordIndex > wordIndex; });
    visibleOffsetRebases.insert(rebaseIt, {static_cast<uint32_t>(wordIndex), offset});
    insertionBase = offset;
  }
  wordVisibleOffsetDeltas.insert(wordVisibleOffsetDeltas.begin() + wordIndex,
                                 static_cast<uint16_t>(offset - insertionBase));
}

void ParsedText::eraseVisibleOffsetPrefix(const size_t count) {
  if (count >= wordVisibleOffsetDeltas.size()) {
    wordVisibleOffsetDeltas.clear();
    visibleOffsetRebases.clear();
    visibleOffsetBase = 0;
    return;
  }

  const uint32_t newBase = visibleOffsetBaseAt(count);
  wordVisibleOffsetDeltas.erase(wordVisibleOffsetDeltas.begin(), wordVisibleOffsetDeltas.begin() + count);
  size_t writeIndex = 0;
  for (auto rebase : visibleOffsetRebases) {
    if (rebase.wordIndex <= count) continue;
    rebase.wordIndex -= static_cast<uint32_t>(count);
    visibleOffsetRebases[writeIndex++] = rebase;
  }
  visibleOffsetRebases.resize(writeIndex);
  visibleOffsetBase = newBase;
}

void ParsedText::addWord(std::string word, const EpdFontFamily::Style fontStyle, const bool underline,
                         const bool attachToPrevious, const uint32_t visibleTextOffset) {
  if (word.empty()) return;

  EpdFontFamily::Style combinedStyle = fontStyle;
  if (underline) {
    combinedStyle = static_cast<EpdFontFamily::Style>(combinedStyle | EpdFontFamily::UNDERLINE);
  }

  // Whole words are always stored as-is. Bionic reading no longer splits the word into a
  // bold prefix + regular suffix here (which doubled the per-paragraph vectors and could OOM
  // a large chapter under heap fragmentation). The split is reproduced on demand at layout
  // time via appendBionicFrags(), keeping these long-lived vectors at one entry per word.
  //
  // The one split made here is after an explicit hyphen or dash ("foo—bar" -> "foo—" +
  // "bar"), so a line can end there even with hyphenation off. The tail token is a
  // continuation (no space before it) that breakAllowedBefore() still lets the line breaker
  // stop at, because the token before it ends in a breakable hyphen. A run of dashes stays
  // together, and a dash with nothing in front of it on the line is not a break point.
  const auto* const begin = reinterpret_cast<const unsigned char*>(word.c_str());
  const auto* const end = begin + word.size();
  const auto* p = begin;
  size_t tokenStart = 0;
  bool tokenAttaches = attachToPrevious;
  uint32_t tokenOffset = visibleTextOffset;
  uint32_t tokenCodepoints = 0;
  bool hasLeadingContent = attachToPrevious && !words.empty();
  while (p < end) {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0) break;
    tokenCodepoints++;
    if (!allowsBreakAfterExplicitHyphen(cp)) {
      hasLeadingContent = true;
      continue;
    }
    while (p < end) {
      const auto* next = p;
      if (!allowsBreakAfterExplicitHyphen(utf8NextCodepoint(&next))) break;
      p = next;
      tokenCodepoints++;
    }
    // Never strand closing punctuation at the start of a line ("—”", "—,"): no break when
    // punctuation follows the run. Opening quotes are kept attached too, conservatively.
    const auto* peek = p;
    if (hasLeadingContent && p < end && !isPunctuation(utf8NextCodepoint(&peek))) {
      const size_t cut = static_cast<size_t>(p - begin);
      words.push_back(word.substr(tokenStart, cut - tokenStart));
      wordStyles.push_back(combinedStyle);
      wordContinues.push_back(tokenAttaches);
      pushVisibleOffset(tokenOffset);
      tokenOffset += tokenCodepoints;
      tokenCodepoints = 0;
      tokenStart = cut;
      tokenAttaches = true;
    }
    hasLeadingContent = true;
  }

  if (tokenStart == 0) {
    words.push_back(std::move(word));
  } else {
    words.push_back(word.substr(tokenStart));
  }
  wordStyles.push_back(combinedStyle);
  wordContinues.push_back(tokenAttaches);
  pushVisibleOffset(tokenOffset);
}

// A line may end before word i unless the word attaches to the one before it. The exception
// is a word attached after an explicit hyphen or dash ("foo—" + "bar"): it is glued without a
// space when both share a line, but the break is still allowed.
bool ParsedText::breakAllowedBefore(const size_t i, const std::vector<bool>& continuesVec) const {
  if (i == 0 || i >= continuesVec.size() || !continuesVec[i]) return true;
  return endsWithBreakableHyphen(words[i - 1]);
}

void ParsedText::addInlineImage(const uint16_t id, const uint16_t width, const uint16_t height,
                                const bool attachToPrevious, const uint32_t visibleTextOffset) {
  words.push_back(makeInlineImageToken(id, width, height));
  wordStyles.push_back(EpdFontFamily::REGULAR);
  wordContinues.push_back(attachToPrevious && words.size() > 1);
  pushVisibleOffset(visibleTextOffset);
}

// Returns true if word i should be rendered with bionic bolding: feature on and not already bold.
bool ParsedText::isBionicWord(const size_t i) const {
  return bionicReadingEnabled && (wordStyles[i] & EpdFontFamily::BOLD) == 0 && !isInlineImageToken(words[i]);
}

// Consumes data to minimize memory usage
void ParsedText::layoutAndExtractLines(const GfxRenderer& renderer, const int baseFontId, const uint16_t viewportWidth,
                                       const std::function<void(std::unique_ptr<TextBlock>, uint32_t)>& processLine,
                                       const bool includeLastLine, const bool preserveSource,
                                       const TextLayoutOptions& layoutOptions) {
  if (words.empty()) {
    if (includeLastLine && !preserveSource) firstLineConsumed = false;
    return;
  }
  layout = layoutOptions;
  blockStyle.characterSpacing = layout.characterSpacing;
  // One pass's memory of its inter-word gaps (see SpaceAdvanceMemo): never carried into the
  // next pass, whose fonts may have been reloaded meanwhile.
  spaceAdvanceMemo.clear();

  // Bounded by the caller: only a table cell (<=12KB row budget) sets this; freed on return.
  std::deque<std::string> savedWords;
  std::vector<EpdFontFamily::Style> savedStyles;
  std::vector<bool> savedContinues;
  std::vector<uint16_t> savedOffsetDeltas;
  std::vector<VisibleOffsetRebase> savedOffsetRebases;
  const uint32_t savedOffsetBase = visibleOffsetBase;
  if (preserveSource) {
    savedWords = words;
    savedStyles = wordStyles;
    savedContinues = wordContinues;
    savedOffsetDeltas = wordVisibleOffsetDeltas;
    savedOffsetRebases = visibleOffsetRebases;
  }

  // A block may override the reader font (e.g. <pre> code blocks use monospace). Measure and
  // lay out with the same font TextBlock::render will draw with, otherwise the wrapping math
  // uses the wrong glyph metrics and lines overflow or under-fill. Mirrors TextBlock::render.
  const int fontId = blockStyle.fontOverride != 0 ? blockStyle.fontOverride : baseFontId;

  // Apply fixed transforms before any per-line layout work.
  applyParagraphIndent();

  // Ensure SD card font glyph metrics are loaded before measuring word widths.
  // For flash-based fonts isSdCardFont() returns false and this block is skipped
  // entirely — no heap allocation. For SD card fonts this reads glyph metadata
  // (advanceX only, no bitmaps) for all unique codepoints in this paragraph so
  // that calculateWordWidths() can measure text without on-demand SD I/O.
  if (renderer.isSdCardFont(fontId)) {
    // Reserve upfront so the joined text allocates exactly once. Without this,
    // paragraphs with many words trigger a chain of vector-like reallocations
    // inside std::string during layout — visible in prewarm timings for SD fonts.
    size_t totalSize = hyphenationEnabled ? 1 : 0;
    if (!words.empty()) totalSize += words.size() - 1;  // inter-word spaces
    for (size_t i = 0; i < words.size(); i++) {
      // Small-caps words add their uppercase partners (below): same bytes or fewer, plus a space.
      totalSize += (wordStyles[i] & EpdFontFamily::SMALL_CAPS) ? 2 * words[i].size() + 1 : words[i].size();
    }
    std::string allText;
    allText.reserve(totalSize);
    for (size_t i = 0; i < words.size(); i++) {
      if (i > 0) allText += ' ';
      if (!isInlineImageToken(words[i])) allText += words[i];
    }
    if (hyphenationEnabled) allText += '-';
    // Small caps measure and draw the uppercase partners of their lowercase letters: load
    // those advances too (a few extra bytes on the joined string, only for such words).
    for (size_t i = 0; i < words.size(); i++) {
      if (!(wordStyles[i] & EpdFontFamily::SMALL_CAPS) || isInlineImageToken(words[i])) continue;
      allText += ' ';
      const auto* p = reinterpret_cast<const unsigned char*>(words[i].c_str());
      while (const uint32_t cp = utf8NextCodepoint(&p)) {
        const uint32_t upper = utf8SmallCapsUpper(cp);
        if (upper != 0) utf8AppendCodepoint(allText, upper);
      }
    }

    // Style mask: only ask the SD font to load advances for styles actually
    // used in this paragraph. Style index is the low two bits (regular/bold/
    // italic/bold-italic); the underline bit is irrelevant to advance metrics.
    uint8_t styleMask = 0;
    for (auto s : wordStyles) {
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(s) & 0x03));
    }
    if (styleMask == 0) styleMask = 0x01;  // defensive: regular only
    renderer.ensureSdCardFontReady(fontId, allText.c_str(), styleMask);
  }

  const int pageWidth = viewportWidth;
  auto wordWidths = calculateWordWidths(renderer, fontId);

  std::vector<size_t> lineBreakIndices;
  if (hyphenationEnabled) {
    // Use greedy layout that can split words mid-loop when a hyphenated prefix fits.
    lineBreakIndices = computeHyphenatedLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues);
  } else {
    lineBreakIndices = computeLineBreaks(renderer, fontId, pageWidth, wordWidths, wordContinues);
  }
  const size_t lineCount = includeLastLine ? lineBreakIndices.size() : lineBreakIndices.size() - 1;

  size_t maxLineWords = 0;
  for (size_t i = 0, prev = 0; i < lineCount; prev = lineBreakIndices[i], ++i) {
    maxLineWords = std::max(maxLineWords, lineBreakIndices[i] - prev);
  }
  LineScratch scratch;
  scratch.reserve(bionicReadingEnabled ? maxLineWords * 2 : maxLineWords);  // bionic splits words in two
  for (size_t i = 0; i < lineCount; ++i) {
    linesAfterCurrent =
        includeLastLine ? static_cast<uint16_t>(std::min<size_t>(lineCount - i - 1, 0xFFFE)) : LINES_AFTER_UNKNOWN;
    extractLine(i, pageWidth, wordWidths, wordContinues, lineBreakIndices, processLine, renderer, fontId, scratch);
  }
  linesAfterCurrent = LINES_AFTER_UNKNOWN;
  lineImages.clear();  // only meaningful inside processLine

  if (preserveSource) {
    words = std::move(savedWords);
    wordStyles = std::move(savedStyles);
    wordContinues = std::move(savedContinues);
    wordVisibleOffsetDeltas = std::move(savedOffsetDeltas);
    visibleOffsetRebases = std::move(savedOffsetRebases);
    visibleOffsetBase = savedOffsetBase;
    return;
  }

  // Remove consumed words so size() reflects only remaining words
  if (lineCount > 0) {
    const size_t consumed = lineBreakIndices[lineCount - 1];
    words.erase(words.begin(), words.begin() + consumed);
    wordStyles.erase(wordStyles.begin(), wordStyles.begin() + consumed);
    wordContinues.erase(wordContinues.begin(), wordContinues.begin() + consumed);
    eraseVisibleOffsetPrefix(consumed);
  }

  // A soft flush leaves the paragraph's tail behind: what is laid out next continues it.
  // A finalising pass empties the block, and the parser may reuse this object for the next
  // paragraph, so the flag must not outlive the paragraph it describes.
  if (includeLastLine) {
    firstLineConsumed = false;
  } else if (lineCount > 0) {
    firstLineConsumed = true;
  }
}

std::vector<uint16_t> ParsedText::calculateWordWidths(const GfxRenderer& renderer, const int fontId) {
  std::vector<uint16_t> wordWidths;
  wordWidths.reserve(words.size());

  for (size_t i = 0; i < words.size(); ++i) {
    wordWidths.push_back(isBionicWord(i) ? measureBionicWordWidth(renderer, fontId, words[i], wordStyles[i], layout)
                                         : measureWordWidth(renderer, fontId, words[i], wordStyles[i], layout));
  }

  return wordWidths;
}

std::vector<size_t> ParsedText::computeLineBreaks(const GfxRenderer& renderer, const int fontId, const int pageWidth,
                                                  std::vector<uint16_t>& wordWidths, std::vector<bool>& continuesVec) {
  if (words.empty()) {
    return {};
  }

  // First line indent; see resolveFirstLineIndent for the rules.
  const int firstLineIndent = firstLineConsumed ? 0 : resolveFirstLineIndent(renderer, fontId);

  // Ensure any word that would overflow even as the first entry on a line is split using fallback hyphenation.
  for (size_t i = 0; i < wordWidths.size(); ++i) {
    // First word needs to fit in reduced width if there's an indent
    const int effectiveWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;
    while (wordWidths[i] > effectiveWidth) {
      if (!hyphenateWordAtIndex(i, effectiveWidth, renderer, fontId, wordWidths, /*allowFallbackBreaks=*/true)) {
        break;
      }
    }
  }

  const size_t totalWordCount = words.size();

  // Natural gap in front of each word when it is not the first on its line: the inter-word
  // space advance, or the cross-boundary kerning for a continuation. It depends only on the
  // word and its predecessor, never on where the line starts, so it is measured once here
  // instead of once per (line start, word) pair inside the DP below -- that inner loop asked
  // the font for the same kerning pairs a line's worth of times over. Ported from upstream
  // f67907556. The 2 bytes/word this costs are paid for by narrowing the DP's answer table
  // (see lineLen), so the layout peak is unchanged.
  std::vector<int16_t> gapBefore(totalWordCount);
  gapBefore[0] = 0;
  for (size_t j = 1; j < totalWordCount; ++j) {
    // Continuation words (nonbreaking spaces, attached punctuation) take kerning only.
    gapBefore[j] = static_cast<int16_t>(
        gapBetween(renderer, fontId, words[j - 1], words[j], wordStyles[j - 1], continuesVec[j], layout));
  }

  // DP table to store the minimum badness (cost) of lines starting at index i
  std::vector<int> dp(totalWordCount);
  // 'lineLen[i]' stores how many words FOLLOW word i on the optimal line starting at 'i'
  // (last word index = i + lineLen[i]). A count rather than an absolute index so it fits
  // 16 bits: a line cannot hold more words than that, and the loop below stops at the cap.
  std::vector<uint16_t> lineLen(totalWordCount);

  // Base Case
  dp[totalWordCount - 1] = 0;
  lineLen[totalWordCount - 1] = 0;

  for (int i = totalWordCount - 2; i >= 0; --i) {
    int currlen = 0;
    dp[i] = MAX_COST;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = i == 0 ? pageWidth - firstLineIndent : pageWidth;

    for (size_t j = i; j < totalWordCount && j - static_cast<size_t>(i) <= UINT16_MAX; ++j) {
      // Add the gap before word j, unless it's the first word on the line
      const int gap = j > static_cast<size_t>(i) ? gapBefore[j] : 0;
      currlen += wordWidths[j] + gap;

      if (currlen > effectivePageWidth) {
        break;
      }

      // Cannot break after word j if the next word attaches to it (continuation group)
      if (j + 1 < totalWordCount && !breakAllowedBefore(j + 1, continuesVec)) {
        continue;
      }

      int cost;
      if (j == totalWordCount - 1) {
        cost = 0;  // Last line
      } else {
        const int remainingSpace = effectivePageWidth - currlen;
        // Use long long for the square to prevent overflow
        const long long cost_ll = static_cast<long long>(remainingSpace) * remainingSpace + dp[j + 1];

        if (cost_ll > MAX_COST) {
          cost = MAX_COST;
        } else {
          cost = static_cast<int>(cost_ll);
        }
      }

      if (cost < dp[i]) {
        dp[i] = cost;
        // j is the index of the last word in this optimal line
        lineLen[i] = static_cast<uint16_t>(j - static_cast<size_t>(i));
      }
    }

    // Handle oversized word: if no valid configuration found, force single-word line
    // This prevents cascade failure where one oversized word breaks all preceding words
    if (dp[i] == MAX_COST) {
      lineLen[i] = 0;  // Just this word on its own line
      // Inherit cost from next word to allow subsequent words to find valid configurations
      if (i + 1 < static_cast<int>(totalWordCount)) {
        dp[i] = dp[i + 1];
      } else {
        dp[i] = 0;
      }
    }
  }

  // Stores the index of the word that starts the next line (last_word_index + 1)
  std::vector<size_t> lineBreakIndices;
  size_t currentWordIndex = 0;

  while (currentWordIndex < totalWordCount) {
    size_t nextBreakIndex = currentWordIndex + lineLen[currentWordIndex] + 1;

    // Safety check: prevent infinite loop if nextBreakIndex doesn't advance
    if (nextBreakIndex <= currentWordIndex) {
      // Force advance by at least one word to avoid infinite loop
      nextBreakIndex = currentWordIndex + 1;
    }

    lineBreakIndices.push_back(nextBreakIndex);
    currentWordIndex = nextBreakIndex;
  }

  return lineBreakIndices;
}

// Pixel indent of the paragraph's opening line. Only left/justified text is indented.
//
// A negative CSS text-indent is a hanging indent (e.g. margin-left:3em; text-indent:-1em): it
// is structural (it positions the bullet/marker), not decorative, so it always applies.
//
// Otherwise, with the Paragraph Indent setting on "Book's Style", the book's own positive
// text-indent is used and is suppressed while extraParagraphSpacing is on -- the engine's
// long-standing rule, where a book with no text-indent gets the em-space from
// applyParagraphIndent() instead.
//
// With any other setting the user's indent replaces a missing or positive CSS indent and no
// longer depends on extraParagraphSpacing. An explicit CSS zero is still respected: it is how
// a book marks the paragraphs that must stay flush (the first one after a heading), and how
// this parser marks table cells. Deviates from upstream 458be7ed2, which overrides zero too.
int ParsedText::resolveFirstLineIndent(const GfxRenderer& renderer, const int fontId) const {
  if (blockStyle.alignment != CssTextAlign::Justify && blockStyle.alignment != CssTextAlign::Left) {
    return 0;
  }
  const bool cssIndent = blockStyle.textIndentDefined;
  if (cssIndent && blockStyle.textIndent < 0) {
    return blockStyle.textIndent;
  }
  if (!layout.overridesParagraphIndent()) {
    return cssIndent && !extraParagraphSpacing ? blockStyle.textIndent : 0;
  }
  if (cssIndent && blockStyle.textIndent == 0) {
    return 0;
  }
  const int spaces = layout.paragraphIndentSpaces();
  // In word-space units so the indent tracks both the font size and the Word Spacing setting.
  return spaces == 0 ? 0 : spaces * layout.scaleSpace(renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR));
}

void ParsedText::applyParagraphIndent() {
  // firstLineConsumed: these words continue a soft-flushed paragraph, whose real first
  // word already took the em-space; indenting again would land mid-sentence.
  // A user-chosen indent is positioned by resolveFirstLineIndent(), never by an em-space.
  if (extraParagraphSpacing || firstLineConsumed || words.empty() || layout.overridesParagraphIndent()) {
    return;
  }

  if (blockStyle.textIndentDefined) {
    // CSS text-indent is explicitly set (even if 0) - don't use fallback EmSpace
    // The actual indent positioning is handled in extractLine()
  } else if (blockStyle.alignment == CssTextAlign::Justify || blockStyle.alignment == CssTextAlign::Left) {
    // No CSS text-indent defined - use EmSpace fallback for visual indent. Not in front of an
    // inline image (a drop-cap glyph image): it is not text, and it marks the paragraph's
    // opening on its own.
    if (!isInlineImageToken(words.front())) words.front().insert(0, "\xe2\x80\x83");
  }
}

// Builds break indices while opportunistically splitting the word that would overflow the current line.
std::vector<size_t> ParsedText::computeHyphenatedLineBreaks(const GfxRenderer& renderer, const int fontId,
                                                            const int pageWidth, std::vector<uint16_t>& wordWidths,
                                                            std::vector<bool>& continuesVec) {
  // First line indent; see resolveFirstLineIndent for the rules.
  const int firstLineIndent = firstLineConsumed ? 0 : resolveFirstLineIndent(renderer, fontId);

  std::vector<size_t> lineBreakIndices;
  size_t currentIndex = 0;
  bool isFirstLine = !firstLineConsumed;

  while (currentIndex < wordWidths.size()) {
    const size_t lineStart = currentIndex;
    int lineWidth = 0;

    // First line has reduced width due to text-indent
    const int effectivePageWidth = isFirstLine ? pageWidth - firstLineIndent : pageWidth;

    // Consume as many words as possible for current line, splitting when prefixes fit
    while (currentIndex < wordWidths.size()) {
      const bool isFirstWord = currentIndex == lineStart;
      // Space advance, or cross-boundary kerning for continuation words (e.g. nonbreaking
      // spaces, attached punctuation)
      const int spacing = isFirstWord ? 0
                                      : gapBetween(renderer, fontId, words[currentIndex - 1], words[currentIndex],
                                                   wordStyles[currentIndex - 1], continuesVec[currentIndex], layout);
      const int candidateWidth = spacing + wordWidths[currentIndex];

      // Word fits on current line
      if (lineWidth + candidateWidth <= effectivePageWidth) {
        lineWidth += candidateWidth;
        ++currentIndex;
        continue;
      }

      // Word would overflow — try to split based on hyphenation points
      const int availableWidth = effectivePageWidth - lineWidth - spacing;
      const bool allowFallbackBreaks = isFirstWord;  // Only for first word on line

      if (availableWidth > 0 &&
          hyphenateWordAtIndex(currentIndex, availableWidth, renderer, fontId, wordWidths, allowFallbackBreaks)) {
        // Prefix now fits; append it to this line and move to next line
        lineWidth += spacing + wordWidths[currentIndex];
        ++currentIndex;
        break;
      }

      // Could not split: force at least one word per line to avoid infinite loop
      if (currentIndex == lineStart) {
        lineWidth += candidateWidth;
        ++currentIndex;
      }
      break;
    }

    // Don't break before a continuation word (e.g., orphaned "?" after "question").
    // Backtrack to the start of the continuation group so the whole group moves to the next line.
    while (currentIndex > lineStart + 1 && currentIndex < wordWidths.size() &&
           !breakAllowedBefore(currentIndex, continuesVec)) {
      --currentIndex;
    }

    lineBreakIndices.push_back(currentIndex);
    isFirstLine = false;
  }

  return lineBreakIndices;
}

// Splits words[wordIndex] into prefix (adding a hyphen only when needed) and remainder when a legal breakpoint fits the
// available width.
bool ParsedText::hyphenateWordAtIndex(const size_t wordIndex, const int availableWidth, const GfxRenderer& renderer,
                                      const int fontId, std::vector<uint16_t>& wordWidths,
                                      const bool allowFallbackBreaks) {
  // Guard against invalid indices or zero available width before attempting to split.
  if (availableWidth <= 0 || wordIndex >= words.size()) {
    return false;
  }

  const std::string& word = words[wordIndex];
  if (isInlineImageToken(word)) return false;  // an image cannot be split across lines
  const auto style = wordStyles[wordIndex];

  // Collect candidate breakpoints (byte offsets and hyphen requirements).
  auto breakInfos = Hyphenator::breakOffsets(word, allowFallbackBreaks);
  if (breakInfos.empty()) {
    return false;
  }

  size_t chosenOffset = 0;
  int chosenWidth = -1;
  bool chosenNeedsHyphen = true;

  // Retains the widest prefix of the legal breakpoints that still fits. The list's ascending
  // order is taken to give prefixes of one kind (with an inserted hyphen, or without) that never
  // narrow, so a kind's first prefix that does not fit ends that kind's search: no longer one is
  // measured for nothing (witchhunt-reader 6811a3022: about 5% of a Latin chapter's build on the
  // X3 went to measuring every candidate from two fresh strings). The kinds stop apart because
  // "Hi-" is wider than "Hil" in most fonts. The order stays the list's, so a tie still goes to
  // the shorter prefix, as before; a list out of order is measured whole. One string holds every
  // prefix measured.
  std::string prefix;
  bool tooWide[2] = {false, false};  // indexed by requiresInsertedHyphen
  size_t previous = 0;
  for (const auto& info : breakInfos) {
    const size_t offset = info.byteOffset;
    if (offset < previous) tooWide[0] = tooWide[1] = false;  // out of order: no stop holds from here
    previous = std::max(previous, offset);
    if (offset == 0 || offset >= word.size()) {
      continue;
    }

    const bool needsHyphen = info.requiresInsertedHyphen;
    if (tooWide[needsHyphen]) continue;
    const int prefixWidth = measureWordPrefixWidth(renderer, fontId, word, offset, style, layout, needsHyphen, prefix);
    if (prefixWidth > availableWidth) {
      tooWide[needsHyphen] = true;
      continue;  // too wide, as every longer prefix of its kind
    }
    if (prefixWidth <= chosenWidth) {
      continue;  // not an improvement
    }

    chosenWidth = prefixWidth;
    chosenOffset = offset;
    chosenNeedsHyphen = needsHyphen;
  }

  if (chosenWidth < 0) {
    // No hyphenation point produced a prefix that fits in the remaining space.
    return false;
  }

  // The remainder's visible offset: the prefix's codepoints past the word's own offset.
  uint32_t remainderOffset = visibleOffsetAt(wordIndex);
  {
    const auto* offsetPtr = reinterpret_cast<const unsigned char*>(word.data());
    const auto* const splitPtr = offsetPtr + chosenOffset;
    while (offsetPtr < splitPtr) {
      utf8NextCodepoint(&offsetPtr);
      remainderOffset++;
    }
  }

  // Split the word at the selected breakpoint and append a hyphen if required.
  std::string remainder = word.substr(chosenOffset);
  words[wordIndex].resize(chosenOffset);
  if (chosenNeedsHyphen) {
    words[wordIndex].push_back('-');
  }

  // Insert the remainder word (with matching style and continuation flag) directly after the prefix.
  words.insert(words.begin() + wordIndex + 1, remainder);
  wordStyles.insert(wordStyles.begin() + wordIndex + 1, style);
  insertVisibleOffset(wordIndex + 1, remainderOffset);

  // Continuation flag handling after splitting a word into prefix + remainder.
  //
  // The prefix keeps the original word's continuation flag so that no-break-space groups
  // stay linked. The remainder always gets continues=false because it starts on the next
  // line and is not attached to the prefix.
  //
  // Example: "200&#xA0;Quadratkilometer" produces tokens:
  //   [0] "200"               continues=false
  //   [1] " "                 continues=true
  //   [2] "Quadratkilometer"  continues=true   <-- the word being split
  //
  // After splitting "Quadratkilometer" at "Quadrat-" / "kilometer":
  //   [0] "200"         continues=false
  //   [1] " "           continues=true
  //   [2] "Quadrat-"    continues=true   (KEPT — still attached to the no-break group)
  //   [3] "kilometer"   continues=false  (NEW — starts fresh on the next line)
  //
  // This lets the backtracking loop keep the entire prefix group ("200 Quadrat-") on one
  // line, while "kilometer" moves to the next line.
  // wordContinues[wordIndex] is intentionally left unchanged — the prefix keeps its original attachment.
  wordContinues.insert(wordContinues.begin() + wordIndex + 1, false);

  // Update cached widths to reflect the new prefix/remainder pairing.
  wordWidths[wordIndex] = static_cast<uint16_t>(chosenWidth);
  const uint16_t remainderWidth = measureWordWidth(renderer, fontId, remainder, style, layout);
  wordWidths.insert(wordWidths.begin() + wordIndex + 1, remainderWidth);
  return true;
}

void ParsedText::extractLine(const size_t breakIndex, const int pageWidth, const std::vector<uint16_t>& wordWidths,
                             const std::vector<bool>& continuesVec, const std::vector<size_t>& lineBreakIndices,
                             const std::function<void(std::unique_ptr<TextBlock>, uint32_t)>& processLine,
                             const GfxRenderer& renderer, const int fontId, LineScratch& scratch) {
  scratch.clear();
  lineImages.clear();
  const size_t lineBreak = lineBreakIndices[breakIndex];
  size_t lastBreakAt = breakIndex > 0 ? lineBreakIndices[breakIndex - 1] : 0;
  // A no-break space carried across a soft wrap (e.g. "word—" + NBSP, where a break is
  // allowed) must not indent the next line. A paragraph's own leading NBSPs are kept.
  if (breakIndex > 0 || firstLineConsumed) {
    while (lastBreakAt + 1 < lineBreak && continuesVec[lastBreakAt] && words[lastBreakAt] == " ") {
      ++lastBreakAt;
    }
  }
  const uint32_t lineVisibleOffset = visibleOffsetAt(lastBreakAt);

  // Expand this line's whole words into bionic render fragments (bold prefix + regular suffix
  // per letter run); non-bionic words expand to a single fragment. Done per line so the
  // paragraph-wide vectors never hold the doubled fragment set. The local vectors below mirror
  // the per-fragment representation the layout/merge logic was originally written against, so
  // the rest of this function is unchanged aside from indexing them.
  auto& ew = scratch.ew;      // fragment text
  auto& es = scratch.es;      // fragment style
  auto& ec = scratch.ec;      // continues (attaches to previous, no space before)
  auto& esuf = scratch.esuf;  // bionic regular suffix (merges into preceding bold word)
  auto& eww = scratch.eww;    // fragment width
  for (size_t w = lastBreakAt; w < lineBreak; ++w) {
    if (isBionicWord(w)) {
      auto& frags = scratch.frags;
      frags.clear();
      appendBionicFrags(words[w], wordStyles[w], frags);
      if (!frags.empty()) {
        for (size_t k = 0; k < frags.size(); ++k) {
          es.push_back(frags[k].style);
          ec.push_back(k == 0 ? continuesVec[w] : true);
          esuf.push_back(frags[k].isSuffix);
          eww.push_back(measureWordWidth(renderer, fontId, frags[k].text, frags[k].style, layout));
          ew.push_back(std::move(frags[k].text));
        }
        continue;
      }
    }
    // Non-bionic word (or a bionic word that produced no fragments): store it whole.
    ew.push_back(std::move(words[w]));
    es.push_back(wordStyles[w]);
    ec.push_back(continuesVec[w]);
    esuf.push_back(false);
    eww.push_back(wordWidths[w]);
  }
  const size_t lineWordCount = ew.size();

  // First line indent; see resolveFirstLineIndent for the rules.
  const bool isFirstLine = breakIndex == 0 && !firstLineConsumed;
  const int firstLineIndent = isFirstLine ? resolveFirstLineIndent(renderer, fontId) : 0;

  // Calculate total word width for this line, count actual word gaps,
  // and accumulate total natural gap widths (including space kerning adjustments).
  int lineWordWidthSum = 0;
  size_t actualGapCount = 0;
  int totalNaturalGaps = 0;

  for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
    lineWordWidthSum += eww[wordIdx];
    // Count gaps: each word after the first creates a gap, unless it's a continuation
    if (wordIdx > 0 && !ec[wordIdx]) {
      actualGapCount++;
      totalNaturalGaps += gapBetween(renderer, fontId, ew[wordIdx - 1], ew[wordIdx], es[wordIdx - 1], false, layout);
    } else if (wordIdx > 0 && ec[wordIdx]) {
      // Non-breaking space tokens (" " with continues=true) are visible, stretchable spaces —
      // count them as justifiable gaps so justifyExtra is distributed to them too. Only one
      // followed by a continuation on this line is stretched below, so only that one counts:
      // a trailing NBSP took a share of the spare space and left the line short (ragged right).
      if (ew[wordIdx] == " " && wordIdx + 1 < lineWordCount && ec[wordIdx + 1]) {
        actualGapCount++;
      }
      // Cross-boundary kerning for continuation words (e.g. nonbreaking spaces, attached punctuation)
      totalNaturalGaps += gapBetween(renderer, fontId, ew[wordIdx - 1], ew[wordIdx], es[wordIdx - 1], true, layout);
    }
  }

  // Calculate spacing (account for indent reducing effective page width on first line)
  const int effectivePageWidth = pageWidth - firstLineIndent;
  const bool isLastLine = breakIndex == lineBreakIndices.size() - 1;

  // For justified text, compute per-gap extra to distribute remaining space evenly
  const int spareSpace = effectivePageWidth - lineWordWidthSum - totalNaturalGaps;
  const int justifyExtra = (blockStyle.alignment == CssTextAlign::Justify && !isLastLine && actualGapCount >= 1)
                               ? spareSpace / static_cast<int>(actualGapCount)
                               : 0;

  // Calculate initial x position (first line starts at indent for left/justified text;
  // may be negative for hanging indents, e.g. margin-left:3em; text-indent:-1em).
  int xpos = firstLineIndent;
  if (blockStyle.alignment == CssTextAlign::Right) {
    xpos = effectivePageWidth - lineWordWidthSum - totalNaturalGaps;
  } else if (blockStyle.alignment == CssTextAlign::Center) {
    xpos = (effectivePageWidth - lineWordWidthSum - totalNaturalGaps) / 2;
  }

  // Pre-calculate X positions for words
  // Continuation words attach to the previous word with no space before them
  auto& lineXPos = scratch.lineXPos;
  lineXPos.reserve(lineWordCount);

  for (size_t wordIdx = 0; wordIdx < lineWordCount; wordIdx++) {
    lineXPos.push_back(xpos);

    const bool nextIsContinuation = wordIdx + 1 < lineWordCount && ec[wordIdx + 1];
    if (nextIsContinuation) {
      int advance = eww[wordIdx];
      // Cross-boundary kerning for continuation words (e.g. nonbreaking spaces, attached punctuation)
      advance += gapBetween(renderer, fontId, ew[wordIdx], ew[wordIdx + 1], es[wordIdx], true, layout);
      // Non-breaking space tokens are stretchable — expand them during justification like normal spaces.
      if (ew[wordIdx] == " " && ec[wordIdx] && blockStyle.alignment == CssTextAlign::Justify && !isLastLine) {
        advance += justifyExtra;
      }
      xpos += advance;
    } else {
      int gap = 0;
      if (wordIdx + 1 < lineWordCount) {
        gap = gapBetween(renderer, fontId, ew[wordIdx], ew[wordIdx + 1], es[wordIdx], false, layout);
      }
      if (blockStyle.alignment == CssTextAlign::Justify && !isLastLine) {
        gap += justifyExtra;
      }
      xpos += eww[wordIdx] + gap;
    }
  }

  // Strip soft hyphens from the fragment text so rendered glyphs match the measured widths.
  for (auto& word : ew) {
    if (containsSoftHyphen(word)) {
      stripSoftHyphensInPlace(word);
    }
  }

  // Merge each bionic suffix back into its preceding bold-prefix word.
  // The suffix x-offset was already pre-computed by the layout engine using bold font metrics —
  // store it so render time can split the combined string without extra font lookups.
  auto& outWords = scratch.outWords;
  auto& outXPos = scratch.outXPos;
  auto& outStyles = scratch.outStyles;
  auto& outBoundary = scratch.outBoundary;
  auto& outSuffixX = scratch.outSuffixX;
  outWords.reserve(lineWordCount);
  outXPos.reserve(lineWordCount);
  outStyles.reserve(lineWordCount);
  outBoundary.reserve(lineWordCount);
  outSuffixX.reserve(lineWordCount);

  for (size_t i = 0; i < lineWordCount; ++i) {
    // An inline image took part in the layout as a word; it leaves the line here. The caller
    // reads its position from currentLineImages() and places the image on the page.
    if (uint16_t imageId, imageWidth, imageHeight; parseInlineImageToken(ew[i], imageId, imageWidth, imageHeight)) {
      lineImages.push_back({imageId, lineXPos[i], imageHeight});
      continue;
    }
    if (i < esuf.size() && esuf[i] && !outWords.empty()) {
      // Merge suffix string into the preceding bold-prefix word.
      const uint8_t boundary = static_cast<uint8_t>(std::min(outWords.back().size(), size_t{255}));
      const int16_t rawDelta = lineXPos[i] - outXPos.back();
      outBoundary.back() = boundary;
      outSuffixX.back() = rawDelta > 0 ? static_cast<uint16_t>(rawDelta) : 0u;
      outWords.back() += ew[i];
      // Strip BOLD from the stored style — it is re-applied at render time only up to the boundary.
      outStyles.back() = static_cast<EpdFontFamily::Style>(outStyles.back() & ~EpdFontFamily::BOLD);
    } else {
      outWords.push_back(std::move(ew[i]));
      outXPos.push_back(lineXPos[i]);
      outStyles.push_back(es[i]);
      outBoundary.push_back(0);
      outSuffixX.push_back(0);
    }
  }

  const bool hasBionic = std::any_of(outBoundary.begin(), outBoundary.end(), [](const uint8_t b) { return b > 0; });
  // TextBlock flattens these vectors into its single arena allocation; they stay
  // owned here and die at return. Passing the empty statics when no word on the
  // line has a split keeps the bionic arrays out of the arena entirely.
  static const std::vector<uint8_t> kNoBoundary;
  static const std::vector<uint16_t> kNoSuffixX;
  auto block = makeUniqueNoThrow<TextBlock>(outWords, outXPos, outStyles, blockStyle,
                                            hasBionic ? outBoundary : kNoBoundary, hasBionic ? outSuffixX : kNoSuffixX);
  if (!block || !block->valid()) {
    LOG_ERR("PTX", "Dropping line: TextBlock allocation failed");
    return;
  }
  processLine(std::move(block), lineVisibleOffset);
}
