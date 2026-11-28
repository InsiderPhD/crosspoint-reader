#include "JsonText.h"

// The firmware's deserializeJson() and serializeJson() calls, but for two that need a writer or a
// reader of their own: CrossPointSettings' FNV hasher and PluginCatalogActivity's file reader.

DeserializationError JsonText::parse(JsonDocument& doc, const char* text, const size_t length) {
  return deserializeJson(doc, text, length);
}

DeserializationError JsonText::parse(JsonDocument& doc, const char* text, const size_t length, const Filter filter) {
  return deserializeJson(doc, text, length, filter);
}

DeserializationError JsonText::parseInPlace(JsonDocument& doc, char* text, const size_t length,
                                            const NestingLimit nesting) {
  return deserializeJson(doc, text, length, nesting);
}

DeserializationError JsonText::parseInPlace(JsonDocument& doc, char* text, const size_t length, const Filter filter) {
  return deserializeJson(doc, text, length, filter);
}

size_t JsonText::measure(const JsonVariantConst value) { return measureJson(value); }

// Measured, then written into the string's own buffer by the char-buffer writer below, rather than
// by ArduinoJson's std::string writer: one serializer loop fewer in the image (Witchhunt: X3 -458 B),
// and one sized allocation instead of push_back growth. Cleared first, as that writer clears.
size_t JsonText::write(const JsonVariantConst value, std::string& out) {
  out.clear();
  const size_t length = measureJson(value);
  out.resize(length);
  // The NUL the writer ends with lands on out[size()], which holds one already.
  return serializeJson(value, out.data(), length + 1);
}

size_t JsonText::write(const JsonVariantConst value, char* buffer, const size_t size) {
  return serializeJson(value, buffer, size);
}

size_t JsonText::write(const JsonVariantConst value, String& out) { return serializeJson(value, out); }
