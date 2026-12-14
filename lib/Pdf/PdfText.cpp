#include "PdfText.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pdf {

namespace {
constexpr size_t MAX_PAGE_TEXT_BYTES = 24576;  // a dense printed page is ~5 KB
// Lines of one page. A page of prose has 40, a four-column index 300; a page of scattered words
// can have more, and each line is 52 B in one vector: 27 KB at the limit. Up to KEPT_PAGE_LINES
// the vector is kept for the next page; a longer one is given back.
constexpr size_t MAX_PAGE_LINES = 512;
constexpr size_t KEPT_PAGE_LINES = 192;
constexpr size_t MAX_CACHED_FONTS = 32;
// Heap for fonts kept from earlier pages. A text font is about 1 KB, so this holds the faces of a
// chapter; books that embed each face again per chapter would otherwise pile up 32 of them.
constexpr size_t FONT_CACHE_BYTES = 12288;
constexpr size_t MAX_FORMS_PER_PAGE = 32;
constexpr size_t MAX_OPERANDS = 32;
constexpr size_t MAX_STATE_DEPTH = 32;
// Filler spaces under a ligature (see showText), in units of the font size. Measured on books
// that have them and books that do not: a filler space starts 0.2-0.55 inside the ligature before
// it and the next letter lands within 0.05 of the ligature's edge; a word space after a kern or
// under tight tracking starts at most 0.1 inside and the next letter lands 0.1-0.3 past the edge.
constexpr float FILLER_INSIDE = 0.15f;  // how far inside the glyph a filler space starts at least
constexpr float FILLER_GAP = 0.1f;      // next letter further than this from the glyph: a word space

// Whether the UTF-8 character at s[at] is one of the Latin ligatures U+FB00-FB06 (ff ... st).
bool isLigatureCodePoint(const std::string& s, size_t at) {
  return at + 2 < s.size() && static_cast<uint8_t>(s[at]) == 0xEF && static_cast<uint8_t>(s[at + 1]) == 0xAC &&
         static_cast<uint8_t>(s[at + 2]) >= 0x80 && static_cast<uint8_t>(s[at + 2]) <= 0x86;
}

bool isWhiteByte(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }

// The decoded content of a page: its /Contents streams one after another, opened one at a time so
// only one ever holds the inflate window.
class ContentChain final : public ByteReader {
 public:
  ContentChain(Document& doc, std::vector<uint32_t>&& nums) : doc(doc), nums(std::move(nums)) {}
  int get() override {
    for (;;) {
      if (cur) {
        const int c = cur->get();
        if (c >= 0) return c;
        cur.reset();
        return '\n';  // streams split at token boundaries; keep them apart
      }
      if (next >= nums.size()) return -1;
      Obj dict;
      cur = doc.openStream(Obj::makeRef(static_cast<int32_t>(nums[next++]), 0), dict);
    }
  }

 private:
  Document& doc;
  std::vector<uint32_t> nums;
  size_t next = 0;
  std::unique_ptr<DecodedStream> cur;
};

void appendEscaped(std::string& out, const std::string& text) {
  for (const char ch : text) {
    switch (ch) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      default:
        out.push_back(ch);
    }
  }
}

// Decodes the UTF-8 code point at s[k] (advancing k).
uint32_t decodeUtf8(const std::string& s, size_t& k) {
  const auto c = static_cast<uint8_t>(s[k++]);
  if (c < 0x80) return c;
  int extra = c >= 0xF0 ? 3 : (c >= 0xE0 ? 2 : 1);
  uint32_t cp = c & (0x3F >> extra);
  while (extra-- > 0 && k < s.size()) cp = (cp << 6) | (static_cast<uint8_t>(s[k++]) & 0x3F);
  return cp;
}
}  // namespace

TextExtractor::Matrix TextExtractor::Matrix::times(const Matrix& m) const {
  Matrix r;
  r.a = a * m.a + b * m.c;
  r.b = a * m.b + b * m.d;
  r.c = c * m.a + d * m.c;
  r.d = c * m.b + d * m.d;
  r.e = e * m.a + f * m.c + m.e;
  r.f = e * m.b + f * m.d + m.f;
  return r;
}

Font* TextExtractor::fontFor(const Obj& ref, Scope& scope) {
  if (ref.isRef()) {
    for (auto& c : cache) {
      if (c.font->objNum == static_cast<uint32_t>(ref.i)) {
        c.lastUsed = pageCounter;
        return c.font.get();
      }
    }
    auto f = Font::load(doc, ref);
    if (!f) return nullptr;
    Font* raw = f.get();
    cache.push_back({std::move(f), pageCounter});
    return raw;
  }
  auto f = Font::load(doc, ref);
  if (!f) return nullptr;
  Font* raw = f.get();
  scope.owned.push_back(std::move(f));
  return raw;
}

bool TextExtractor::prepareScope(const Obj& resources, Scope& scope) {
  if (!resources.isDict()) return true;
  Obj fh;
  const Obj* fonts = resources.get("Font");
  const Obj& fd = fonts ? doc.deref(*fonts, fh) : Obj::null();
  scope.fonts.reserve(fd.dictSize());
  for (size_t k = 0; k < fd.dictSize(); k++) {
    Font* f = fontFor(fd.valueAt(k), scope);
    if (f) scope.fonts.push_back({fd.keyAt(k).text(), f});
  }
  Obj xh;
  const Obj* xobjs = resources.get("XObject");
  const Obj& xd = xobjs ? doc.deref(*xobjs, xh) : Obj::null();
  for (size_t k = 0; k < xd.dictSize(); k++) {
    const Obj& v = xd.valueAt(k);
    if (!v.isRef()) continue;
    Obj x;
    if (!doc.load(static_cast<uint32_t>(v.i), x) || !x.isDict()) continue;
    const Obj* st = x.get("Subtype");
    if (st && st->isName("Form")) scope.forms.push_back({xd.keyAt(k).text(), static_cast<uint32_t>(v.i)});
  }
  return true;
}

Status TextExtractor::extractPage(uint32_t idx, std::vector<TextLine>& out) {
  if (out.capacity() > KEPT_PAGE_LINES) {
    std::vector<TextLine>().swap(out);
  } else {
    out.clear();
  }
  lines = &out;
  lineOpen = false;
  pageBytes = 0;
  pending.clear();
  formsSeen.clear();
  pageCounter++;

  // Evict fonts no page has used for a while (only here: pointers stay valid within a page), by
  // count and by what they hold. The fonts of the page just read stay whatever they weigh: the
  // next page most likely sets its text in them again.
  size_t cachedBytes = 0;
  for (const auto& c : cache) cachedBytes += c.font->bytes();
  if (cache.size() > MAX_CACHED_FONTS || cachedBytes > FONT_CACHE_BYTES) {
    std::sort(cache.begin(), cache.end(),
              [](const CachedFont& x, const CachedFont& y) { return x.lastUsed > y.lastUsed; });
    size_t keep = 0;
    cachedBytes = 0;
    for (; keep < cache.size(); keep++) {
      cachedBytes += cache[keep].font->bytes();
      if (cache[keep].lastUsed + 1 >= pageCounter) continue;
      if (keep >= MAX_CACHED_FONTS * 3 / 4 || cachedBytes > FONT_CACHE_BYTES * 3 / 4) break;
    }
    cache.resize(keep);
  }

  uint32_t pageObj = 0, resObj = 0;
  if (!doc.page(idx, pageObj, resObj)) return Status::Io;
  Obj page;
  if (!doc.load(pageObj, page) || !page.isDict()) return Status::Ok;  // unreadable page: empty

  Obj resHolder, resDictHolder;
  const Obj* resources = &Obj::null();
  if (resObj) {
    const Obj* holderDict = &page;
    if (resObj != pageObj) {
      if (doc.load(resObj, resHolder)) holderDict = &resHolder;
    }
    if (const Obj* r = holderDict->get("Resources")) resources = &doc.deref(*r, resDictHolder);
  }
  Scope scope;
  prepareScope(*resources, scope);

  // Content streams.
  std::vector<uint32_t> nums;
  const Obj* contents = page.get("Contents");
  if (contents) {
    Obj ch;
    StreamRef sr;
    if (contents->isRef()) {
      if (doc.load(static_cast<uint32_t>(contents->i), ch, &sr) && sr.valid) {
        nums.push_back(static_cast<uint32_t>(contents->i));
      } else if (ch.isArray()) {
        contents = &ch;
      }
    }
    if (contents->isArray()) {
      nums.reserve(contents->size());
      for (size_t k = 0; k < contents->size(); k++) {
        if (contents->at(k).isRef()) nums.push_back(static_cast<uint32_t>(contents->at(k).i));
      }
    }
  }
  Matrix identity;
  if (!nums.empty()) {
    ContentChain chain(doc, std::move(nums));
    run(chain, scope, identity);
  }

  // Form XObjects drawn by the page, after its own content (never nested inside its decode).
  for (size_t k = 0; k < pending.size() && k < MAX_FORMS_PER_PAGE; k++) {
    const PendingForm pf = pending[k];
    Obj form;
    StreamRef where;
    if (!doc.load(pf.num, form, &where) || !where.valid) continue;
    Matrix m;
    if (const Obj* fm = form.get("Matrix")) {
      if (fm->isArray() && fm->size() == 6) {
        m = {fm->at(0).number(1), fm->at(1).number(0), fm->at(2).number(0),
             fm->at(3).number(1), fm->at(4).number(0), fm->at(5).number(0)};
      }
    }
    Scope formScope;
    Obj frh;
    const Obj* fr = form.get("Resources");
    prepareScope(fr ? doc.deref(*fr, frh) : *resources, formScope);
    auto s = doc.openStream(form, where);
    if (!s) continue;
    run(*s, formScope, m.times(pf.ctm));
  }
  finishLine();
  lines = nullptr;
  return Status::Ok;
}

void TextExtractor::run(ByteReader& content, Scope& scope, const Matrix& baseCtm) {
  struct GState {
    Matrix ctm;
    float charSpace, wordSpace, hScale, leading, fontSize, rise;
    Font* font;
  };
  std::vector<GState> stack;
  ctm = baseCtm;
  tm = tlm = Matrix();
  charSpace = wordSpace = leading = rise = 0;
  hScale = 1;
  fontSize = 0;
  font = nullptr;

  Lexer lex(content);
  lex.allowRefs = false;
  std::vector<Obj> ops;
  ops.reserve(8);
  Token t;
  auto num = [&](size_t k) -> float { return k < ops.size() ? ops[k].number(0) : 0.0f; };
  auto nextLine = [&](float tx, float ty) {
    Matrix m;
    m.e = tx;
    m.f = ty;
    tlm = m.times(tlm);
    tm = tlm;
  };
  auto show = [&](const Obj* str, const Obj* arr) {
    if (!font) return;
    std::string text;
    float start = 0;
    bool started = false;
    RunInk ink;
    if (str) {
      showText(str->text(), font, text, start, started, ink);
    } else if (arr) {
      for (size_t k = 0; k < arr->size(); k++) {
        const Obj& item = arr->at(k);
        if (item.isString()) {
          showText(item.text(), font, text, start, started, ink);
        } else if (item.isNumber()) {
          const float adj = item.number(0);
          const float tx = -adj / 1000.0f * fontSize * hScale;
          tm.e += tx * tm.a;
          tm.f += tx * tm.b;
          // A wide gap is a word space, unless a filler space is held back: then the next
          // visible glyph's position decides (showText).
          if (adj < -180 && started && !ink.filler && !text.empty() && text.back() != ' ') text.push_back(' ');
        }
      }
    }
    if (!started) return;
    const Matrix m = tm.times(ctm);
    const float ul = std::hypot(m.a, m.b);
    const float vl = std::hypot(m.c, m.d);
    if (ul <= 0 || vl <= 0) return;
    const float px = rise * m.c + m.e, py = rise * m.d + m.f;
    const float along = (px * m.a + py * m.b) / ul;
    const float across = (px * m.c + py * m.d) / vl;
    const float size = std::fabs(fontSize) * vl;
    uint8_t style = 0;
    if (font->bold) style |= STYLE_BOLD;
    if (font->italic) style |= STYLE_ITALIC;
    // The pen runs on past the last visible glyph by the character spacing (and any spaces after
    // it); with a negative Tc that puts it inside the glyph. The ink's own end is reported apart.
    const float unit = tm.a * tm.a + tm.b * tm.b;
    const float past =
        ink.seen && unit > 0 ? ((tm.e - ink.endE) * tm.a + (tm.f - ink.endF) * tm.b) / unit : 0.0f;  // text units
    // A filler space still held back: a word space after all if the pen moved clear of the glyph.
    if (ink.filler && past > FILLER_GAP * std::fabs(fontSize)) text.push_back(' ');
    emitRun(text, {start, ink.seen ? ink.along : along, along - past * ul, along, ink.ligature}, across, size, style);
  };

  while (lex.next(t)) {
    if (t.type != TokType::Keyword) {
      Obj o;
      if (parseObjectFrom(lex, t, o)) {
        if (ops.size() < MAX_OPERANDS) ops.push_back(std::move(o));
      } else {
        ops.clear();
      }
      continue;
    }
    const std::string& op = t.text;
    if (op == "Tj") {
      if (!ops.empty()) show(&ops.back(), nullptr);
    } else if (op == "TJ") {
      if (!ops.empty()) show(nullptr, &ops.back());
    } else if (op == "Td") {
      nextLine(num(0), num(1));
    } else if (op == "TD") {
      leading = -num(1);
      nextLine(num(0), num(1));
    } else if (op == "T*") {
      nextLine(0, -leading);
    } else if (op == "'") {
      nextLine(0, -leading);
      if (!ops.empty()) show(&ops.back(), nullptr);
    } else if (op == "\"") {
      wordSpace = num(0);
      charSpace = num(1);
      nextLine(0, -leading);
      if (ops.size() >= 3) show(&ops[2], nullptr);
    } else if (op == "Tm") {
      if (ops.size() >= 6) {
        tlm = {num(0), num(1), num(2), num(3), num(4), num(5)};
        tm = tlm;
      }
    } else if (op == "Tf") {
      if (ops.size() >= 2) {
        fontSize = num(1);
        font = nullptr;
        const std::string& name = ops[0].text();
        for (const auto& f : scope.fonts) {
          if (f.name == name) {
            font = f.font;
            break;
          }
        }
      }
    } else if (op == "BT") {
      tm = tlm = Matrix();
    } else if (op == "ET") {
      // nothing: lines are split by position
    } else if (op == "Tc") {
      charSpace = num(0);
    } else if (op == "Tw") {
      wordSpace = num(0);
    } else if (op == "Tz") {
      hScale = num(0) / 100.0f;
    } else if (op == "TL") {
      leading = num(0);
    } else if (op == "Ts") {
      rise = num(0);
    } else if (op == "q") {
      if (stack.size() < MAX_STATE_DEPTH)
        stack.push_back({ctm, charSpace, wordSpace, hScale, leading, fontSize, rise, font});
    } else if (op == "Q") {
      if (!stack.empty()) {
        const GState& g = stack.back();
        ctm = g.ctm;
        charSpace = g.charSpace;
        wordSpace = g.wordSpace;
        hScale = g.hScale;
        leading = g.leading;
        fontSize = g.fontSize;
        rise = g.rise;
        font = g.font;
        stack.pop_back();
      }
    } else if (op == "cm") {
      if (ops.size() >= 6) {
        const Matrix m{num(0), num(1), num(2), num(3), num(4), num(5)};
        ctm = m.times(ctm);
      }
    } else if (op == "Do") {
      if (!ops.empty() && ops[0].isName()) {
        for (const auto& x : scope.forms) {
          if (x.name != ops[0].text()) continue;
          if (std::find(formsSeen.begin(), formsSeen.end(), x.num) == formsSeen.end() &&
              formsSeen.size() < MAX_FORMS_PER_PAGE) {
            formsSeen.push_back(x.num);
            pending.push_back({x.num, ctm});
          }
          break;
        }
      }
    } else if (op == "BI") {
      // Inline image: skip the dictionary, then the binary data up to a whitespace-delimited EI.
      Token k;
      while (lex.next(k) && !(k.type == TokType::Keyword && k.text == "ID")) {
      }
      lex.rawGet();  // the single whitespace after ID
      bool prevWhite = true;
      for (;;) {
        int c = lex.rawGet();
        if (c < 0) break;
        if (prevWhite && c == 'E') {
          c = lex.rawGet();
          if (c == 'I') {
            c = lex.rawGet();
            if (c < 0 || isWhiteByte(c)) break;
          }
          if (c < 0) break;
        }
        prevWhite = isWhiteByte(c);
      }
    }
    ops.clear();
  }
}

void TextExtractor::showText(const std::string& bytes, Font* f, std::string& runText, float& runStart, bool& started,
                             RunInk& ink) {
  const auto* p = reinterpret_cast<const uint8_t*>(bytes.data());
  const uint8_t* end = p + bytes.size();
  uint32_t code;
  int n;
  // The pen's position along the baseline, in device units.
  const auto penAlong = [this](float& along) {
    const Matrix m = tm.times(ctm);
    const float ul = std::hypot(m.a, m.b);
    if (ul <= 0) return false;
    const float px = rise * m.c + m.e, py = rise * m.d + m.f;
    along = (px * m.a + py * m.b) / ul;
    return true;
  };
  while ((n = f->nextCode(p, end, code)) > 0) {
    if (!started) {
      penAlong(runStart);
      started = true;
    }
    const size_t before = runText.size();
    f->appendText(code, runText);
    bool visible = false;
    size_t letters = 0;  // code points the glyph stands for
    for (size_t k = before; k < runText.size(); k++) {
      const char ch = runText[k];
      visible = visible || (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r');
      if ((static_cast<uint8_t>(ch) & 0xC0) != 0x80) letters++;
    }
    // Filler spaces after a ligature. Some producers follow a ligature glyph ("Th", "fi", "ffi")
    // with one space for each letter it stands for beyond the first, set underneath it (the pen
    // is moved back first), then move on so the next letter lands flush against the ligature.
    // Read as text that gives "Th e", "diffi cult". A space that starts well inside the ligature
    // before it is held back; whether a word space belongs there is decided by where the next
    // visible glyph starts. After any other glyph, or starting only a little early (tight
    // tracking, a kern before the space), a space is a word space: the widths of a font without
    // a /Widths table are estimates, and can put the pen inside the glyph before it by mistake.
    // Only a space after ink, or the letter after a held-back space, has to know where the pen
    // stands against the last glyph's end (in text units): no per-letter float work for it.
    const float em = std::fabs(fontSize);
    float startPast = 0;
    if (ink.seen && (!visible || ink.filler)) {
      const float unit = tm.a * tm.a + tm.b * tm.b;
      if (unit > 0) startPast = ((tm.e - ink.endE) * tm.a + (tm.f - ink.endF) * tm.b) / unit;
    }
    if (visible) {
      if (ink.filler) {
        if (startPast > FILLER_GAP * em) runText.insert(before, 1, ' ');
        ink.filler = false;
      }
      if (!ink.seen) {
        // Where the run's first visible character starts (emitRun tells filler spaces by it).
        ink.seen = true;
        if (!penAlong(ink.along)) ink.along = runStart;
      }
    }
    const float w = f->width(code);
    const float tx = (w * fontSize + charSpace + (f->isSpaceCode(code, n) ? wordSpace : 0)) * hScale;
    tm.e += tx * tm.a;
    tm.f += tx * tm.b;
    if (visible) {
      // The glyph's own end: the pen without the character spacing that follows it.
      ink.ligature = letters > 1 || isLigatureCodePoint(runText, before);
      ink.endE = tm.e;
      ink.endF = tm.f;
      if (charSpace != 0) {
        ink.endE -= charSpace * hScale * tm.a;
        ink.endF -= charSpace * hScale * tm.b;
      }
    } else if (ink.seen && runText.size() > before &&
               (ink.filler || (ink.ligature && startPast < -FILLER_INSIDE * em))) {
      runText.resize(before);
      ink.filler = true;
    }
    p += n;
  }
}

void TextExtractor::emitRun(const std::string& text, const RunSpan& span, float across, float size, uint8_t style) {
  const float along0 = span.start, along1 = span.end;
  if (text.empty() || size <= 0 || !lines) return;
  bool hasInk = false;
  for (const char ch : text) {
    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
      hasInk = true;
      break;
    }
  }
  const float tol = 0.5f * std::max(size, lineOpen ? line.size : size);
  bool sameLine = lineOpen && std::fabs(across - line.y) < tol;
  if (sameLine && along0 < line.x1 - 0.5f * size) {
    // Going backwards on the same baseline: fake bold (the same text drawn twice, slightly offset)
    // is dropped; anything else starts a new line.
    std::string esc;
    appendEscaped(esc, text);
    if (!esc.empty() && line.html.size() >= esc.size() &&
        line.html.compare(line.html.size() - esc.size(), esc.size(), esc) == 0) {
      return;
    }
    if (along0 < line.x1 - 2.0f * size) sameLine = false;
  }
  // Filler spaces after a ligature (see showText), where the ligature ends one show operator and
  // the filler starts the next: the run starts well inside the ligature the line ends with.
  const bool inside = sameLine && lineEndsInLigature && along0 < lineInkEnd - FILLER_INSIDE * size;
  if (!hasInk) {
    // Nothing but filler is not a word space; the gap to the next run decides instead.
    const bool filler = inside && along1 - lineInkEnd < FILLER_GAP * size;
    if (sameLine && !filler && !line.html.empty() && line.html.back() != ' ') line.html.push_back(' ');
    if (sameLine) line.x1 = std::max(line.x1, along1);
    return;
  }
  if (!sameLine) {
    finishLine();
    line = TextLine();
    line.x0 = along0;
    line.x1 = along0;
    line.y = across;
    line.size = size;
    lineOpen = true;
    lineStyle = 0;
  }
  if (pageBytes + line.html.size() > MAX_PAGE_TEXT_BYTES) return;

  const float gap = along0 - line.x1;
  if (!line.html.empty() && line.html.back() != ' ' && text.front() != ' ' && gap > 0.15f * size) {
    line.html.push_back(' ');
  }
  if (style != lineStyle) {
    if (lineStyle & STYLE_ITALIC) line.html += "</i>";
    if (lineStyle & STYLE_BOLD) line.html += "</b>";
    // Keep a space outside the tags.
    if (style & STYLE_BOLD) line.html += "<b>";
    if (style & STYLE_ITALIC) line.html += "<i>";
    lineStyle = style;
  }
  // Text, tracking first/last characters; control characters become spaces.
  size_t k = 0;
  // A run that opens with filler, and whose first visible character follows the line's last
  // glyph without a word gap, gives up its leading spaces.
  if (inside && text.front() == ' ' && !line.html.empty() && line.html.back() != ' ' &&
      span.inkStart - lineInkEnd < FILLER_GAP * size) {
    while (k < text.size() && text[k] == ' ') k++;
  }
  const float weightBefore = static_cast<float>(line.chars);
  uint16_t added = 0;
  while (k < text.size()) {
    const size_t at = k;
    uint32_t cp = decodeUtf8(text, k);
    if (cp < 0x20 || (cp >= 0xD800 && cp < 0xE000) || cp == 0xFFFE || cp == 0xFFFF) cp = ' ';
    if (cp == ' ' || cp == 0xA0) {
      if (!line.html.empty() && line.html.back() != ' ') line.html.push_back(' ');
      continue;
    }
    if (cp >= 0xFB00 && cp <= 0xFB06) {
      // Latin ligatures: spell them out (reader fonts rarely have the ligature glyphs).
      static constexpr const char* LIGATURES[7] = {"ff", "fi", "fl", "ffi", "ffl", "st", "st"};
      const char* lig = LIGATURES[cp - 0xFB00];
      if (line.firstCp == 0) line.firstCp = static_cast<uint8_t>(lig[0]);
      line.lastCp = static_cast<uint8_t>(lig[strlen(lig) - 1]);
      line.html += lig;
      added = static_cast<uint16_t>(added + strlen(lig));
      continue;
    }
    if (line.firstCp == 0) line.firstCp = cp;
    line.lastCp = cp;
    added++;
    switch (cp) {
      case '&':
        line.html += "&amp;";
        break;
      case '<':
        line.html += "&lt;";
        break;
      case '>':
        line.html += "&gt;";
        break;
      default:
        line.html.append(text, at, k - at);
    }
  }
  if (added) {
    line.size = (line.size * weightBefore + size * added) / (weightBefore + added);
    line.chars = static_cast<uint16_t>(std::min<uint32_t>(line.chars + added, 65535));
    if (style & STYLE_BOLD)
      line.styledChars = static_cast<uint16_t>(std::min<uint32_t>(line.styledChars + added, 65535));
  }
  line.x1 = std::max(line.x1, along1);
  lineInkEnd = span.inkEnd;
  lineEndsInLigature = span.endsInLigature;
}

void TextExtractor::finishLine() {
  if (!lineOpen) return;
  lineOpen = false;
  if (lineStyle & STYLE_ITALIC) line.html += "</i>";
  if (lineStyle & STYLE_BOLD) line.html += "</b>";
  lineStyle = 0;
  while (!line.html.empty() && line.html.back() == ' ') line.html.pop_back();
  if (line.chars == 0 || !lines || lines->size() >= MAX_PAGE_LINES) return;
  pageBytes += line.html.size();
  if (lines->size() == lines->capacity()) {
    // 48, 96, 192, then by 96: the old and the new block exist side by side while the lines
    // move over, and a doubling would make that 576 lines for a page of 200.
    const size_t cap = lines->capacity();
    lines->reserve(std::min<size_t>(cap < 48 ? 48 : (cap < KEPT_PAGE_LINES ? cap * 2 : cap + 96), MAX_PAGE_LINES));
  }
  lines->push_back(std::move(line));
}

}  // namespace pdf
