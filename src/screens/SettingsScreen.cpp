#include "screens/SettingsScreen.h"

#include <Gfx.h>
#include <HalDisplay.h>
#include <HalTiltSensor.h>
#include <Logging.h>

#include <cstdio>

#include "app/Settings.h"
#include "app/Version.h"
#include "screens/LanguageScreen.h"
#include "ui/ScreenManager.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

namespace {
enum class SettingItem : uint8_t { Language, Sleep, Refresh, Night, Tilt, GyroAutoOff, Firmware };

int buildItems(SettingItem out[7]) {
  int n = 0;
  out[n++] = SettingItem::Language;
  out[n++] = SettingItem::Sleep;
  out[n++] = SettingItem::Refresh;
  out[n++] = SettingItem::Night;
  if (halTiltSensor.isAvailable()) {
    out[n++] = SettingItem::Tilt;
    out[n++] = SettingItem::GyroAutoOff;
  }
  out[n++] = SettingItem::Firmware;
  return n;
}

void formatItem(const SettingItem item, char* out, const size_t outSize) {
  const auto& t = uiText::tr();
  switch (item) {
    case SettingItem::Language:
      snprintf(out, outSize, t.language, t.languageName);
      break;
    case SettingItem::Sleep:
      if (settings.trueSleepMinutes == Settings::kSleepNone) {
        snprintf(out, outSize, "%s", t.powerOffNone);
      } else {
        snprintf(out, outSize, t.powerOffMin, settings.trueSleepMinutes);
      }
      break;
    case SettingItem::Refresh:
      if (settings.refreshEveryNPages == 1) {
        snprintf(out, outSize, "%s", t.refreshEveryPage);
      } else {
        snprintf(out, outSize, t.refreshEveryN, settings.refreshEveryNPages);
      }
      break;
    case SettingItem::Night:
      snprintf(out, outSize, t.nightMode, settings.nightMode ? t.on : t.off);
      break;
    case SettingItem::Tilt:
      snprintf(out, outSize, t.tiltPageTurn, settings.tiltPageTurn ? t.on : t.off);
      break;
    case SettingItem::GyroAutoOff:
      if (settings.gyroAutoOffSeconds == 0) {
        snprintf(out, outSize, "%s", t.gyroAutoOffNone);
      } else {
        snprintf(out, outSize, t.gyroAutoOffSec, settings.gyroAutoOffSeconds);
      }
      break;
    case SettingItem::Firmware:
      snprintf(out, outSize, "%s", t.updateFirmware);
      break;
  }
}
}  // namespace

bool SettingsScreen::persist() {
  if (settings.save()) {
    dirty = false;
    saveWarned = false;
    notice = nullptr;
    return true;
  }
  setNotice(uiText::tr().writeFailed);
  return false;
}

void SettingsScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Back)) {
    if (!dirty || saveWarned || persist()) {
      finish();
      return;
    }
    saveWarned = true;
    return;
  }
  if (ui::statusMinuteChanged(shownMinute)) {
    requestUpdate();
  }

  SettingItem items[7];
  const int count = buildItems(items);
  if (ui::applyDelta(index, input.consumeNavigationDelta(), count)) {
    requestUpdate();
    return;
  }
  if (!input.wasReleased(MappedInput::Button::Confirm)) {
    return;
  }

  switch (items[index]) {
    case SettingItem::Language:
      if (pushNew<LanguageScreen>("language", false)) {
        saveWarned = false;
      }
      return;
    case SettingItem::Sleep:
      settings.trueSleepMinutes = Settings::nextOption(settings.trueSleepMinutes, Settings::kTrueSleepOptions);
      dirty = true;
      LOG_INF("SET", "Power off %u min", settings.trueSleepMinutes);
      break;
    case SettingItem::Refresh:
      settings.refreshEveryNPages = Settings::nextOption(settings.refreshEveryNPages, Settings::kRefreshOptions);
      dirty = true;
      LOG_INF("SET", "Refresh every %u pages", settings.refreshEveryNPages);
      break;
    case SettingItem::Night:
      settings.nightMode = settings.nightMode ? 0 : 1;
      dirty = true;
      display.setInverted(settings.nightMode != 0);
      LOG_INF("SET", "Night mode %s", settings.nightMode ? "on" : "off");
      break;
    case SettingItem::Tilt:
      settings.tiltPageTurn = settings.tiltPageTurn ? 0 : 1;
      dirty = true;
      LOG_INF("SET", "Tilt page turn %s", settings.tiltPageTurn ? "on" : "off");
      break;
    case SettingItem::GyroAutoOff:
      settings.gyroAutoOffSeconds = Settings::nextOption(settings.gyroAutoOffSeconds, Settings::kGyroAutoOffOptions);
      dirty = true;
      LOG_INF("SET", "Gyro auto-off %u sec", settings.gyroAutoOffSeconds);
      break;
    case SettingItem::Firmware:
      if (dirty && !persist()) {
        saveWarned = true;
        return;
      }
      if (!screenManager.goToFirmwareUpdate()) {
        setNotice(uiText::tr().outOfMemory);
      }
      return;
  }
  if (!persist()) {
    saveWarned = true;
    return;
  }
  requestUpdate();
}

void SettingsScreen::render() {
  gfx.clear(false);
  ui::drawStatusBar(gfx, shownMinute);

  SettingItem items[7];
  const int count = buildItems(items);
  char bufs[7][48];
  const char* labels[7];
  for (int i = 0; i < count; ++i) {
    formatItem(items[i], bufs[i], sizeof(bufs[i]));
    labels[i] = bufs[i];
  }

  ui::drawMenu(gfx, 90, labels, count, index);

  if (notice) {
    drawNotice(gfx.height() - ui::kFooterOffset);
  } else {
    gfx.drawCenteredText(FONT_UI, gfx.height() - ui::kFooterOffset, "yomu " YOMU_VERSION);
  }
  presentUi();
}
