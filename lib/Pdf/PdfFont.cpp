#include "PdfFont.h"

#include <Memory.h>

#include <algorithm>
#include <cstring>

#include "PdfGlyphTables.h"

namespace pdf {

namespace {
constexpr size_t MAX_RANGES = 8192;      // per table: 64 KB, for a font with thousands of unrelated glyphs
constexpr size_t MAX_POOL = 8192;        // bytes of multi-character ToUnicode targets
constexpr size_t MAX_CID_WIDTHS = 8192;  // listed widths of one composite font: 16 KB
constexpr uint32_t MAX_CODE = 0xFFFF;

uint16_t clampWidth(float v) { return static_cast<uint16_t>(v < 0 ? 0 : (v > 65535 ? 65535 : v)); }

bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

uint32_t parseHex(const char* p, int maxDigits) {
  uint32_t v = 0;
  for (int k = 0; k < maxDigits && *p; k++, p++) {
    const char c = *p;
    int d;
    if (c >= '0' && c <= '9') {
      d = c - '0';
    } else if (c >= 'A' && c <= 'F') {
      d = c - 'A' + 10;
    } else if (c >= 'a' && c <= 'f') {
      d = c - 'a' + 10;
    } else {
      return 0xFFFFFFFF;
    }
    v = v * 16 + static_cast<uint32_t>(d);
  }
  return v;
}

uint32_t bytesToCode(const std::string& s) {
  uint32_t v = 0;
  for (size_t k = 0; k < s.size() && k < 4; k++) v = (v << 8) | static_cast<uint8_t>(s[k]);
  return v;
}

// Decodes UTF-16BE `s` into code points.
void utf16ToCodepoints(const std::string& s, uint32_t* out, int& n, int max) {
  n = 0;
  for (size_t k = 0; k + 1 < s.size() && n < max; k += 2) {
    uint32_t cp = (static_cast<uint8_t>(s[k]) << 8) | static_cast<uint8_t>(s[k + 1]);
    if (cp >= 0xD800 && cp < 0xDC00 && k + 3 < s.size()) {
      const uint32_t lo = (static_cast<uint8_t>(s[k + 2]) << 8) | static_cast<uint8_t>(s[k + 3]);
      if (lo >= 0xDC00 && lo < 0xE000) {
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        k += 2;
      }
    }
    out[n++] = cp;
  }
}
}  // namespace

uint32_t glyphNameToUnicode(const char* name) {
  if (!name || !*name) return 0;
  // Strip a suffix such as ".sc" or ".alt".
  char base[48];
  size_t len = 0;
  while (name[len] && name[len] != '.' && len + 1 < sizeof(base)) {
    base[len] = name[len];
    len++;
  }
  base[len] = 0;
  if (len == 0) return 0;
  if (len == 1) return static_cast<uint8_t>(base[0]) < 0x80 ? static_cast<uint8_t>(base[0]) : 0;
  if (len == 7 && strncmp(base, "uni", 3) == 0) {
    const uint32_t v = parseHex(base + 3, 4);
    return v == 0xFFFFFFFF ? 0 : v;
  }
  if ((len == 5 || len == 6 || len == 7) && base[0] == 'u') {
    const uint32_t v = parseHex(base + 1, 6);
    if (v != 0xFFFFFFFF && v < 0x110000) return v;
  }
  const auto* first = std::begin(glyphs::NAMES);
  const auto* last = std::end(glyphs::NAMES);
  const auto* it = std::lower_bound(
      first, last, base, [](const glyphs::NameEntry& e, const char* key) { return strcmp(e.name, key) < 0; });
  if (it != last && strcmp(it->name, base) == 0) return it->unicode;
  return 0;
}

// Builds the width runs of a composite font from the elements of its /W array, which reads
// `c [w1 w2 ...]` (consecutive codes from c) or `cFirst cLast w` (one width for the range).
class Font::WidthSink final : public ArraySink {
 public:
  explicit WidthSink(Font& font) : font(font) {}

  void item(const Obj& value, bool nested) override {
    if (bad) return;
    if (!value.isNumber()) {
      bad = true;  // not a /W array after all: keep what was read so far
      return;
    }
    if (nested) {
      if (pending != 1) {
        bad = true;
        return;
      }
      listed(head[0] + listIndex++, clampWidth(value.number(0)));
      return;
    }
    head[pending++] = value.number(0);
    if (pending < 3) return;
    pending = 0;
    if (head[0] < 0 || head[0] > MAX_CODE || head[1] < head[0] || font.cidWidths.size() >= MAX_RANGES) return;
    font.cidWidths.push_back({static_cast<uint16_t>(head[0]),
                              static_cast<uint16_t>(head[1] > MAX_CODE ? MAX_CODE : head[1]), clampWidth(head[2])});
  }

  void endNested() override {
    pending = 0;
    listIndex = 0;
  }

  // The same, for an array that was built as a tree (a /W inside a direct font dictionary).
  void feed(const Obj& array) {
    for (size_t k = 0; k < array.size(); k++) {
      const Obj& a = array.at(k);
      if (!a.isArray()) {
        item(a, false);
        continue;
      }
      for (size_t j = 0; j < a.size(); j++) item(a.at(j), true);
      endNested();
    }
  }

 private:
  // One width of a list: extends the run before it when the code follows on, so a list of n
  // widths costs one 8-byte run and 2 bytes per width.
  void listed(float codeIn, uint16_t width) {
    auto& runs = font.cidWidths;
    auto& pool = font.widths;
    if (codeIn < 0 || codeIn > MAX_CODE || pool.size() >= MAX_CID_WIDTHS) return;
    const auto code = static_cast<uint16_t>(codeIn);
    if (!runs.empty()) {
      Range& last = runs.back();
      const uint32_t length = static_cast<uint32_t>(last.hi - last.lo) + 1;
      if ((last.value & POOLED) && code == last.lo + length && (last.value & ~POOLED) + length == pool.size()) {
        last.hi = code;
        pool.push_back(width);
        return;
      }
    }
    if (runs.size() >= MAX_RANGES) return;
    runs.push_back({code, code, POOLED | static_cast<uint32_t>(pool.size())});
    pool.push_back(width);
  }

  Font& font;
  float head[3] = {};  // the numbers before a list, or of a range
  int pending = 0;
  uint32_t listIndex = 0;
  bool bad = false;
};

std::unique_ptr<Font> Font::load(Document& doc, const Obj& fontObj) {
  auto font = makeUniqueNoThrow<Font>();
  if (!font) return nullptr;
  Obj holder;
  const Obj& dict = doc.deref(fontObj, holder);
  if (fontObj.isRef()) font->objNum = static_cast<uint32_t>(fontObj.i);
  if (!dict.isDict()) {
    font->estimateWidths = true;
    font->baseMap = glyphs::WIN_ANSI;
    return font;
  }

  const Obj* subtype = dict.get("Subtype");
  const bool type0 = subtype && subtype->isName("Type0");
  const bool type3 = subtype && subtype->isName("Type3");
  const bool trueType = subtype && subtype->isName("TrueType");

  // Style from the PostScript name (with any subset prefix such as "ABCDEF+").
  Obj descHolder;
  const Obj* descRef = nullptr;
  Obj cidHolder;
  const Obj* cidFont = nullptr;
  std::string baseName;
  if (const Obj* bf = dict.get("BaseFont")) baseName = bf->text();
  Obj dfsHolder;
  if (type0) {
    const Obj* dfs = dict.get("DescendantFonts");
    const Obj& arr = dfs ? doc.deref(*dfs, dfsHolder) : Obj::null();
    if (arr.isArray() && arr.size() > 0) {
      WidthSink sink(*font);
      const Obj& first = arr.at(0);
      if (first.isRef()) {
        // /W goes straight from the file into the font's tables: as a tree it is 12 B per glyph.
        const ParseFilter widthsOf{"W", &sink, false};
        if (!doc.load(static_cast<uint32_t>(first.i), cidHolder, nullptr, &widthsOf)) cidHolder = Obj();
        if (cidHolder.isDict()) cidFont = &cidHolder;
      } else if (first.isDict()) {
        cidFont = &first;  // lives in dfsHolder or dict
      }
      if (cidFont) font->loadCidWidths(doc, *cidFont, sink);
    }
  }
  if (cidFont) {
    descRef = cidFont->get("FontDescriptor");
  } else if (!type0) {
    descRef = dict.get("FontDescriptor");
  }
  int32_t flags = 0;
  if (descRef) {
    const Obj& d = doc.deref(*descRef, descHolder);
    if (d.isDict()) {
      flags = d.get("Flags") ? d.get("Flags")->integer(0) : 0;
      if (flags & 64) font->italic = true;
      if (d.get("ItalicAngle") && d.get("ItalicAngle")->number(0) != 0) font->italic = true;
      if (d.get("FontWeight") && d.get("FontWeight")->number(0) >= 600) font->bold = true;
      if (!type0 && d.get("MissingWidth")) font->defaultWidth = d.get("MissingWidth")->number(0);
    }
  }
  if (contains(baseName, "Bold") || contains(baseName, "Black") || contains(baseName, "Heavy") ||
      contains(baseName, "Semibold") || contains(baseName, "Demi")) {
    font->bold = true;
  }
  if (contains(baseName, "Italic") || contains(baseName, "Oblique") || contains(baseName, "It+") ||
      (baseName.size() > 3 && baseName.compare(baseName.size() - 2, 2, "It") == 0)) {
    font->italic = true;
  }

  if (type0) {
    font->twoByte = true;
    const Obj* enc = dict.get("Encoding");
    if (enc && enc->isName()) {
      const std::string& e = enc->text();
      // Byte-oriented predefined CMaps; anything else (Identity, UCS2, UTF16) is two bytes.
      if (contains(e, "RKSJ") || contains(e, "EUC") || contains(e, "GBK") || contains(e, "B5pc")) font->twoByte = false;
    }
    if (font->defaultWidth == 0) font->defaultWidth = 1000;
  } else {
    if (type3) {
      Obj mh;
      const Obj* fm = dict.get("FontMatrix");
      const Obj& m = fm ? doc.deref(*fm, mh) : Obj::null();
      if (m.isArray() && m.size() == 6) font->widthScale = m.at(0).number(0.001f);
    }
    font->firstChar = dict.get("FirstChar") ? static_cast<uint32_t>(dict.get("FirstChar")->integer(0)) : 0;
    Obj wh;
    const Obj* w = dict.get("Widths");
    const Obj& widths = w ? doc.deref(*w, wh) : Obj::null();
    if (widths.isArray() && widths.size() > 0 && font->firstChar < 256) {
      const size_t n = std::min<size_t>(widths.size(), 256);
      font->widths.reserve(n);
      for (size_t k = 0; k < n; k++) font->widths.push_back(clampWidth(widths.at(k).number(0)));
    } else {
      font->estimateWidths = true;  // standard 14 fonts carry no widths
    }
    const bool symbolic = (flags & 4) && !(flags & 32);
    font->loadSimpleEncoding(doc, dict, symbolic, trueType);
  }

  if (const Obj* tu = dict.get("ToUnicode")) {
    if (tu->isRef()) font->loadToUnicode(doc, *tu);
  }
  return font;
}

size_t Font::bytes() const {
  return sizeof(Font) + (widths.capacity() + simpleMap.capacity()) * sizeof(uint16_t) +
         (cidWidths.capacity() + toUnicode.capacity()) * sizeof(Range) + pool.capacity();
}

void Font::loadSimpleEncoding(Document& doc, const Obj& fontDict, bool symbolic, bool trueType) {
  const uint16_t* base = trueType ? glyphs::WIN_ANSI : glyphs::STANDARD;
  Obj eh;
  const Obj* encRef = fontDict.get("Encoding");
  const Obj& enc = encRef ? doc.deref(*encRef, eh) : Obj::null();
  const Obj* baseName = enc.isName() ? &enc : (enc.isDict() ? enc.get("BaseEncoding") : nullptr);
  // A symbolic font without a base encoding: codes are taken as they are (Windows-1252).
  if (symbolic && !baseName) base = glyphs::WIN_ANSI;
  if (baseName && baseName->isName()) {
    if (baseName->isName("WinAnsiEncoding")) {
      base = glyphs::WIN_ANSI;
    } else if (baseName->isName("MacRomanEncoding")) {
      base = glyphs::MAC_ROMAN;
    } else if (baseName->isName("StandardEncoding")) {
      base = glyphs::STANDARD;
    }
  }
  baseMap = base;
  if (enc.isDict()) {
    Obj dh;
    const Obj* d = enc.get("Differences");
    const Obj& diffs = d ? doc.deref(*d, dh) : Obj::null();
    int code = 0;
    for (size_t k = 0; k < diffs.size(); k++) {
      const Obj& item = diffs.at(k);
      if (item.isNumber()) {
        code = item.integer(0);
      } else if (item.isName()) {
        if (code >= 0 && code < 256) {
          const uint32_t u = glyphNameToUnicode(item.text().c_str());
          if (u && u <= 0xFFFF && u != (simpleMap.empty() ? base[code] : simpleMap[code])) {
            // The first code that differs from the base encoding: only now does the font need a
            // table of its own (512 B; most /Differences arrays restate the base encoding).
            if (simpleMap.empty()) simpleMap.assign(base, base + 256);
            simpleMap[code] = static_cast<uint16_t>(u);
          }
        }
        code++;
      }
    }
  }
}

void Font::loadCidWidths(Document& doc, const Obj& cidFont, WidthSink& sink) {
  if (cidFont.get("DW")) defaultWidth = cidFont.get("DW")->number(1000);
  // 64 runs and 256 widths (1 KB together) hold most subset fonts without a regrowth.
  cidWidths.reserve(64);
  widths.reserve(256);
  if (const Obj* w = cidFont.get("W")) {
    if (w->isRef()) {
      // The array as an object of its own.
      Obj holder;
      const ParseFilter whole{nullptr, &sink, false};
      doc.load(static_cast<uint32_t>(w->i), holder, nullptr, &whole);
    } else {
      sink.feed(*w);  // empty when the loader already streamed it
    }
  }
  std::stable_sort(cidWidths.begin(), cidWidths.end(), [](const Range& x, const Range& y) { return x.lo < y.lo; });
  cidWidths.shrink_to_fit();
  widths.shrink_to_fit();
}

void Font::loadToUnicode(Document& doc, const Obj& ref) {
  Obj dict;
  auto s = doc.openStream(ref, dict);
  if (!s) return;
  Lexer lex(*s);
  lex.allowRefs = false;
  Token t;
  bool oneByteCodes = true;
  bool sawCodespace = false;
  toUnicode.reserve(64);
  enum class Mode : uint8_t { None, Codespace, Char, Range } mode = Mode::None;
  // Codes are at most two bytes long (nextCode), so a mapping for a longer one is never looked up.
  auto addRange = [&](uint32_t lo, uint32_t hi, uint32_t value) {
    if (lo > MAX_CODE || toUnicode.size() >= MAX_RANGES) return;
    toUnicode.push_back({static_cast<uint16_t>(lo), static_cast<uint16_t>(hi > MAX_CODE ? MAX_CODE : hi), value});
  };
  auto addMapping = [&](uint32_t lo, uint32_t hi, const std::string& dst) {
    uint32_t cps[8];
    int n;
    utf16ToCodepoints(dst, cps, n, 8);
    if (n == 0) return;
    if (n == 1) {
      addRange(lo, hi, cps[0]);
      return;
    }
    // Multi-character targets (ligatures): one pool entry per code.
    for (uint32_t c = lo; c <= hi && c - lo < 256; c++) {
      if (pool.size() + 32 > MAX_POOL || toUnicode.size() >= MAX_RANGES) return;
      const uint32_t off = static_cast<uint32_t>(pool.size());
      for (int k = 0; k < n; k++) appendUtf8(pool, cps[k] + (k == n - 1 ? c - lo : 0));
      pool.push_back('\0');
      addRange(c, c, POOLED | off);
    }
  };
  while (lex.next(t)) {
    if (t.type == TokType::Keyword) {
      if (t.text == "begincodespacerange") {
        mode = Mode::Codespace;
      } else if (t.text == "beginbfchar") {
        mode = Mode::Char;
      } else if (t.text == "beginbfrange") {
        mode = Mode::Range;
      } else if (t.text.compare(0, 3, "end") == 0) {
        mode = Mode::None;
      }
      continue;
    }
    if (mode == Mode::Codespace && t.type == TokType::String) {
      sawCodespace = true;
      if (t.text.size() > 1) oneByteCodes = false;
      Token hi;
      lex.next(hi);
      continue;
    }
    if (mode == Mode::Char && t.type == TokType::String) {
      const uint32_t src = bytesToCode(t.text);
      Token dst;
      if (!lex.next(dst)) break;
      if (dst.type == TokType::String) {
        addMapping(src, src, dst.text);
      } else if (dst.type == TokType::Name) {
        const uint32_t u = glyphNameToUnicode(dst.text.c_str());
        if (u) addRange(src, src, u);
      }
      continue;
    }
    if (mode == Mode::Range && t.type == TokType::String) {
      const uint32_t lo = bytesToCode(t.text);
      Token hiTok;
      if (!lex.next(hiTok) || hiTok.type != TokType::String) break;
      const uint32_t hi = bytesToCode(hiTok.text);
      if (hi < lo || hi - lo > 0xFFFF) continue;
      Token dst;
      if (!lex.next(dst)) break;
      if (dst.type == TokType::String) {
        // Increment the last code unit across the range.
        uint32_t cps[8];
        int n;
        utf16ToCodepoints(dst.text, cps, n, 8);
        if (n == 1) {
          addRange(lo, hi, cps[0]);
        } else if (n > 1) {
          addMapping(lo, hi, dst.text);
        }
      } else if (dst.type == TokType::ArrayOpen) {
        uint32_t code = lo;
        Token item;
        while (lex.next(item) && item.type != TokType::ArrayClose) {
          if (item.type == TokType::String && code <= hi) addMapping(code, code, item.text);
          code++;
        }
      }
      continue;
    }
  }
  if (twoByte && sawCodespace && oneByteCodes) twoByte = false;
  std::stable_sort(toUnicode.begin(), toUnicode.end(), [](const Range& x, const Range& y) { return x.lo < y.lo; });
  // Most maps list one code per entry (bfchar): join neighbours that continue each other, code and
  // code point both, into one range. An alphabet in code order becomes a single entry.
  size_t kept = 0;
  for (size_t k = 0; k < toUnicode.size(); k++) {
    const Range r = toUnicode[k];
    if (kept > 0) {
      Range& prev = toUnicode[kept - 1];
      const uint32_t length = static_cast<uint32_t>(prev.hi - prev.lo) + 1;
      if (!((prev.value | r.value) & POOLED) && r.lo == prev.lo + length && r.value == prev.value + length) {
        prev.hi = r.hi;
        continue;
      }
    }
    toUnicode[kept++] = r;
  }
  toUnicode.resize(kept);
  // Fonts stay cached across pages: give back what the growth left over.
  toUnicode.shrink_to_fit();
  pool.shrink_to_fit();
}

const Font::Range* Font::find(const std::vector<Range>& v, uint32_t code) {
  auto it = std::upper_bound(v.begin(), v.end(), code, [](uint32_t c, const Range& r) { return c < r.lo; });
  // Ranges rarely overlap; look back a few in case a bfchar sits inside a bfrange.
  for (int k = 0; k < 8 && it != v.begin(); k++) {
    --it;
    if (code >= it->lo && code <= it->hi) return &*it;
  }
  return nullptr;
}

int Font::nextCode(const uint8_t* p, const uint8_t* end, uint32_t& code) const {
  if (p >= end) return 0;
  if (twoByte && p + 1 < end) {
    code = (p[0] << 8) | p[1];
    return 2;
  }
  code = p[0];
  return 1;
}

bool Font::appendText(uint32_t code, std::string& out) const {
  if (const Range* r = find(toUnicode, code)) {
    if (r->value & POOLED) {
      out += pool.c_str() + (r->value & ~POOLED);
    } else {
      appendUtf8(out, r->value + (code - r->lo));
    }
    return true;
  }
  if (baseMap && code < 256) {
    uint32_t u = simpleMap.empty() ? baseMap[code] : simpleMap[code];
    if (u == 0 && code >= 32) return false;
    if (u >= 0xF020 && u <= 0xF0FF) u -= 0xF000;  // symbol-font private-use range
    if (u == 0) return false;
    appendUtf8(out, u);
    return true;
  }
  return false;
}

float Font::width(uint32_t code) const {
  float w = 0;
  if (!cidWidths.empty() || twoByte) {
    const Range* r = find(cidWidths, code);
    if (!r) {
      w = defaultWidth;
    } else if (r->value & POOLED) {
      w = widths[(r->value & ~POOLED) + (code - r->lo)];
    } else {
      w = static_cast<float>(r->value);
    }
  } else if (code >= firstChar && code - firstChar < widths.size()) {
    w = widths[code - firstChar];
  } else if (estimateWidths) {
    w = code == 32 ? 250.0f : 500.0f;
  } else {
    w = defaultWidth;
  }
  return w * widthScale;
}

}  // namespace pdf
