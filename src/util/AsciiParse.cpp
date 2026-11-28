#include "AsciiParse.h"

#include <climits>

namespace ascii_parse {

bool decimalInt(const char*& text, int& out) {
  const char* p = text;
  while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++;
  bool negative = false;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
    p++;
  }
  if (*p < '0' || *p > '9') return false;
  long value = 0;
  while (*p >= '0' && *p <= '9') {
    value = value * 10 + (*p - '0');
    if (value > INT_MAX) return false;
    p++;
  }
  out = static_cast<int>(negative ? -value : value);
  text = p;
  return true;
}

size_t decimalFields(const char*& text, const char separator, int* out, const size_t count) {
  if (text == nullptr) return 0;
  size_t n = 0;
  while (n < count) {
    const char* p = text;
    if (n > 0) {
      if (*p != separator) break;
      p++;
    }
    if (!decimalInt(p, out[n])) break;
    text = p;
    n++;
  }
  return n;
}

}  // namespace ascii_parse
