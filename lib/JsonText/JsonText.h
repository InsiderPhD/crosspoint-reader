#pragma once

// WString.h first: on the simulator it is what enables ArduinoJson's String support, and it must be
// seen before ArduinoJson.h decides (the device core defines ARDUINO, so there it is on anyway).
#include <WString.h>
// clang-format off
#include <ArduinoJson.h>
// clang-format on

#include <cstddef>
#include <cstring>
#include <string>

// The firmware's one way to parse JSON text and to write it.
//
// ArduinoJson's parser and serializer are templates over the input and the output type, and every
// file that calls deserializeJson() or serializeJson() compiles its own: one set of functions per
// type (std::string, String, const char*, char* ...), and at -Os a further private copy of the main
// loop in each calling file. On the X3 the parser alone came to 14 KB of flash. Every parse and
// every write goes through the functions below instead, defined in one file, so the firmware
// carries each once. (Ported from Witchhunt Reader lib/Serialization/JsonText.h.)
//
// Two parsers are kept on purpose, because they differ in what the document holds afterwards:
//  - parse(): read-only input. The document copies every string it keeps, so it outlives the text.
//  - parseInPlace(): a writable buffer. ArduinoJson's zero-copy mode rewrites the buffer (NULs at
//    string ends, escapes undone) and the document points into it, so nothing is duplicated and
//    the buffer must outlive the document. This is what deserializeJson() does for a char*.
// A site that today hands deserializeJson() a char* keeps that behaviour by calling parseInPlace().
namespace JsonText {

using Filter = DeserializationOption::Filter;
using NestingLimit = DeserializationOption::NestingLimit;

// ---- Parsing: the same results as deserializeJson() on the same text. ----

// The input is read up to `length` (a C string up to its NUL), never written.
DeserializationError parse(JsonDocument& doc, const char* text, size_t length);
DeserializationError parse(JsonDocument& doc, const char* text, size_t length, Filter filter);

inline DeserializationError parse(JsonDocument& doc, const char* text) {
  return parse(doc, text, text != nullptr ? std::strlen(text) : 0);
}
inline DeserializationError parse(JsonDocument& doc, const char* text, const Filter filter) {
  return parse(doc, text, text != nullptr ? std::strlen(text) : 0, filter);
}

// Any string with c_str() and length(): std::string and Arduino's String, without including
// WString.h here.
template <typename Text>
auto parse(JsonDocument& doc, const Text& text) -> decltype(text.c_str(), text.length(), DeserializationError()) {
  return parse(doc, text.c_str(), text.length());
}
template <typename Text>
auto parse(JsonDocument& doc, const Text& text, const Filter filter)
    -> decltype(text.c_str(), text.length(), DeserializationError()) {
  return parse(doc, text.c_str(), text.length(), filter);
}

// Zero-copy: `text` is rewritten and the document refers into it (see above).
DeserializationError parseInPlace(JsonDocument& doc, char* text, size_t length, NestingLimit nesting = NestingLimit());
DeserializationError parseInPlace(JsonDocument& doc, char* text, size_t length, Filter filter);

inline DeserializationError parseInPlace(JsonDocument& doc, char* text) {
  return parseInPlace(doc, text, text != nullptr ? std::strlen(text) : 0);
}
inline DeserializationError parseInPlace(JsonDocument& doc, char* text, const Filter filter) {
  return parseInPlace(doc, text, text != nullptr ? std::strlen(text) : 0, filter);
}

// Read in pieces from a source that is not in memory (a response spooled to the card): `read`
// fills up to `size` bytes of `out` and returns how many, 0 at the end. The document copies every
// string it keeps, as parse() does. The reader takes the source 128 bytes at a time, so the source
// is called once per fragment, not once per byte. A plain function and a context, not a
// std::function, and one instantiation of ArduinoJson's stream parser for the whole firmware.
using ReadFn = size_t (*)(void* ctx, char* out, size_t size);
DeserializationError parseStream(JsonDocument& doc, ReadFn read, void* ctx, NestingLimit nesting = NestingLimit());

// ---- Writing: what serializeJson() and measureJson() give for the same value. ----

// The bytes write() gives for `value`, without writing them.
size_t measure(JsonVariantConst value);
// Replaces the contents of `out`, as serializeJson() does for a string; the bytes written.
size_t write(JsonVariantConst value, std::string& out);
// Into `buffer`, NUL-terminated and cut at `size` - 1 bytes; the bytes written.
size_t write(JsonVariantConst value, char* buffer, size_t size);
// Replaces the contents of `out`, as serializeJson() does for a String; the bytes written.
size_t write(JsonVariantConst value, String& out);

}  // namespace JsonText
