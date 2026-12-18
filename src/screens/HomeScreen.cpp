#include "screens/HomeScreen.h"

#include <Gfx.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Xtc.h>

#include "app/Settings.h"
#include "ui/ScreenManager.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

void HomeScreen::refreshMenu() {
  const bool hasContinue = isXtcPath(settings.lastBookPath) && Storage.exists(settings.lastBookPath);
  itemCount = hasContinue ? 4 : 3;
  if (index >= itemCount) {
    index = 0;
  }
}

void HomeScreen::onEnter() {
  Screen::onEnter();
  refreshMenu();
  LOG_INF("HOME", "Continue %s last='%s'", itemCount == 4 ? "yes" : "no", settings.lastBookPath);
  requestUpdate();
}

void HomeScreen::onResume() {
  Screen::onResume();
  refreshMenu();
}

void HomeScreen::loop() {
  if (ui::statusMinuteChanged(shownMinute)) {
    requestUpdate();
  }
  const bool hasContinue = itemCount == 4;
  if (hasContinue && input.wasReleased(MappedInput::Button::Back)) {
    LOG_DBG("HOME", "Continue (back)");
    if (!screenManager.goToReader(settings.lastBookPath)) {
      setNotice(uiText::tr().outOfMemory);
    } else {
      notice = nullptr;
    }
    return;
  }
  if (ui::applyDelta(index, input.consumeNavigationDelta(), itemCount)) {
    requestUpdate();
  } else if (input.wasReleased(MappedInput::Button::Confirm)) {
    // Item order: [Continue?], Browse, File Transfer, Settings.
    const int i = index - (hasContinue ? 1 : 0);
    bool opened = false;
    if (hasContinue && index == 0) {
      LOG_DBG("HOME", "Continue");
      opened = screenManager.goToReader(settings.lastBookPath);
    } else if (i == 0) {
      LOG_DBG("HOME", "Browse");
      opened = screenManager.goToBrowser();
    } else if (i == 1) {
      LOG_DBG("HOME", "File Transfer");
      opened = screenManager.goToWifiFileTransfer();
    } else {
      LOG_DBG("HOME", "Settings");
      opened = screenManager.goToSettings();
    }
    if (!opened) {
      setNotice(uiText::tr().outOfMemory);
    } else {
      notice = nullptr;
    }
  }
}

void HomeScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  ui::drawStatusBar(gfx, shownMinute);

  const bool hasContinue = itemCount == 4;
  const char* labels[4];
  int n = 0;
  if (hasContinue) {
    labels[n++] = t.continueReading;
  }
  labels[n++] = t.browse;
  labels[n++] = t.fileTransfer;
  labels[n++] = t.settings;

  ui::drawMenu(gfx, 120, labels, n, index);

  if (hasContinue) {
    gfx.drawText(FONT_UI, 24, gfx.height() - (notice ? 76 : 44), settings.lastBookPath);
  }
  drawNotice();
  presentUi();
}
