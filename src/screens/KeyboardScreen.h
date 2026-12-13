#pragma once

#include <functional>
#include <string>

#include "ui/Screen.h"
#include "ui/UiWidgets.h"

// Button-navigated on-screen keyboard. Arrow keys move a cursor over a
// character grid; Confirm activates the selected key; Back cancels.
class KeyboardScreen final : public Screen {
 public:
  using OnSubmit = std::function<void(const std::string&)>;
  using OnCancel = std::function<void()>;

  KeyboardScreen(Gfx& gfx, MappedInput& input, const char* title, size_t maxLength, OnSubmit onSubmit,
                 OnCancel onCancel = {});
  void loop() override;
  void render() override;
  bool blocksSleep() const override { return true; }

 private:
  std::string title;
  std::string text;
  size_t maxLength;
  OnSubmit onSubmit;
  OnCancel onCancel;

  bool shifted = false;
  bool symbolsMode = false;
  ui::GridCursor cursor{1, 0};

  int rowLength(int row) const;
  char charAt(int row, int col) const;
  void activateKey();
};
