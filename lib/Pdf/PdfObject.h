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
constexpr int MAX_NESTING = 16;  // real files nest 5-6 deep; each level costs stack
// What one parsed object may take on the heap, counted as it costs on the device: an array that
// never closes (a damaged file) or an unusually large dictionary is cut off here, since a failed
// vector growth cannot be caught without exceptions. A page or font dictionary is 2-8 KB.
constexpr uint32_t MAX_OBJECT_BYTES = 32768;
// Items of one array or dictionary (key and value both count). A vector doubles as it grows and
// holds the old block until the new one is filled: at this limit that is 12 KB next to 24 KB.
constexpr size_t MAX_CONTAINER_ITEMS = 2048;
constexpr uint32_t ITEM_BYTES = 12;       // one Obj
constexpr uint32_t PAYLOAD_BYTES = 44;    // one Payload and its heap block header
constexpr size_t INLINE_TEXT_BYTES = 15;  // text this short lives inside the Payload

// Receives the elements of one array as they are parsed, for the arrays that are too large to hold
// as a tree: /W of a composite font and /Kids of a flat page tree. Elements of an array nested one
// level down arrive with `nested` set, followed by endNested(); deeper ones arrive built.
// A sink must not load objects itself: the parse that calls it is still reading one.
class ArraySink {
 public:
  virtual void item(const Obj& value, bool nested) = 0;
  virtual void endNested() {}

 protected:
  ~ArraySink() = default;
};

// What a parse does with the outermost object instead of building all of it.
struct ParseFilter {
  const char* key = nullptr;  // the dictionary key `sink` and `onlyKey` are about; nullptr: the object itself
  ArraySink* sink = nullptr;  // the array there goes to the sink and is left empty in the tree
  bool onlyKey = false;       // the values of all other keys are skipped
};

class Lexer {
 public:
  explicit Lexer(ByteReader& source, uint32_t startOffset = 0) : source(source), pos(startOffset) {}

  // Content streams have no indirect references; turning detection off stops `1 0 R`-style
  // look-ahead from reading past operators.
  bool allowRefs = true;
  // Whitespace and comment bytes allowed in front of one token; past that the token is an Error.
  // Unlimited by default. An object load sets it: an offset into a zero-filled stretch of a
  // damaged file would otherwise be read through to wherever the zeros end.
  uint32_t maxSkip = 0xFFFFFFFFu;
  // Heap left for the object being parsed (see MAX_OBJECT_BYTES); the parser resets it per object.
  uint32_t budget = MAX_OBJECT_BYTES;
  // Takes `cost` from the budget; false (and nothing taken) when it does not fit.
  bool charge(uint32_t cost) {
    if (cost > budget) return false;
    budget -= cost;
    return true;
  }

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

// Parses one object. Returns false on a syntax error or End. Allocation failures, and values past
// the object's heap budget, yield Null values rather than errors, so a damaged dictionary degrades
// instead of aborting. Values of keys nothing reads and that can be very large (/PieceInfo) are
// skipped at any depth. `filter` applies to the outermost object only.
bool parseObject(Lexer& lex, Obj& out, int depth = 0, const ParseFilter* filter = nullptr);
// Parses an object whose first token was already consumed into `first`.
bool parseObjectFrom(Lexer& lex, Token& first, Obj& out, int depth = 0, const ParseFilter* filter = nullptr);

// Decodes a PDF text string (UTF-16BE with BOM, UTF-8 with BOM, else PDFDocEncoding) to UTF-8.
std::string textStringToUtf8(const std::string& raw);
void appendUtf8(std::string& out, uint32_t cp);

}  // namespace pdf
