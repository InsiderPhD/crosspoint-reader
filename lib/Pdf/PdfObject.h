#pragma once

// PDF object model, lexer and parser. Objects are small trees: a 12-byte Obj per value, with names,
// strings, arrays and dictionaries in a separately allocated payload so numbers and references
// (most of an array like /Kids or /W) cost nothing extra.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "PdfStream.h"

namespace pdf {

enum class ObjType : uint8_t { Null, Bool, Int, Real, Name, String, Array, Dict, Ref };

struct Obj {
  struct Payload {
    std::string text;        // Name (decoded) or String (raw bytes)
    std::vector<Obj> items;  // Array items; Dict as key, value, key, value… (keys are Names)
  };

  ObjType type = ObjType::Null;
  uint16_t gen = 0;  // Ref generation
  union {
    bool b;
    int32_t i;  // Int, or Ref object number
    float r;
  };
  std::unique_ptr<Payload> payload;

  Obj() : i(0) {}
  Obj(Obj&&) noexcept = default;
  Obj& operator=(Obj&&) noexcept = default;

  static Obj makeInt(int32_t v);
  static Obj makeReal(float v);
  static Obj makeRef(int32_t num, uint16_t gen);
  // Allocating constructors: return a Null object when the payload allocation fails.
  static Obj makeText(ObjType t, const std::string& s);
  static Obj makeContainer(ObjType t);

  bool isNull() const { return type == ObjType::Null; }
  bool isNumber() const { return type == ObjType::Int || type == ObjType::Real; }
  bool isName() const { return type == ObjType::Name; }
  bool isName(const char* n) const;
  bool isString() const { return type == ObjType::String; }
  bool isArray() const { return type == ObjType::Array; }
  bool isDict() const { return type == ObjType::Dict; }
  bool isRef() const { return type == ObjType::Ref; }

  float number(float fallback = 0) const;
  int32_t integer(int32_t fallback = 0) const;
  const std::string& text() const;  // Name/String bytes, else empty

  // Arrays
  size_t size() const { return payload && type == ObjType::Array ? payload->items.size() : 0; }
  const Obj& at(size_t idx) const;

  // Dicts
  const Obj* get(const char* key) const;  // nullptr when absent
  size_t dictSize() const { return payload && type == ObjType::Dict ? payload->items.size() / 2 : 0; }
  const Obj& keyAt(size_t idx) const;
  const Obj& valueAt(size_t idx) const;
  Obj* getMutable(const char* key);

  static const Obj& null();
};

enum class TokType : uint8_t {
  End,
  Error,
  Int,
  Real,
  Name,
  String,
  ArrayOpen,
  ArrayClose,
  DictOpen,
  DictClose,
  Keyword,
};

struct Token {
  TokType type = TokType::End;
  int32_t ival = 0;
  float rval = 0;
  std::string text;     // Name, String, Keyword
  uint32_t offset = 0;  // byte position of the token start (only meaningful over a FileRangeReader)
};

constexpr size_t MAX_STRING_BYTES = 32768;
constexpr size_t MAX_CONTAINER_ITEMS = 32768;
constexpr int MAX_NESTING = 16;  // real files nest 5-6 deep; each level costs stack

class Lexer {
 public:
  explicit Lexer(ByteReader& source, uint32_t startOffset = 0) : source(source), pos(startOffset) {}

  // Content streams have no indirect references; turning detection off stops `1 0 R`-style
  // look-ahead from reading past operators.
  bool allowRefs = true;

  // Next token. A peeked token is returned first.
  bool next(Token& out);
  // Discards the next token.
  void drop();
  // Look at the token `ahead` (0 or 1) positions ahead without consuming it.
  const Token& peek(int ahead = 0);
  // Raw byte access (after a keyword such as `stream` or `ID`); drops nothing that was peeked as
  // a byte, but must not be called while tokens are peeked.
  int rawGet();
  uint32_t position() const { return pos; }

 private:
  int getc();
  int peekc();
  void scan(Token& t);
  void scanLiteralString(Token& t);
  void scanHexString(Token& t);
  void scanName(Token& t);
  void scanNumberOrKeyword(Token& t, int first);

  ByteReader& source;
  uint32_t pos;
  int pushback = -2;  // -2 = empty
  Token queue[2];
  int queued = 0;
};

// Parses one object. Returns false on a syntax error or End. Allocation failures yield Null
// values rather than errors, so a damaged dictionary degrades instead of aborting.
bool parseObject(Lexer& lex, Obj& out, int depth = 0);
// Parses an object whose first token was already consumed into `first`.
bool parseObjectFrom(Lexer& lex, Token& first, Obj& out, int depth = 0);

// Decodes a PDF text string (UTF-16BE with BOM, UTF-8 with BOM, else PDFDocEncoding) to UTF-8.
std::string textStringToUtf8(const std::string& raw);
void appendUtf8(std::string& out, uint32_t cp);

}  // namespace pdf
