#pragma once

#include <EpdFont.h>
#include <HalDisplay.h>

#include <cstdint>

// Portrait drawing surface. Panel is landscape (792×528); logical size is swapped (528×792).
class Gfx {
 public:
  explicit Gfx(HalDisplay& display);

  void begin();

  int width() const { return logicalWidth; }
  int height() const { return logicalHeight; }
  uint16_t stride() const { return panelWidthBytes; }
  int fbWidth() const { return panelWidth; }
  int fbHeight() const { return panelHeight; }

  void insertFont(int id, const EpdFont* font);
  const EpdFont* font(int id) const;
  // Used when the UI face has no glyph (Jōyō + kana packed in firmware).
  void setFallbackFont(const EpdFont* font);

  void clear(bool black = false);
  void drawPixel(int x, int y, bool black);
  void fillRect(int x, int y, int w, int h, bool black);
  void drawText(int fontId, int x, int y, const char* text, bool black = true);
  void drawCenteredText(int fontId, int y, const char* text, bool black = true);
  // One UI-font glyph at the same y as drawText. Returns advance, or 0 if missing.
  int drawCodepoint(int fontId, int x, int y, uint32_t cp, bool black = true);
  int textWidth(int fontId, const char* text) const;
  int lineHeight(int fontId) const;

  void present(HalDisplay::RefreshMode mode = HalDisplay::FAST_REFRESH);

  uint8_t* frameBuffer() const { return fb; }

 private:
  static constexpr int kMaxFonts = 4;

  HalDisplay& panel;
  uint8_t* fb = nullptr;
  uint16_t panelWidth = 0;
  uint16_t panelHeight = 0;
  uint16_t panelWidthBytes = 0;
  int logicalWidth = 0;
  int logicalHeight = 0;

  struct FontSlot {
    int id = 0;
    const EpdFont* font = nullptr;
  };
  FontSlot fonts[kMaxFonts]{};
  const EpdFont* fallbackFont = nullptr;

  void toPanel(int x, int y, int& phyX, int& phyY) const;
  const EpdFont* faceFor(int fontId, uint32_t cp) const;
  void blitGlyph(const EpdFontData* data, const EpdGlyph* glyph, int gx0, int gy0, bool black);
};
