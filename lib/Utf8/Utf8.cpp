#include "Utf8.h"

namespace {

int utf8CodepointLen(const unsigned char c) {
  if (c < 0x80) return 1;
  if ((c >> 5) == 0x6) return 2;
  if ((c >> 4) == 0xE) return 3;
  if ((c >> 3) == 0x1E) return 4;
  return 1;
}

}  // namespace

uint32_t utf8NextCodepoint(const unsigned char** string) {
  if (**string == 0) {
    return 0;
  }

  const unsigned char lead = **string;
  const int bytes = utf8CodepointLen(lead);
  const uint8_t* chr = *string;

  if (bytes == 1 && lead >= 0x80) {
    (*string)++;
    return REPLACEMENT_GLYPH;
  }
  if (bytes == 1) {
    (*string)++;
    return chr[0];
  }

  for (int i = 1; i < bytes; ++i) {
    if ((chr[i] & 0xC0) != 0x80) {
      *string += i;
      return REPLACEMENT_GLYPH;
    }
  }

  uint32_t cp = chr[0] & ((1 << (7 - bytes)) - 1);
  for (int i = 1; i < bytes; ++i) {
    cp = (cp << 6) | (chr[i] & 0x3F);
  }

  const bool overlong = (bytes == 2 && cp < 0x80) || (bytes == 3 && cp < 0x800) || (bytes == 4 && cp < 0x10000);
  const bool surrogate = (cp >= 0xD800 && cp <= 0xDFFF);
  if (overlong || surrogate || cp > 0x10FFFF) {
    (*string)++;
    return REPLACEMENT_GLYPH;
  }

  *string += bytes;
  return cp;
}

int utf8SafeTruncateBuffer(const char* buf, const int len) {
  if (len <= 0) {
    return 0;
  }
  int leadPos = len - 1;
  while (leadPos > 0 && (static_cast<uint8_t>(buf[leadPos]) & 0xC0) == 0x80) {
    --leadPos;
  }
  const int expectedLen = utf8CodepointLen(static_cast<unsigned char>(buf[leadPos]));
  return (len - leadPos) < expectedLen ? leadPos : len;
}
