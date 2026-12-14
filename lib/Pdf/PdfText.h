#pragma once

// Page text extraction: interprets a page's content streams (and the form XObjects it draws) and
// returns its text as lines, each with its position, size and style, in content order.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "PdfDocument.h"
#include "PdfFont.h"

namespace pdf {

enum : uint8_t { STYLE_BOLD = 1, STYLE_ITALIC = 2 };

struct TextLine {
  float x0 = 0, x1 = 0;  // extent along the baseline
  float y = 0;           // baseline position across the text direction (larger = higher on the page)
  float size = 0;        // font size in device units
  uint32_t firstCp = 0;  // first and last non-space characters (paragraph heuristics)
  uint32_t lastCp = 0;
  uint16_t chars = 0;        // non-space characters
  uint16_t styledChars = 0;  // characters that were bold (headings)
  std::string html;          // escaped XHTML, with <b>/<i> where the style changes
};

class TextExtractor {
 public:
  explicit TextExtractor(Document& doc) : doc(doc) {}
  // Extracts page `idx`. Lines are appended to `out` (cleared first).
  Status extractPage(uint32_t idx, std::vector<TextLine>& out);

 private:
  struct Matrix {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Matrix times(const Matrix& m) const;  // this × m
  };
  struct NamedFont {
    std::string name;
    Font* font;
  };
  struct NamedXObject {
    std::string name;
    uint32_t num;
  };
  struct Scope {
    std::vector<NamedFont> fonts;
    std::vector<NamedXObject> forms;
    std::vector<std::unique_ptr<Font>> owned;  // fonts given as direct dictionaries
  };
  struct PendingForm {
    uint32_t num;
    Matrix ctm;
  };
  struct CachedFont {
    std::unique_ptr<Font> font;
    uint32_t lastUsed;
  };

  bool prepareScope(const Obj& resources, Scope& scope);
  Font* fontFor(const Obj& ref, Scope& scope);
  void run(ByteReader& content, Scope& scope, const Matrix& baseCtm);
  // What one show operator (Tj / TJ) has drawn so far.
  struct RunInk {
    float along = 0;      // where the first visible character starts along the baseline
    bool seen = false;    // a visible character was drawn
    bool filler = false;  // a space set underneath the last visible glyph is being held back
    float endE = 0;       // text-matrix position where the last visible glyph ends
    float endF = 0;
    bool ligature = false;  // that glyph stands for more than one letter ("fi", "Th")
  };
  // A run's extent along the baseline, in device units.
  struct RunSpan {
    float start;          // where the pen starts
    float inkStart;       // where the first visible character starts
    float inkEnd;         // where the last visible glyph ends (the pen's end without trailing spacing)
    float end;            // where the pen ends
    bool endsInLigature;  // the last visible glyph stands for more than one letter
  };

  void showText(const std::string& bytes, Font* font, std::string& runText, float& runStart, bool& started,
                RunInk& ink);
  void emitRun(const std::string& text, const RunSpan& span, float across, float size, uint8_t style);
  void finishLine();

  Document& doc;
  std::vector<CachedFont> cache;
  uint32_t pageCounter = 0;
  std::vector<PendingForm> pending;
  std::vector<uint32_t> formsSeen;

  // Text state for the stream being run.
  Matrix ctm, tm, tlm;
  float charSpace = 0, wordSpace = 0, hScale = 1, leading = 0, fontSize = 0, rise = 0;
  Font* font = nullptr;

  // Line being built.
  std::vector<TextLine>* lines = nullptr;
  TextLine line;
  bool lineOpen = false;
  uint8_t lineStyle = 0;
  float lineInkEnd = 0;             // where the line's last visible glyph ends (line.x1 is where the pen ended)
  bool lineEndsInLigature = false;  // and whether that glyph is a ligature
  size_t pageBytes = 0;
};

}  // namespace pdf
