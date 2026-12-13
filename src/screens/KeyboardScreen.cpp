#include "screens/KeyboardScreen.h"

#include <Gfx.h>

#include <cstdio>
#include <cstring>

#include "ui/UiText.h"
#include "ui/fontIds.h"

namespace {
constexpr const char* kDigits = "1234567890";
constexpr const char* kLettersRow1 = "qwertyuiop";
constexpr const char* kLettersRow2 = "asdfghjkl";
constexpr const char* kLettersRow3 = "zxcvbnm";
constexpr const char* kSymbolsRow1 = "!@#$%^&*()";
constexpr const char* kSymbolsRow2 = "-_=+[]{}:\\|";
constexpr const char* kSymbolsRow3 = ";'\",./<>?`~";
constexpr int kGridRows = 5;  // 4 character rows + 1 special-key row
constexpr int kSpecialCols = 5;
}  // namespace

KeyboardScreen::KeyboardScreen(Gfx& gfx, MappedInput& input, const char* title, const size_t maxLength,
                               OnSubmit onSubmit, OnCancel onCancel)
    : Screen("Keyboard", gfx, input),
      title(title ? title : ""),
      maxLength(maxLength),
      onSubmit(std::move(onSubmit)),
      onCancel(std::move(onCancel)) {}

int KeyboardScreen::rowLength(const int row) const {
  switch (row) {
    case 0:
      return static_cast<int>(strlen(kDigits));
    case 1:
      return static_cast<int>(strlen(symbolsMode ? kSymbolsRow1 : kLettersRow1));
    case 2:
      return static_cast<int>(strlen(symbolsMode ? kSymbolsRow2 : kLettersRow2));
    case 3:
      return static_cast<int>(strlen(symbolsMode ? kSymbolsRow3 : kLettersRow3));
    case 4:
      return kSpecialCols;
    default:
      return 0;
  }
}

char KeyboardScreen::charAt(const int row, const int col) const {
  const char* set = nullptr;
  switch (row) {
    case 0:
      set = kDigits;
      break;
    case 1:
      set = symbolsMode ? kSymbolsRow1 : kLettersRow1;
      break;
    case 2:
      set = symbolsMode ? kSymbolsRow2 : kLettersRow2;
      break;
    case 3:
      set = symbolsMode ? kSymbolsRow3 : kLettersRow3;
      break;
    default:
      return '\0';
  }
  if (col < 0 || col >= static_cast<int>(strlen(set))) {
    return '\0';
  }
  char c = set[col];
  if (!symbolsMode && c >= 'a' && c <= 'z' && shifted) {
    c = static_cast<char>(c - 'a' + 'A');
  }
  return c;
}

void KeyboardScreen::activateKey() {
  if (cursor.row == 4) {
    switch (cursor.col) {
      case 0:
        shifted = !shifted;
        break;
      case 1:
        symbolsMode = !symbolsMode;
        break;
      case 2:
        if (text.size() < maxLength) {
          text.push_back(' ');
        }
        break;
      case 3:
        if (!text.empty()) {
          text.pop_back();
        }
        break;
      case 4:
        if (onSubmit) {
          onSubmit(text);
        }
        finish();
        return;
      default:
        break;
    }
    requestUpdate();
    return;
  }

  const char c = charAt(cursor.row, cursor.col);
  if (c != '\0' && text.size() < maxLength) {
    text.push_back(c);
    requestUpdate();
  }
}

void KeyboardScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Back)) {
    if (onCancel) {
      onCancel();
    }
    finish();
    return;
  }
  if (cursor.handleInput(input, kGridRows, [this](const int r) { return rowLength(r); })) {
    requestUpdate();
    return;
  }
  if (input.wasReleased(MappedInput::Button::Confirm)) {
    activateKey();
  }
}

void KeyboardScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, ui::kHeaderY, title.c_str());

  const char* displayField = !text.empty() ? text.c_str() : "_";
  const int maxFieldW = gfx.width() - 64;
  while (*displayField != '\0' && displayField[1] != '\0' && gfx.textWidth(FONT_UI, displayField) > maxFieldW) {
    ++displayField;
  }
  gfx.drawText(FONT_UI, 32, 48, displayField);

  const int gridTop = 40 + gfx.lineHeight(FONT_UI) + 28;
  const int rowH = (gfx.height() - gridTop - 16) / kGridRows;
  char cellBuf[16];
  cursor.draw(
      gfx, gridTop, rowH, kGridRows, [this](const int r) { return rowLength(r); },
      [&](const int r, const int c) -> const char* {
        if (r == 4) {
          switch (c) {
            case 0:
              return t.keyShift;
            case 1:
              return symbolsMode ? "ABC" : "123";
            case 2:
              return t.keySpace;
            case 3:
              return t.keyDel;
            default:
              return t.keyDone;
          }
        }
        cellBuf[0] = charAt(r, c);
        cellBuf[1] = '\0';
        return cellBuf;
      });

  presentUi();
}
