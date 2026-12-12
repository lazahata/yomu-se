#include <Arduino.h>
#include <BoardConfig.h>
#include <driver/gpio.h>
#include <esp_ota_ops.h>
#include <Gfx.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <HalSystem.h>
#include <HalTiltSensor.h>
#include <Logging.h>
#include <WiFi.h>
#include <Xtch.h>
#include <builtinFonts/all.h>

#include "core/MappedInput.h"
#include "core/Power.h"
#include "core/ScreenManager.h"
#include "core/SdLog.h"
#include "core/Settings.h"
#include "core/UiText.h"
#include "core/fontIds.h"
#include "network/WifiCredentialStore.h"

#ifndef YOMU_VERSION
#define YOMU_VERSION "dev"
#endif

Gfx gfx(display);
MappedInput mappedInput(gpio);
ScreenManager screenManager(gfx, mappedInput);

EpdFont ui12RegularFont(&ubuntu_12_medium);
EpdFont ui12BoldFont(&ubuntu_12_bold);
EpdFont uiJpFont(&jp_12);
EpdFontFamily ui12Family(&ui12RegularFont, &ui12BoldFont);
EpdFontFamily ui12BoldFamily(&ui12BoldFont, &ui12BoldFont);
EpdFontFamily uiJpFamily(&uiJpFont);

static const char* wakeupName(HalGPIO::WakeupReason reason) {
  switch (reason) {
    case HalGPIO::WakeupReason::PowerButton:
      return "power";
    case HalGPIO::WakeupReason::AfterFlash:
      return "flash";
    case HalGPIO::WakeupReason::AfterUSBPower:
      return "usb";
    default:
      return "other";
  }
}

static void logBoot(HalGPIO::WakeupReason wakeupReason) {
  LOG_INF("MAIN", "yomu " YOMU_VERSION " board=%s gpio=%s wake=%s rst=%d bat=%u%% panic=%d usb=%d",
          BoardConfig::ACTIVE.name, gpio.shortName(), wakeupName(wakeupReason), static_cast<int>(esp_reset_reason()),
          static_cast<unsigned>(powerManager.getBatteryPercentage()), HalSystem::isRebootFromPanic() ? 1 : 0,
          gpio.isUsbConnected() ? 1 : 0);
}

// GPIO13 powers the X3 SD rail and latches the battery. A plain output drops
// if the rail sags during a long write, which cuts power and comes back as a
// power-on reset. The pad hold keeps the level; sleep releases it first.
static void holdX3PowerRail() {
#if FREEINK_DEVICE_X3
  const int8_t pin = BoardConfig::ACTIVE.sd.powerEnable;
  if (pin < 0) {
    return;
  }
  const gpio_num_t rail = static_cast<gpio_num_t>(pin);
  gpio_hold_dis(rail);
  gpio_set_direction(rail, GPIO_MODE_OUTPUT);
  gpio_set_level(rail, 1);
  gpio_hold_en(rail);
#endif
}

// A card from the previous directory name still opens.
static void migrateDataDir() {
  constexpr const char* kOld = "/.crossxtch";
  if (Storage.exists(Settings::kDir) || !Storage.exists(kOld)) {
    return;
  }
  if (Storage.rename(kOld, Settings::kDir)) {
    LOG_INF("MAIN", "Renamed %s -> %s", kOld, Settings::kDir);
  } else {
    LOG_ERR("MAIN", "Could not rename %s -> %s", kOld, Settings::kDir);
  }
}

static void setupDisplayAndFonts() {
  display.begin();
  MappedInput::installBusyWaitPoll();
  gfx.begin();
  gfx.insertFont(FONT_UI, &ui12Family);
  gfx.insertFont(FONT_UI_BOLD, &ui12BoldFamily);
  gfx.setFallbackFont(&uiJpFamily);
}

void setup() {
#ifdef ENABLE_SERIAL_LOG
  logSerial.begin(115200);
#if LOG_SERIAL_HAS_TX_TIMEOUT
  logSerial.setTxTimeoutMs(1);
#endif
#endif

  WiFi.mode(WIFI_OFF);

  HalSystem::begin();
  gpio.begin();
  // Page buffer first, framebuffer second: see XtchBook::reserveScratchBuffers.
  // WifiSession::end() restarts so this runs again on a clean heap.
  XtchBook::reserveScratchBuffers(BoardConfig::ACTIVE.displayWidth, BoardConfig::ACTIVE.displayHeight);
  powerManager.begin();
  halTiltSensor.begin();
  halClock.begin();

  const auto wakeupReason = gpio.getWakeupReason();

  if (!Storage.begin()) {
    holdX3PowerRail();
    logBoot(wakeupReason);
    LOG_ERR("MAIN", "SD init failed");
    setupDisplayAndFonts();
    screenManager.showMessage(uiText::sdCardError, true);
    return;
  }
  holdX3PowerRail();
  // Dump any retained panic report before boot logs rotate the 16-line RTC ring buffer.
  HalSystem::checkPanic();
  // Rename a legacy card before the log sink creates /.yomu.
  migrateDataDir();
  sdlog::begin();
  logBoot(wakeupReason);
  LOG_INF("MAIN", "SD ready");
  sdlog::flush();

  settings.load();
  uiText::apply();
  wifiCredentials.load();
  Frontlight.begin(0, 0, false);

  // X4 Classic maps Up to GPIO0, an ESP32-S3 boot strap. Recovery is the
  // other side key (Down, GPIO7) so a stuck strap cannot loop recovery.
  const uint8_t recoveryButton = BoardConfig::isX4Classic() ? HalGPIO::BTN_DOWN : HalGPIO::BTN_UP;
  bool recoveryFirmware = false;
  switch (wakeupReason) {
    case HalGPIO::WakeupReason::PowerButton: {
      LOG_INF("MAIN", "Power wake, waiting for button release");
      power::noteWakeHold();
      const unsigned long settleStart = millis();
      while (millis() - settleStart < 500) {
        gpio.update();
        if (gpio.isPressed(recoveryButton)) {
          recoveryFirmware = true;
          break;
        }
        delay(10);
      }
      if (recoveryFirmware) {
        LOG_INF("MAIN", "Recovery firmware mode (%s + POWER)", BoardConfig::isX4Classic() ? "DOWN" : "UP");
      }
      break;
    }
    case HalGPIO::WakeupReason::AfterUSBPower:
      // Native USB on the S3 shares the cable with serial. Sleeping here loops
      // a replug straight back into sleep. The X3 charge-sleeps instead.
      if (BoardConfig::isX4Classic()) {
        LOG_INF("MAIN", "USB-power wake, staying up");
        break;
      }
      LOG_INF("MAIN", "USB-power wake, sleeping");
      sdlog::flush();
      Storage.shutdown();
      powerManager.startDeepSleep(gpio);
      break;
    default:
      // Allow recovery on boot-loops (WakeupReason::Other) if recovery key is held.
      gpio.update();
      if (gpio.isPressed(recoveryButton)) {
        recoveryFirmware = true;
        LOG_INF("MAIN", "Recovery firmware mode (%s held at boot)", BoardConfig::isX4Classic() ? "DOWN" : "UP");
      }
      break;
  }

  setupDisplayAndFonts();
  display.setInverted(settings.nightMode != 0);
  LOG_INF("MAIN", "Display up night=%u", settings.nightMode);
  // Cancel pending OTA rollback once storage and display are confirmed healthy.
  esp_ota_mark_app_valid_cancel_rollback();

  if (recoveryFirmware) {
    if (!screenManager.goToFirmwareUpdate(true)) {
      screenManager.goHome();
    }
    return;
  }

  if (!settings.languageChosen()) {
    LOG_INF("MAIN", "Language not chosen");
    screenManager.goToLanguageSetup();
    return;
  }

  if (wakeupReason == HalGPIO::WakeupReason::PowerButton && isXtchPath(settings.lastBookPath) &&
      Storage.exists(settings.lastBookPath)) {
    LOG_INF("MAIN", "Resume %s", settings.lastBookPath);
    if (!screenManager.goToReader(settings.lastBookPath)) {
      screenManager.goHome();
    }
  } else {
    LOG_INF("MAIN", "Go home (last='%s')", settings.lastBookPath);
    screenManager.goHome();
  }
}

void loop() {
  mappedInput.update();
  // Release after wake hold was already ignored by isShortPowerRelease() inside
  // mappedInput.update(), so clear the flag without dropping other queued keys.
  power::consumeWakeRelease(gpio);
  const bool tiltOn = settings.tiltPageTurn != 0 && !power::tiltLocked();
  halTiltSensor.update(tiltOn, screenManager.isReader());
  power::noteUserActivity(gpio);
  if (power::maybeSleep(gpio, settings)) {
    return;
  }
  if (power::maybeToggleTiltLock(gpio)) {
    return;
  }
  screenManager.loop();
  sdlog::poll();
  power::idleDelay();
}
