#pragma once

#include "core/Screen.h"

class MessageScreen final : public Screen {
  char text[96]{};
  bool rebootOnDismiss = false;

 public:
  MessageScreen(Gfx& gfx, MappedInput& input, const char* message, bool rebootOnDismiss = false);
  void loop() override;
  void render() override;
};
