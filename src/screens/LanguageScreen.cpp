#include "screens/LanguageScreen.h"

#include <Gfx.h>
#include <Logging.h>

#include "app/Settings.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

namespace {
constexpr const char* kTitle = "Language / 言語 / 语言";
}  // namespace

LanguageScreen::LanguageScreen(Gfx& gfx, MappedInput& input, const bool required)
    : Screen("Language", gfx, input), required(required) {
  if (settings.languageChosen()) {
    index = static_cast<int>(settings.language);
  }
}

void LanguageScreen::loop() {
  if (!required && input.wasReleased(MappedInput::Button::Back)) {
    finish();
    return;
  }
  if (ui::applyDelta(index, input.consumeNavigationDelta(), uiText::kLanguageCount)) {
    requestUpdate();
  } else if (input.wasReleased(MappedInput::Button::Confirm)) {
    settings.language = static_cast<uint8_t>(index);
    uiText::apply();
    if (!settings.save()) {
      LOG_ERR("LANG", "Failed to save language %u", settings.language);
    } else {
      LOG_INF("LANG", "Language %u", settings.language);
    }
    finish();
  }
}

void LanguageScreen::render() {
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, ui::kHeaderY, kTitle);
  ui::drawMenu(gfx, 120, uiText::kLanguageNames, uiText::kLanguageCount, index);
  presentUi();
}
