#pragma once

#include <Gfx.h>

#include <algorithm>
#include <cstdint>

#include "app/MappedInput.h"
#include "ui/fontIds.h"

// Shared UI layout constants and lightweight widgets (menus, scrollable lists,
// 2D keypads, centered status panels, and the top status bar).
namespace ui {

inline constexpr int kHeaderY = 8;
inline constexpr int kFooterOffset = 40;

inline int wrapIndex(const int index, const int delta, const int count) {
  if (count <= 0) {
    return 0;
  }
  return ((index + delta) % count + count) % count;
}

inline bool applyDelta(int& index, const int delta, const int count) {
  if (delta == 0 || count <= 1) {
    return false;
  }
  const int next = wrapIndex(index, delta, count);
  if (next == index) {
    return false;
  }
  index = next;
  return true;
}

inline void followWindow(int& window, const int index, const int rows) {
  if (rows <= 0) {
    window = 0;
    return;
  }
  if (index < window) {
    window = index;
  } else if (index >= window + rows) {
    window = index - rows + 1;
  }
}

void drawMenuRow(Gfx& gfx, int y, int rowH, const char* label, bool selected);
void drawMenu(Gfx& gfx, int startY, const char* const* labels, int count, int selected);
void drawRow(Gfx& gfx, int y, int rowH, const char* label, bool selected);

// Draws a vertically scrolled list of `count` items using `getLabel(index)`.
template <typename LabelFn>
void drawWindowedList(Gfx& gfx, const int top, const int bottomPad, const int count, const int index, int& window,
                      LabelFn&& getLabel) {
  const int rowH = gfx.lineHeight(FONT_UI) + 8;
  const int rows = (gfx.height() - top - bottomPad) / rowH;
  followWindow(window, index, rows);
  const int last = std::min(window + rows, count);
  for (int i = window; i < last; ++i) {
    drawRow(gfx, top + (i - window) * rowH, rowH, getLabel(i), i == index);
  }
}

// 2D keypad cursor + grid renderer shared by KeyboardScreen and PageJumpScreen.
struct GridCursor {
  int row = 0;
  int col = 0;

  template <typename RowLenFn>
  bool handleInput(MappedInput& input, const int rowCount, RowLenFn&& rowLength) {
    bool moved = false;
    const int vDelta = input.consumeVerticalDelta();
    const int hDelta = input.consumeHorizontalDelta();
    if (vDelta != 0) {
      row = wrapIndex(row, vDelta, rowCount);
      col = std::min(col, rowLength(row) - 1);
      moved = true;
    }
    if (hDelta != 0) {
      col = wrapIndex(col, hDelta, rowLength(row));
      moved = true;
    }
    return moved;
  }

  template <typename RowLenFn, typename LabelFn>
  void draw(Gfx& gfx, const int gridTop, const int rowH, const int rowCount, RowLenFn&& rowLength,
            LabelFn&& getLabel) const {
    const int fontH = gfx.lineHeight(FONT_UI);
    for (int r = 0; r < rowCount; ++r) {
      const int cols = rowLength(r);
      const int cellW = gfx.width() / cols;
      const int y = gridTop + r * rowH;
      for (int c = 0; c < cols; ++c) {
        const bool selected = (r == row && c == col);
        const char* label = getLabel(r, c);
        const int x = c * cellW;
        if (selected) {
          gfx.fillRect(x + 2, y, cellW - 4, rowH - 4, true);
        }
        const int textX = x + (cellW - gfx.textWidth(FONT_UI, label)) / 2;
        gfx.drawText(FONT_UI, textX, y + (rowH - fontH) / 2, label, !selected);
      }
    }
  }
};

// Draws up to 4 vertically centered lines (line 0 bold when `boldFirst` is true).
void drawCenteredLines(Gfx& gfx, const char* const* lines, int count, bool boldFirst = true, int spacing = 36);

// True when the clock minute on screen is stale.
bool statusMinuteChanged(uint8_t shownMinute);
// Centered clock and battery percent on the top row. Updates shownMinute.
void drawStatusBar(Gfx& gfx, uint8_t& shownMinute);

}  // namespace ui
