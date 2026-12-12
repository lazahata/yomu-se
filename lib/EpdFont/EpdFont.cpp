#include "EpdFont.h"

#include <Utf8.h>

#include <algorithm>

namespace {

uint8_t lookupKernClass(const EpdKernClassEntry* entries, const uint16_t count, const uint32_t cp) {
  if (!entries || count == 0 || cp > 0xFFFF) {
    return 0;
  }
  const auto target = static_cast<uint16_t>(cp);
  const auto* end = entries + count;
  const auto it = std::lower_bound(
      entries, end, target, [](const EpdKernClassEntry& entry, const uint16_t value) { return entry.codepoint < value; });
  return (it != end && it->codepoint == target) ? it->classId : 0;
}

uint32_t lookupLigature(const EpdFontData* data, const uint32_t leftCp, const uint32_t rightCp) {
  if (!data || !data->ligaturePairs || data->ligaturePairCount == 0 || leftCp > 0xFFFF || rightCp > 0xFFFF) {
    return 0;
  }
  const uint32_t key = (leftCp << 16) | rightCp;
  const auto* pairs = data->ligaturePairs;
  const auto* end = pairs + data->ligaturePairCount;
  const auto it = std::lower_bound(
      pairs, end, key, [](const EpdLigaturePair& pair, const uint32_t value) { return pair.pair < value; });
  return (it != end && it->pair == key) ? it->ligatureCp : 0;
}

}  // namespace

int8_t EpdFont::getKerning(const uint32_t leftCp, const uint32_t rightCp) const {
  if (!data || !data->kernMatrix || utf8IsCjkBreakable(leftCp) || utf8IsCjkBreakable(rightCp)) {
    return 0;
  }
  const uint8_t lc = lookupKernClass(data->kernLeftClasses, data->kernLeftEntryCount, leftCp);
  if (lc == 0 || lc > data->kernLeftClassCount) return 0;
  const uint8_t rc = lookupKernClass(data->kernRightClasses, data->kernRightEntryCount, rightCp);
  if (rc == 0 || rc > data->kernRightClassCount) return 0;
  return data->kernMatrix[(lc - 1) * data->kernRightClassCount + (rc - 1)];
}

uint32_t EpdFont::applyLigatures(uint32_t cp, const char*& text) const {
  if (!data || !data->ligaturePairs || data->ligaturePairCount == 0) {
    return cp;
  }
  while (true) {
    const auto* saved = text;
    const uint32_t nextCp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text));
    if (nextCp == 0) {
      break;
    }
    const uint32_t lig = lookupLigature(data, cp, nextCp);
    if (lig == 0) {
      text = saved;
      break;
    }
    cp = lig;
  }
  return cp;
}

const EpdGlyph* EpdFont::getGlyph(const uint32_t cp) const {
  if (!data || data->intervalCount == 0 || !data->intervals || !data->glyph) {
    return nullptr;
  }
  const auto* intervals = data->intervals;
  const auto* end = intervals + data->intervalCount;
  const auto it = std::upper_bound(
      intervals, end, cp, [](const uint32_t value, const EpdUnicodeInterval& interval) { return value < interval.first; });
  if (it != intervals) {
    const auto& interval = *(it - 1);
    if (cp <= interval.last) {
      return &data->glyph[interval.offset + (cp - interval.first)];
    }
  }
  return cp != REPLACEMENT_GLYPH ? getGlyph(REPLACEMENT_GLYPH) : nullptr;
}

bool EpdFont::hasCodepoint(const uint32_t cp) const {
  if (!data || data->intervalCount == 0 || !data->intervals) {
    return false;
  }
  const auto* intervals = data->intervals;
  const auto* end = intervals + data->intervalCount;
  const auto it = std::upper_bound(
      intervals, end, cp, [](const uint32_t value, const EpdUnicodeInterval& interval) { return value < interval.first; });
  return it != intervals && cp <= (it - 1)->last;
}
