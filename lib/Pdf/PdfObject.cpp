#include "PdfObject.h"

#include <cmath>
#include <cstring>
#include <new>
#include <utility>

namespace pdf {

// ---------------------------------------------------------------- Obj

Obj Obj::makeInt(int32_t v) {
  Obj o;
  o.type = ObjType::Int;
  o.i = v;
  return o;
}

Obj Obj::makeReal(float v) {
  Obj o;
  o.type = ObjType::Real;
  o.r = v;
  return o;
}

Obj Obj::makeRef(int32_t num, uint16_t gen) {
  Obj o;
  o.type = ObjType::Ref;
  o.i = num;
  o.gen = gen;
  return o;
}

Obj Obj::makeText(ObjType t, const std::string& s) {
  Obj o;
  o.payload.reset(new (std::nothrow) Payload());
  if (!o.payload) return o;
  o.type = t;
  o.payload->text = s;
  return o;
}

Obj Obj::makeContainer(ObjType t) {
  Obj o;
  o.payload.reset(new (std::nothrow) Payload());
  if (!o.payload) return o;
  o.type = t;
  return o;
}

const Obj& Obj::null() {
  static const Obj n;
  return n;
}

bool Obj::isName(const char* n) const { return type == ObjType::Name && payload && payload->text == n; }

float Obj::number(float fallback) const {
  if (type == ObjType::Int) return static_cast<float>(i);
  if (type == ObjType::Real) return r;
  return fallback;
}

int32_t Obj::integer(int32_t fallback) const {
  if (type == ObjType::Int) return i;
  if (type == ObjType::Real && std::isfinite(r) && std::fabs(r) < 2.0e9f) return static_cast<int32_t>(std::lround(r));
  return fallback;
}

const std::string& Obj::text() const {
  static const std::string empty;
  if ((type == ObjType::Name || type == ObjType::String) && payload) return payload->text;
  return empty;
}

const Obj& Obj::at(size_t idx) const {
  if (type != ObjType::Array || !payload || idx >= payload->items.size()) return null();
  return payload->items[idx];
}

const Obj* Obj::get(const char* key) const {
  if (type != ObjType::Dict || !payload) return nullptr;
  const auto& items = payload->items;
  for (size_t k = 0; k + 1 < items.size(); k += 2) {
    if (items[k].payload && items[k].payload->text == key) return &items[k + 1];
  }
  return nullptr;
}

Obj* Obj::getMutable(const char* key) { return const_cast<Obj*>(static_cast<const Obj*>(this)->get(key)); }

const Obj& Obj::keyAt(size_t idx) const {
  if (type != ObjType::Dict || !payload || idx * 2 >= payload->items.size()) return null();
  return payload->items[idx * 2];
}

const Obj& Obj::valueAt(size_t idx) const {
  if (type != ObjType::Dict || !payload || idx * 2 + 1 >= payload->items.size()) return null();
  return payload->items[idx * 2 + 1];
}

// ---------------------------------------------------------------- Lexer

namespace {
bool isWhite(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
bool isDelim(int c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
         c == '%';
}
bool isRegular(int c) { return c >= 0 && !isWhite(c) && !isDelim(c); }
int hexVal(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
}  // namespace

int Lexer::getc() {
  int c;
  if (pushback != -2) {
    c = pushback;
    pushback = -2;
  } else {
    c = source.get();
  }
  if (c >= 0) pos++;
  return c;
}

int Lexer::peekc() {
  if (pushback == -2) pushback = source.get();
  return pushback;
}

int Lexer::rawGet() { return getc(); }

bool Lexer::next(Token& out) {
  if (queued > 0) {
    std::swap(out, queue[0]);
    if (queued == 2) std::swap(queue[0], queue[1]);
    queued--;
  } else {
    scan(out);
  }
  return out.type != TokType::End && out.type != TokType::Error;
}

void Lexer::drop() {
  if (queued > 0) {
    if (queued == 2) std::swap(queue[0], queue[1]);
    queued--;
  } else {
    scan(queue[0]);  // scanned and discarded (queue[0] is free when nothing is queued)
  }
}

const Token& Lexer::peek(int ahead) {
  if (ahead > 1) ahead = 1;
  while (queued <= ahead) scan(queue[queued++]);
  return queue[ahead];
}

void Lexer::scan(Token& t) {
  t.text.clear();
  int c;
  uint32_t skipped = 0;
  for (;;) {
    c = getc();
    if (c < 0) {
      t.type = TokType::End;
      t.offset = pos;
      return;
    }
    if (skipped++ >= maxSkip) {
      t.type = TokType::Error;
      t.offset = pos;
      return;
    }
    if (isWhite(c)) continue;
    if (c == '%') {
      while ((c = peekc()) >= 0 && c != '\n' && c != '\r' && skipped++ < maxSkip) getc();
      continue;
    }
    break;
  }
  t.offset = pos - 1;
  switch (c) {
    case '(':
      scanLiteralString(t);
      return;
    case '<':
      if (peekc() == '<') {
        getc();
        t.type = TokType::DictOpen;
      } else {
        scanHexString(t);
      }
      return;
    case '>':
      if (peekc() == '>') getc();
      t.type = TokType::DictClose;  // a lone '>' is junk; treating it as '>>' recovers best
      return;
    case '[':
      t.type = TokType::ArrayOpen;
      return;
    case ']':
      t.type = TokType::ArrayClose;
      return;
    case '{':
    case '}':
      t.type = TokType::Keyword;
      t.text.push_back(static_cast<char>(c));
      return;
    case '/':
      scanName(t);
      return;
    case ')':
      t.type = TokType::Keyword;  // stray; ignored by callers as an unknown operator
      t.text = ")";
      return;
    default:
      scanNumberOrKeyword(t, c);
      return;
  }
}

void Lexer::scanLiteralString(Token& t) {
  t.type = TokType::String;
  int depth = 1;
  for (;;) {
    int c = getc();
    if (c < 0) return;
    if (c == '(') {
      depth++;
    } else if (c == ')') {
      if (--depth == 0) return;
    } else if (c == '\\') {
      c = getc();
      if (c < 0) return;
      switch (c) {
        case 'n':
          c = '\n';
          break;
        case 'r':
          c = '\r';
          break;
        case 't':
          c = '\t';
          break;
        case 'b':
          c = '\b';
          break;
        case 'f':
          c = '\f';
          break;
        case '\r':
          if (peekc() == '\n') getc();
          continue;
        case '\n':
          continue;
        default:
          if (c >= '0' && c <= '7') {
            int v = c - '0';
            for (int k = 0; k < 2 && peekc() >= '0' && peekc() <= '7'; k++) v = v * 8 + (getc() - '0');
            c = v & 0xFF;
          }
          break;
      }
    } else if (c == '\r') {
      // An end-of-line inside a string reads as a single \n.
      if (peekc() == '\n') getc();
      c = '\n';
    }
    if (t.text.size() < MAX_STRING_BYTES) t.text.push_back(static_cast<char>(c));
  }
}

void Lexer::scanHexString(Token& t) {
  t.type = TokType::String;
  int hi = -1;
  for (;;) {
    const int c = getc();
    if (c < 0 || c == '>') break;
    const int v = hexVal(c);
    if (v < 0) continue;
    if (hi < 0) {
      hi = v;
    } else {
      if (t.text.size() < MAX_STRING_BYTES) t.text.push_back(static_cast<char>((hi << 4) | v));
      hi = -1;
    }
  }
  if (hi >= 0 && t.text.size() < MAX_STRING_BYTES) t.text.push_back(static_cast<char>(hi << 4));
}

void Lexer::scanName(Token& t) {
  t.type = TokType::Name;
  while (isRegular(peekc())) {
    int c = getc();
    if (c == '#') {
      const int h1 = hexVal(peekc());
      if (h1 >= 0) {
        getc();
        const int h2 = hexVal(peekc());
        if (h2 >= 0) {
          getc();
          c = (h1 << 4) | h2;
        } else {
          c = h1;
        }
      }
    }
    if (t.text.size() < 256) t.text.push_back(static_cast<char>(c));
  }
}

void Lexer::scanNumberOrKeyword(Token& t, int first) {
  t.text.push_back(static_cast<char>(first));
  while (isRegular(peekc()) && t.text.size() < 256) t.text.push_back(static_cast<char>(getc()));
  while (isRegular(peekc())) getc();  // absurdly long token: drop the rest

  const char* s = t.text.c_str();
  const char* p = s;
  bool neg = false;
  while (*p == '+' || *p == '-') neg = (*p++ == '-') ? !neg : neg;
  bool digits = false, dot = false, ok = true;
  double intPart = 0, frac = 0, scale = 1;
  for (; *p; p++) {
    if (*p >= '0' && *p <= '9') {
      digits = true;
      if (dot) {
        scale /= 10;
        frac += (*p - '0') * scale;
      } else {
        intPart = intPart * 10 + (*p - '0');
      }
    } else if (*p == '.' && !dot) {
      dot = true;
    } else {
      ok = false;
      break;
    }
  }
  if (!ok || !digits) {
    t.type = TokType::Keyword;
    return;
  }
  const double v = neg ? -(intPart + frac) : (intPart + frac);
  if (!dot && std::fabs(v) <= 2147483647.0) {
    t.type = TokType::Int;
    t.ival = static_cast<int32_t>(v);
    t.rval = static_cast<float>(v);
  } else {
    t.type = TokType::Real;
    t.rval = static_cast<float>(v);
    t.ival = std::fabs(v) <= 2147483647.0 ? static_cast<int32_t>(v) : 0;
  }
  t.text.clear();
}

// ---------------------------------------------------------------- Parser

bool parseObject(Lexer& lex, Obj& out, int depth, const ParseFilter* filter) {
  Token t;
  if (!lex.next(t)) return false;
  return parseObjectFrom(lex, t, out, depth, filter);
}

namespace {
bool isOpen(TokType t) { return t == TokType::ArrayOpen || t == TokType::DictOpen; }
bool isClose(TokType t) { return t == TokType::ArrayClose || t == TokType::DictClose; }

// Dictionary keys whose values nothing here reads and that run to thousands of items: the private
// data applications leave on a page (Illustrator and InDesign write whole documents into it).
bool isUnreadKey(const std::string& key) { return key == "PieceInfo"; }

Obj makeTextWithin(Lexer& lex, ObjType type, const std::string& text) {
  const uint32_t spill = text.size() > INLINE_TEXT_BYTES ? static_cast<uint32_t>(text.size()) : 0;
  return lex.charge(PAYLOAD_BYTES + spill) ? Obj::makeText(type, text) : Obj();
}

// Whether the integer token just read starts a reference (`12 0 R`); consumes the rest of it.
bool takeRefTail(Lexer& lex, const Token& first, uint16_t& gen) {
  if (!lex.allowRefs || first.ival < 0) return false;
  const Token& t1 = lex.peek(0);
  if (t1.type != TokType::Int || t1.ival < 0 || t1.ival > 65535) return false;
  gen = static_cast<uint16_t>(t1.ival);
  const Token& t2 = lex.peek(1);
  if (t2.type != TokType::Keyword || t2.text != "R") return false;
  lex.drop();
  lex.drop();
  return true;
}

// Consumes the object that starts with `tok` without building it. Brackets are only counted, so
// this needs no stack per level and no heap beyond the token.
bool skipObject(Lexer& lex, Token& tok) {
  if (tok.type == TokType::End || tok.type == TokType::Error || isClose(tok.type)) return false;
  if (tok.type == TokType::Int) {
    uint16_t gen;
    takeRefTail(lex, tok, gen);
    return true;
  }
  if (!isOpen(tok.type)) return true;
  for (uint32_t open = 1; open > 0;) {
    if (!lex.next(tok)) return false;
    if (isOpen(tok.type)) {
      open++;
    } else if (isClose(tok.type)) {
      open--;
    }
  }
  return true;
}

// The lexer is just past `[`: passes the elements to `sink` one at a time, each built on its own
// and dropped, so the array costs no more heap than its largest element.
bool streamArray(Lexer& lex, ArraySink& sink, int depth) {
  const uint32_t outerBudget = lex.budget;
  Token tok;
  bool nested = false;
  bool ok = false;
  for (;;) {
    if (!lex.next(tok)) break;
    if (isClose(tok.type)) {
      if (!nested) {
        ok = true;
        break;
      }
      nested = false;
      sink.endNested();
      continue;
    }
    if (tok.type == TokType::ArrayOpen && !nested) {
      nested = true;
      continue;
    }
    Obj item;
    lex.budget = MAX_OBJECT_BYTES;
    if (!parseObjectFrom(lex, tok, item, depth + 2)) {
      if (tok.type == TokType::Keyword) continue;
      break;
    }
    sink.item(item, nested);
  }
  lex.budget = outerBudget;
  return ok;
}

// One container level: a single Token and the item being parsed, so nested arrays/dicts cost
// little stack per level.
bool parseContainer(Lexer& lex, bool isArray, Obj& out, int depth, const ParseFilter* filter) {
  out = lex.charge(PAYLOAD_BYTES) ? Obj::makeContainer(isArray ? ObjType::Array : ObjType::Dict) : Obj();
  if (isArray && filter && !filter->key && filter->sink) return streamArray(lex, *filter->sink, depth);
  Token tok;
  for (;;) {
    if (!lex.next(tok)) return false;
    if (isClose(tok.type)) return true;  // also a mismatched close: recover
    Obj item;
    if (isArray) {
      if (!parseObjectFrom(lex, tok, item, depth + 1)) {
        if (tok.type == TokType::Keyword) continue;
        return false;
      }
      if (out.payload && out.payload->items.size() < MAX_CONTAINER_ITEMS && lex.charge(ITEM_BYTES)) {
        out.payload->items.push_back(std::move(item));
      }
      continue;
    }
    if (tok.type != TokType::Name) continue;  // junk where a key belongs
    const bool filtered = filter && filter->key && tok.text == filter->key;
    if (isUnreadKey(tok.text) || (filter && filter->onlyKey && !filtered)) {
      if (!lex.next(tok)) return false;
      if (tok.type == TokType::DictClose) return true;
      if (!skipObject(lex, tok)) return false;
      continue;
    }
    Obj key = makeTextWithin(lex, ObjType::Name, tok.text);
    if (!lex.next(tok)) return false;
    if (tok.type == TokType::DictClose) return true;
    if (filtered && filter->sink && tok.type == TokType::ArrayOpen) {
      // Streamed: the key stays, with an empty array, so the caller can tell it was there.
      if (!streamArray(lex, *filter->sink, depth)) return false;
      item = lex.charge(PAYLOAD_BYTES) ? Obj::makeContainer(ObjType::Array) : Obj();
    } else if (!parseObjectFrom(lex, tok, item, depth + 1)) {
      if (tok.type == TokType::Keyword) continue;
      return false;
    }
    if (out.payload && !key.isNull() && out.payload->items.size() + 2 <= MAX_CONTAINER_ITEMS &&
        lex.charge(2 * ITEM_BYTES)) {
      out.payload->items.push_back(std::move(key));
      out.payload->items.push_back(std::move(item));
    }
  }
}
}  // namespace

bool parseObjectFrom(Lexer& lex, Token& t, Obj& out, int depth, const ParseFilter* filter) {
  out = Obj();
  if (depth == 0) lex.budget = MAX_OBJECT_BYTES;
  switch (t.type) {
    case TokType::End:
    case TokType::Error:
    case TokType::ArrayClose:
    case TokType::DictClose:
      return false;
    case TokType::Int: {
      uint16_t gen = 0;
      out = takeRefTail(lex, t, gen) ? Obj::makeRef(t.ival, gen) : Obj::makeInt(t.ival);
      return true;
    }
    case TokType::Real:
      out = Obj::makeReal(t.rval);
      return true;
    case TokType::Name:
      out = makeTextWithin(lex, ObjType::Name, t.text);
      return true;
    case TokType::String:
      out = makeTextWithin(lex, ObjType::String, t.text);
      return true;
    case TokType::Keyword:
      if (t.text == "true" || t.text == "false") {
        out.type = ObjType::Bool;
        out.b = t.text == "true";
        return true;
      }
      return t.text == "null";  // anything else is an operator or structural keyword
    case TokType::ArrayOpen:
    case TokType::DictOpen:
      if (depth >= MAX_NESTING) return false;
      return parseContainer(lex, t.type == TokType::ArrayOpen, out, depth, filter);
  }
  return false;
}

// ---------------------------------------------------------------- Text strings

void appendUtf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x110000) {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

namespace {
// PDFDocEncoding differs from Latin-1 in 0x18..0x1F and 0x80..0x9F.
constexpr uint16_t PDFDOC_18[8] = {0x02D8, 0x02C7, 0x02C6, 0x02D9, 0x02DD, 0x02DB, 0x02DA, 0x02DC};
constexpr uint16_t PDFDOC_80[32] = {0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044,
                                    0x2039, 0x203A, 0x2212, 0x2030, 0x201E, 0x201C, 0x201D, 0x2018,
                                    0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141, 0x0152, 0x0160,
                                    0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD};
}  // namespace

std::string textStringToUtf8(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
  const size_t n = raw.size();
  if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
    for (size_t k = 2; k + 1 < n; k += 2) {
      uint32_t cp = (p[k] << 8) | p[k + 1];
      if (cp >= 0xD800 && cp < 0xDC00 && k + 3 < n) {
        const uint32_t lo = (p[k + 2] << 8) | p[k + 3];
        if (lo >= 0xDC00 && lo < 0xE000) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          k += 2;
        }
      }
      appendUtf8(out, cp);
    }
    return out;
  }
  if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return raw.substr(3);
  for (size_t k = 0; k < n; k++) {
    const uint8_t c = p[k];
    if (c >= 0x18 && c <= 0x1F) {
      appendUtf8(out, PDFDOC_18[c - 0x18]);
    } else if (c >= 0x80 && c <= 0x9F) {
      appendUtf8(out, PDFDOC_80[c - 0x80]);
    } else {
      appendUtf8(out, c);
    }
  }
  return out;
}

}  // namespace pdf
