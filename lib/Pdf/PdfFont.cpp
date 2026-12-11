#include "PdfFont.h"

#include <Memory.h>

#include <algorithm>
#include <cstring>

#include "PdfGlyphTables.h"

namespace pdf {

namespace {
constexpr size_t MAX_RANGES = 8192;
constexpr size_t MAX_POOL = 8192;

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

std::unique_ptr<Font> Font::load(Document& doc, const Obj& fontObj) {
  auto font = makeUniqueNoThrow<Font>();
  if (!font) return nullptr;
  Obj holder;
  const Obj& dict = doc.deref(fontObj, holder);
  if (fontObj.isRef()) font->objNum = static_cast<uint32_t>(fontObj.i);
  if (!dict.isDict()) {
    font->estimateWidths = true;
    font->simpleMap.assign(256, 0);
    for (int c = 32; c < 256; c++) font->simpleMap[c] = static_cast<uint16_t>(glyphs::WIN_ANSI[c]);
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
      const Obj& c = doc.deref(arr.at(0), cidHolder);  // lives in cidHolder or dfsHolder/dict
      if (c.isDict()) cidFont = &c;
    }
  }
  if (cidFont) {
    font->loadCidWidths(doc, *cidFont);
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
      for (size_t k = 0; k < n; k++) {
        const float v = widths.at(k).number(0);
        font->widths.push_back(static_cast<uint16_t>(v < 0 ? 0 : (v > 65535 ? 65535 : v)));
      }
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

void Font::loadSimpleEncoding(Document& doc, const Obj& fontDict, bool symbolic, bool trueType) {
  simpleMap.assign(256, 0);
  const uint16_t* base = trueType ? glyphs::WIN_ANSI : glyphs::STANDARD;
  Obj eh;
  const Obj* encRef = fontDict.get("Encoding");
  const Obj& enc = encRef ? doc.deref(*encRef, eh) : Obj::null();
  const Obj* baseName = enc.isName() ? &enc : (enc.isDict() ? enc.get("BaseEncoding") : nullptr);
  bool identity = symbolic && !baseName;
  if (baseName && baseName->isName()) {
    identity = false;
    if (baseName->isName("WinAnsiEncoding")) {
      base = glyphs::WIN_ANSI;
    } else if (baseName->isName("MacRomanEncoding")) {
      base = glyphs::MAC_ROMAN;
    } else if (baseName->isName("StandardEncoding")) {
      base = glyphs::STANDARD;
    }
  }
  for (int c = 0; c < 256; c++) {
    simpleMap[c] = identity ? static_cast<uint16_t>(c >= 32 ? glyphs::WIN_ANSI[c] : 0) : base[c];
  }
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
          if (u && u <= 0xFFFF) simpleMap[code] = static_cast<uint16_t>(u);
        }
        code++;
      }
    }
  }
}

void Font::loadCidWidths(Document& doc, const Obj& cidFont) {
  if (cidFont.get("DW")) defaultWidth = cidFont.get("DW")->number(1000);
  Obj wh;
  const Obj* w = cidFont.get("W");
  const Obj& arr = w ? doc.deref(*w, wh) : Obj::null();
  cidWidths.reserve(std::min<size_t>(arr.size(), 512));
  for (size_t k = 0; k < arr.size() && cidWidths.size() < MAX_RANGES;) {
    const Obj& a = arr.at(k);
    const Obj& b = arr.at(k + 1);
    if (!a.isNumber()) break;
    const uint32_t first = static_cast<uint32_t>(a.integer(0));
    if (b.isArray()) {
      for (size_t j = 0; j < b.size() && cidWidths.size() < MAX_RANGES; j++) {
        cidWidths.push_back({first + static_cast<uint32_t>(j), first + static_cast<uint32_t>(j),
                             static_cast<uint32_t>(b.at(j).number(0))});
      }
      k += 2;
    } else {
      const Obj& c = arr.at(k + 2);
      if (!b.isNumber() || !c.isNumber()) break;
      cidWidths.push_back({first, static_cast<uint32_t>(b.integer(0)), static_cast<uint32_t>(c.number(0))});
      k += 3;
    }
  }
  std::sort(cidWidths.begin(), cidWidths.end(), [](const Range& x, const Range& y) { return x.lo < y.lo; });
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
  auto addMapping = [&](uint32_t lo, uint32_t hi, const std::string& dst) {
    if (toUnicode.size() >= MAX_RANGES) return;
    uint32_t cps[8];
    int n;
    utf16ToCodepoints(dst, cps, n, 8);
    if (n == 0) return;
    if (n == 1) {
      toUnicode.push_back({lo, hi, cps[0]});
      return;
    }
    // Multi-character targets (ligatures): one pool entry per code.
    for (uint32_t c = lo; c <= hi && c - lo < 256; c++) {
      if (pool.size() + 32 > MAX_POOL) return;
      const uint32_t off = static_cast<uint32_t>(pool.size());
      for (int k = 0; k < n; k++) appendUtf8(pool, cps[k] + (k == n - 1 ? c - lo : 0));
      pool.push_back('\0');
      toUnicode.push_back({c, c, 0x80000000u | off});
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
        if (u) toUnicode.push_back({src, src, u});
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
          toUnicode.push_back({lo, hi, cps[0]});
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
    if (r->value & 0x80000000u) {
      out += pool.c_str() + (r->value & 0x7FFFFFFFu);
    } else {
      appendUtf8(out, r->value + (code - r->lo));
    }
    return true;
  }
  if (!simpleMap.empty() && code < 256) {
    uint32_t u = simpleMap[code];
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
    w = r ? static_cast<float>(r->value) : defaultWidth;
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
