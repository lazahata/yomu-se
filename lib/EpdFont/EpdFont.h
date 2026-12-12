#pragma once

#include "EpdFontData.h"

class EpdFont {
 public:
  const EpdFontData* data;
  explicit EpdFont(const EpdFontData* data) : data(data) {}

  const EpdGlyph* getGlyph(uint32_t cp) const;
  bool hasCodepoint(uint32_t cp) const;
  int8_t getKerning(uint32_t leftCp, uint32_t rightCp) const;
  uint32_t applyLigatures(uint32_t cp, const char*& text) const;
};
