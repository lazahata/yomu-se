#include "screens/PageJumpScreen.h"

#include <Gfx.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ui/UiText.h"
#include "ui/fontIds.h"

namespace {
constexpr const char* kDigits = "1234567890";
constexpr int kDigitCols = 10;   // row 0
constexpr int kSpecialCols = 2;  // row 1: Del, Go
constexpr int kGridRows = 2;
}  // namespace

PageJumpScreen::PageJumpScreen(Gfx& gfx, MappedInput& input, const uint32_t currentPage, const uint16_t pageCount,
                               const int popOnConfirm, OnJump onJump)
    : Screen("Page jump", gfx, input),
      currentPage(currentPage),
      pageCount(pageCount),
      popOnConfirm(popOnConfirm),
      onJump(std::move(onJump)) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%u", pageCount);
  maxDigits = strlen(buf);
}

int PageJumpScreen::rowLength(const int row) { return row == 0 ? kDigitCols : kSpecialCols; }

void PageJumpScreen::activateKey() {
  if (cursor.row == 0) {
    if (digits.size() < maxDigits) {
      digits.push_back(kDigits[cursor.col]);
      requestUpdate();
    }
    return;
  }
  if (cursor.col == 0) {
    if (!digits.empty()) {
      digits.pop_back();
      requestUpdate();
    }
    return;
  }
  if (!digits.empty() && onJump) {
    long value = strtol(digits.c_str(), nullptr, 10);
    value = std::max<long>(1, std::min<long>(value, pageCount));
    onJump(static_cast<uint32_t>(value - 1));
  }
  finish(popOnConfirm);
}

void PageJumpScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Back)) {
    finish();
    return;
  }
  if (cursor.handleInput(input, kGridRows, rowLength)) {
    requestUpdate();
    return;
  }
  if (input.wasReleased(MappedInput::Button::Confirm)) {
    activateKey();
  }
}

void PageJumpScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, ui::kHeaderY, t.goToPage);

  char field[32];
  snprintf(field, sizeof(field), "%s / %u", digits.empty() ? "_" : digits.c_str(), pageCount);
  gfx.drawText(FONT_UI, 32, 48, field);

  char currentLabel[32];
  snprintf(currentLabel, sizeof(currentLabel), t.currentlyOnPage, static_cast<unsigned long>(currentPage + 1));
  gfx.drawText(FONT_UI, 32, 40 + gfx.lineHeight(FONT_UI) + 20, currentLabel);

  const int gridTop = 40 + 2 * gfx.lineHeight(FONT_UI) + 44;
  const int rowH = std::min(96, (gfx.height() - gridTop - 16) / kGridRows);
  char cellBuf[2]{};
  cursor.draw(gfx, gridTop, rowH, kGridRows, rowLength, [&](const int r, const int c) -> const char* {
    if (r == 0) {
      cellBuf[0] = kDigits[c];
      return cellBuf;
    }
    return c == 0 ? t.keyDel : t.keyGo;
  });

  presentUi();
}
