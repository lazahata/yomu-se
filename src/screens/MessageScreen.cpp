#include "screens/MessageScreen.h"

#include <Gfx.h>
#include <esp_system.h>

#include <cstdio>

#include "app/SdLog.h"
#include "ui/fontIds.h"

MessageScreen::MessageScreen(Gfx& gfx, MappedInput& input, const char* message, const bool rebootOnDismiss)
    : Screen("Message", gfx, input), rebootOnDismiss(rebootOnDismiss) {
  snprintf(text, sizeof(text), "%s", message ? message : "");
}

void MessageScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Confirm) || input.wasReleased(MappedInput::Button::Back)) {
    if (rebootOnDismiss) {
      sdlog::flush();
      esp_restart();
    }
    goHome();
  }
}

void MessageScreen::render() {
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, gfx.height() / 2, text);
  presentUi();
}
