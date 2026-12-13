#include "screens/UpdateScreen.h"

#include <Arduino.h>
#include <Gfx.h>
#include <HalDisplay.h>
#include <Logging.h>
#include <esp_system.h>

#include <cstdio>
#include <cstring>

#include "app/SdLog.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

namespace {
const char* fileName(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

const char* updateErrorText(const sdUpdate::Error err) {
  const auto& t = uiText::tr();
  switch (err) {
    case sdUpdate::Error::FileNotFound:
      return t.fileNotFound;
    case sdUpdate::Error::CouldNotOpen:
      return t.couldNotOpenFile;
    case sdUpdate::Error::CouldNotRead:
      return t.couldNotReadFile;
    case sdUpdate::Error::FileTooSmall:
      return t.fileTooSmall;
    case sdUpdate::Error::FileTooLarge:
      return t.fileTooLarge;
    case sdUpdate::Error::InvalidFormat:
      return t.invalidFormat;
    case sdUpdate::Error::WrongDevice:
      return t.wrongDevice;
    case sdUpdate::Error::WriteFailed:
      return t.writeFailed;
    case sdUpdate::Error::InvalidFirmware:
    case sdUpdate::Error::None:
    default:
      return t.invalidFirmware;
  }
}
}  // namespace

UpdateScreen::UpdateScreen(Gfx& gfx, MappedInput& input, const char* path) : Screen("Update", gfx, input) {
  snprintf(firmwarePath, sizeof(firmwarePath), "%s", path ? path : "");
}

void UpdateScreen::onEnter() {
  Screen::onEnter();
  check = sdUpdate::inspect(firmwarePath);
  if (!check.ok) {
    error = check.error;
    state = State::Failed;
    LOG_ERR("FW", "Inspect %s: %s", firmwarePath, sdUpdate::errorName(error));
  }
  input.resetPendingPageTaps();
  requestUpdate();
}

void UpdateScreen::loop() {
  const auto& t = uiText::tr();
  if (state == State::Confirm) {
    if (input.wasReleased(MappedInput::Button::Back)) {
      finish();
      return;
    }
    if (input.wasReleased(MappedInput::Button::Confirm)) {
      state = State::Updating;
      requestUpdate();
      return;
    }
  } else if (state == State::Updating && !started) {
    started = true;
    gfx.clear(false);
    const char* updating[] = {t.updatingFirmware, t.doNotPowerOff};
    ui::drawCenteredLines(gfx, updating, 2, true, 32);
    gfx.present(HalDisplay::HALF_REFRESH);
    const sdUpdate::Error flashErr = sdUpdate::flash(firmwarePath);
    if (flashErr != sdUpdate::Error::None) {
      error = flashErr;
      state = State::Failed;
      requestUpdate();
      return;
    }
    gfx.clear(false);
    const char* done[] = {t.updateComplete, t.restarting};
    ui::drawCenteredLines(gfx, done, 2, true, 40);
    gfx.present(HalDisplay::HALF_REFRESH);
    sdlog::flush();
    delay(800);
    esp_restart();
  } else if (state == State::Failed) {
    if (input.wasReleased(MappedInput::Button::Back) || input.wasReleased(MappedInput::Button::Confirm)) {
      finish();
    }
  }
}

void UpdateScreen::render() {
  if (state == State::Updating) {
    return;
  }
  const auto& t = uiText::tr();
  gfx.clear(false);
  if (state == State::Failed) {
    const char* lines[] = {t.updateFailed, updateErrorText(error)};
    ui::drawCenteredLines(gfx, lines, 2, true, 40);
  } else {
    gfx.drawCenteredText(FONT_UI_BOLD, 36, t.updateFirmwareQ);
    gfx.drawCenteredText(FONT_UI, 100, fileName(firmwarePath));
    char sizeLine[32];
    snprintf(sizeLine, sizeof(sizeLine), "%u KB", static_cast<unsigned>(check.size / 1024));
    gfx.drawCenteredText(FONT_UI, 140, sizeLine);
    gfx.drawCenteredText(FONT_UI, gfx.height() - 88, t.confirmToFlash);
    gfx.drawCenteredText(FONT_UI, gfx.height() - 48, t.backToCancel);
  }
  gfx.present(HalDisplay::HALF_REFRESH);
  input.resetPendingPageTaps();
}
