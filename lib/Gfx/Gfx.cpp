#include "Gfx.h"

#include <Logging.h>
#include <Utf8.h>

#include <cassert>
#include <cstring>

Gfx::Gfx(HalDisplay& display) : panel(display) {}

void Gfx::begin() {
  fb = panel.getFrameBuffer();
  assert(fb != nullptr && "framebuffer missing");
  panelWidth = panel.getDisplayWidth();
  panelHeight = panel.getDisplayHeight();
  panelWidthBytes = panel.getDisplayWidthBytes();
  logicalWidth = panelHeight;
  logicalHeight = panelWidth;
  LOG_INF("GFX", "Panel %ux%u, logical %dx%d", panelWidth, panelHeight, logicalWidth, logicalHeight);
}

void Gfx::insertFont(const int id, const EpdFont* font) {
  for (auto& slot : fonts) {
    if (slot.font == nullptr || slot.id == id) {
      slot.id = id;
      slot.font = font;
      return;
    }
  }
  LOG_ERR("GFX", "Font table full, dropped id %d", id);
}

const EpdFont* Gfx::font(const int id) const {
  for (const auto& slot : fonts) {
    if (slot.font && slot.id == id) {
      return slot.font;
    }
  }
  return nullptr;
}

void Gfx::setFallbackFont(const EpdFont* font) { fallbackFont = font; }

const EpdFont* Gfx::faceFor(const int fontId, const uint32_t cp) const {
  const EpdFont* primary = font(fontId);
  if (primary && primary->hasCodepoint(cp)) {
    return primary;
  }
  if (fallbackFont && fallbackFont->hasCodepoint(cp)) {
    return fallbackFont;
  }
  return primary;
}

void Gfx::blitGlyph(const EpdFontData* data, const EpdGlyph* glyph, const int gx0, const int gy0, const bool black) {
  if (!fb || !data || !data->bitmap || !glyph || glyph->width == 0 || glyph->height == 0) {
    return;
  }
  const uint8_t* bitmap = &data->bitmap[glyph->dataOffset];
  int pixelPosition = 0;
  for (int gy = 0; gy < glyph->height; ++gy) {
    const int phyX = gy0 + gy;
    if (phyX < 0 || phyX >= panelWidth) {
      pixelPosition += glyph->width;
      continue;
    }
    const size_t byteCol = static_cast<size_t>(phyX >> 3);
    const uint8_t bitMask = static_cast<uint8_t>(1u << (7 - (phyX & 7)));
    const uint8_t clearMask = static_cast<uint8_t>(~bitMask);
    for (int gx = 0; gx < glyph->width; ++gx, ++pixelPosition) {
      const int phyY = gx0 + gx;
      if (phyY < 0 || phyY >= panelHeight) {
        continue;
      }
      const uint8_t byte = bitmap[pixelPosition >> 3];
      const uint8_t bit = static_cast<uint8_t>(7 - (pixelPosition & 7));
      if ((byte >> bit) & 1) {
        uint8_t& dst = fb[static_cast<size_t>(phyY) * panelWidthBytes + byteCol];
        if (black) {
          dst &= clearMask;
        } else {
          dst |= bitMask;
        }
      }
    }
  }
}

void Gfx::toPanel(const int x, const int y, int& phyX, int& phyY) const {
  // Framebuffer rows are stored in panel wire order (top-to-bottom as sent to DTM1/DTM2).
  phyX = y;
  phyY = x;
}

void Gfx::clear(const bool black) { panel.clearScreen(black ? 0x00 : 0xFF); }

void Gfx::drawPixel(const int x, const int y, const bool black) {
  if (!fb) {
    return;
  }
  int phyX = 0;
  int phyY = 0;
  toPanel(x, y, phyX, phyY);
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) {
    return;
  }
  const uint32_t byteIndex = static_cast<uint32_t>(phyY) * panelWidthBytes + static_cast<uint32_t>(phyX / 8);
  const uint8_t bit = static_cast<uint8_t>(7 - (phyX % 8));
  if (black) {
    fb[byteIndex] &= static_cast<uint8_t>(~(1u << bit));
  } else {
    fb[byteIndex] |= static_cast<uint8_t>(1u << bit);
  }
}

void Gfx::fillRect(int x, int y, int w, int h, const bool black) {
  if (!fb || w <= 0 || h <= 0) {
    return;
  }
  if (x < 0) {
    w += x;
    x = 0;
  }
  if (y < 0) {
    h += y;
    y = 0;
  }
  if (x + w > logicalWidth) {
    w = logicalWidth - x;
  }
  if (y + h > logicalHeight) {
    h = logicalHeight - y;
  }
  if (w <= 0 || h <= 0) {
    return;
  }

  // With phyX = y and phyY = x, each logical column xx is one contiguous bit
  // span [y, y + h) inside framebuffer row xx.
  const int firstBit = y;
  const int lastBit = y + h - 1;
  const size_t firstByte = static_cast<size_t>(firstBit >> 3);
  const size_t lastByte = static_cast<size_t>(lastBit >> 3);
  const uint8_t firstMask = static_cast<uint8_t>(0xFFu >> (firstBit & 7));
  const uint8_t lastMask = static_cast<uint8_t>(0xFFu << (7 - (lastBit & 7)));

  uint8_t* row = fb + static_cast<size_t>(x) * panelWidthBytes;
  if (firstByte == lastByte) {
    const uint8_t mask = static_cast<uint8_t>(firstMask & lastMask);
    const uint8_t clearMask = static_cast<uint8_t>(~mask);
    for (int r = 0; r < w; ++r, row += panelWidthBytes) {
      if (black) {
        row[firstByte] &= clearMask;
      } else {
        row[firstByte] |= mask;
      }
    }
    return;
  }

  const size_t midCount = lastByte - firstByte - 1;
  const uint8_t fillVal = black ? 0x00 : 0xFF;
  const uint8_t clearFirst = static_cast<uint8_t>(~firstMask);
  const uint8_t clearLast = static_cast<uint8_t>(~lastMask);
  for (int r = 0; r < w; ++r, row += panelWidthBytes) {
    if (black) {
      row[firstByte] &= clearFirst;
      if (midCount > 0) {
        memset(row + firstByte + 1, fillVal, midCount);
      }
      row[lastByte] &= clearLast;
    } else {
      row[firstByte] |= firstMask;
      if (midCount > 0) {
        memset(row + firstByte + 1, fillVal, midCount);
      }
      row[lastByte] |= lastMask;
    }
  }
}

template <typename Fn>
void Gfx::forEachGlyph(const int fontId, const EpdFont* primary, const char* text, Fn&& fn) const {
  int cursorX = 0;
  int32_t prevAdvanceFP = 0;
  uint32_t prevCp = 0;
  const EpdFont* prevFace = nullptr;
  const char* cursor = text;
  uint32_t cp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
    if (utf8IsCombiningMark(cp)) {
      continue;
    }
    cp = primary->applyLigatures(cp, cursor);
    const EpdFont* face = faceFor(fontId, cp);
    if (prevCp != 0) {
      const int8_t kern = (face == prevFace && face) ? face->getKerning(prevCp, cp) : 0;
      cursorX += fp4::toPixel(prevAdvanceFP + kern);
    }
    const EpdGlyph* glyph = face ? face->getGlyph(cp) : nullptr;
    prevAdvanceFP = glyph ? glyph->advanceX : 0;
    if (glyph) {
      fn(face->data, glyph, cursorX);
    }
    prevCp = cp;
    prevFace = face;
  }
}

void Gfx::drawText(const int fontId, const int x, const int y, const char* text, const bool black) {
  if (!text || *text == '\0') {
    return;
  }
  const EpdFont* primary = font(fontId);
  if (!primary) {
    LOG_ERR("GFX", "Font %d missing", fontId);
    return;
  }
  const int yPos = y + primary->data->ascender;
  forEachGlyph(fontId, primary, text, [&](const EpdFontData* data, const EpdGlyph* glyph, const int cursorX) {
    blitGlyph(data, glyph, x + cursorX + glyph->left, yPos - glyph->top, black);
  });
}

void Gfx::drawCenteredText(const int fontId, const int y, const char* text, const bool black) {
  const int w = textWidth(fontId, text);
  drawText(fontId, (logicalWidth - w) / 2, y, text, black);
}

int Gfx::textWidth(const int fontId, const char* text) const {
  const EpdFont* primary = font(fontId);
  if (!primary || !text) {
    return 0;
  }
  int minX = 0;
  int maxX = 0;
  bool any = false;
  forEachGlyph(fontId, primary, text, [&](const EpdFontData*, const EpdGlyph* glyph, const int cursorX) {
    const int gx0 = cursorX + glyph->left;
    const int gx1 = gx0 + glyph->width;
    if (!any) {
      minX = gx0;
      maxX = gx1;
      any = true;
    } else {
      if (gx0 < minX) minX = gx0;
      if (gx1 > maxX) maxX = gx1;
    }
  });
  return any ? maxX - minX : 0;
}

int Gfx::lineHeight(const int fontId) const {
  const EpdFont* primary = font(fontId);
  return primary ? primary->data->advanceY : 16;
}

void Gfx::present(const HalDisplay::RefreshMode mode) { panel.displayBuffer(mode); }
