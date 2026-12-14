#pragma once

// What the text extractor needs from a PDF font: how to split a string into character codes, each
// code's Unicode text, its advance width, and whether the face is bold or italic.

#include <cstdint>
#include <string>
#include <vector>

#include "PdfDocument.h"

namespace pdf {

class Font {
 public:
  // Loads font dictionary `fontObj` (a reference or a direct dictionary). Never fails: a font that
  // cannot be read decodes as single-byte Latin-1 with estimated widths.
  static std::unique_ptr<Font> load(Document& doc, const Obj& fontObj);

  // Reads the next character code from [p, end); returns the bytes consumed (0 at end).
  int nextCode(const uint8_t* p, const uint8_t* end, uint32_t& code) const;
  // Appends the code's text as UTF-8; returns false when the code has no known mapping.
  bool appendText(uint32_t code, std::string& out) const;
  // Advance width in text-space units per unit of font size (i.e. already divided by 1000).
  float width(uint32_t code) const;
  bool isSpaceCode(uint32_t code, int bytes) const { return bytes == 1 && code == 32; }

  bool bold = false;
  bool italic = false;
  uint32_t objNum = 0;  // cache key; 0 for a direct dictionary

  // Heap this font holds, for the extractor's cache budget.
  size_t bytes() const;

 private:
  // 8 bytes: character codes are one or two bytes long, so 16 bits hold them.
  struct Range {
    uint16_t lo, hi;
    // ToUnicode: the code point of `lo` (POOLED set: offset into `pool` instead).
    // Widths: the width of every code (POOLED set: `widths` index of the width of `lo`).
    uint32_t value;
  };
  static constexpr uint32_t POOLED = 0x80000000u;
  class WidthSink;

  void loadToUnicode(Document& doc, const Obj& ref);
  void loadSimpleEncoding(Document& doc, const Obj& fontDict, bool symbolic, bool trueType);
  void loadCidWidths(Document& doc, const Obj& cidFont, WidthSink& sink);
  static const Range* find(const std::vector<Range>& v, uint32_t code);

  bool twoByte = false;
  float widthScale = 0.001f;
  float defaultWidth = 0;  // in glyph units; 0 = estimate
  bool estimateWidths = false;
  uint32_t firstChar = 0;
  std::vector<uint16_t> widths;       // simple fonts: by code - firstChar; composite: lists the runs index
  std::vector<Range> cidWidths;       // composite fonts: runs of codes, sorted by lo
  std::vector<Range> toUnicode;       // sorted by lo
  std::string pool;                   // multi-character mappings, NUL-terminated
  const uint16_t* baseMap = nullptr;  // simple fonts: the 256-entry base encoding (a constant table)
  std::vector<uint16_t> simpleMap;    // 256 entries replacing baseMap, when /Differences changed any
};

// Glyph name -> Unicode (AGL subset, uniXXXX, uXXXX[XX]); 0 when unknown.
uint32_t glyphNameToUnicode(const char* name);

}  // namespace pdf
