#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "ui/Screen.h"
#include "ui/UiWidgets.h"

// Numeric keypad for typing a page number to jump to. Confirm on Go commits
// (clamped to [1, pageCount]); Back cancels without changing anything.
class PageJumpScreen final : public Screen {
 public:
  using OnJump = std::function<void(uint32_t)>;

  PageJumpScreen(Gfx& gfx, MappedInput& input, uint32_t currentPage, uint16_t pageCount, int popOnConfirm,
                 OnJump onJump);
  void loop() override;
  void render() override;

 private:
  uint32_t currentPage;
  uint16_t pageCount;
  int popOnConfirm;
  OnJump onJump;
  std::string digits;
  size_t maxDigits;
  ui::GridCursor cursor{0, 0};

  static int rowLength(int row);
  void activateKey();
};
