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

 private:
  struct Range {
    uint32_t lo, hi;
    uint32_t value;  // ToUnicode: code point (bit 31 set: pool offset); widths: width
  };
  void loadToUnicode(Document& doc, const Obj& ref);
  void loadSimpleEncoding(Document& doc, const Obj& fontDict, bool symbolic, bool trueType);
  void loadCidWidths(Document& doc, const Obj& cidFont);
  static const Range* find(const std::vector<Range>& v, uint32_t code);

  bool twoByte = false;
  float widthScale = 0.001f;
  float defaultWidth = 0;  // in glyph units; 0 = estimate
  bool estimateWidths = false;
  uint32_t firstChar = 0;
  std::vector<uint16_t> widths;     // simple fonts
  std::vector<Range> cidWidths;     // composite fonts
  std::vector<Range> toUnicode;     // sorted by lo
  std::string pool;                 // multi-character mappings, NUL-terminated
  std::vector<uint16_t> simpleMap;  // 256 entries for simple fonts
};

// Glyph name -> Unicode (AGL subset, uniXXXX, uXXXX[XX]); 0 when unknown.
uint32_t glyphNameToUnicode(const char* name);

}  // namespace pdf
