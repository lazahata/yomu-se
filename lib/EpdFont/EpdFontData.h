#pragma once

#include <cstdint>

namespace fp4 {
constexpr int FRAC_BITS = 4;
constexpr int32_t HALF = 1 << (FRAC_BITS - 1);

constexpr int toPixel(const int32_t fp) { return static_cast<int>((fp + HALF) >> FRAC_BITS); }
}  // namespace fp4

typedef struct {
  uint8_t width;
  uint8_t height;
  uint16_t advanceX;  // 12.4 fixed-point pixels
  int16_t left;
  int16_t top;
  uint16_t dataLength;
  uint32_t dataOffset;
} EpdGlyph;

typedef struct {
  uint32_t compressedOffset;
  uint32_t compressedSize;
  uint32_t uncompressedSize;
  uint16_t glyphCount;
  uint32_t firstGlyphIndex;
} EpdFontGroup;

typedef struct {
  uint32_t first;
  uint32_t last;
  uint32_t offset;
} EpdUnicodeInterval;

typedef struct __attribute__((packed)) {
  uint16_t codepoint;
  uint8_t classId;
} EpdKernClassEntry;

typedef struct __attribute__((packed)) {
  uint32_t pair;
  uint32_t ligatureCp;
} EpdLigaturePair;

typedef struct {
  const uint8_t* bitmap;
  const EpdGlyph* glyph;
  const EpdUnicodeInterval* intervals;
  uint32_t intervalCount;
  uint8_t advanceY;
  int ascender;
  int descender;
  bool is2Bit;
  const EpdFontGroup* groups;
  uint16_t groupCount;
  const uint16_t* glyphToGroup;
  const EpdKernClassEntry* kernLeftClasses;
  const EpdKernClassEntry* kernRightClasses;
  const int8_t* kernMatrix;  // 4.4 fixed-point pixels
  uint16_t kernLeftEntryCount;
  uint16_t kernRightEntryCount;
  uint8_t kernLeftClassCount;
  uint8_t kernRightClassCount;
  const EpdLigaturePair* ligaturePairs;
  uint32_t ligaturePairCount;
} EpdFontData;
