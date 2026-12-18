#include "app/Power.h"

#include <Gfx.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <HalTiltSensor.h>
#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#include <Xtc.h>

#include "app/BookProgress.h"
#include "app/MappedInput.h"
#include "app/SdLog.h"
#include "app/Settings.h"
#include "network/WifiManager.h"
#include "ui/ScreenManager.h"

extern Gfx gfx;

namespace {
unsigned long wakeHoldStart = 0;
bool hasWakeHold = false;
unsigned long lastActivity = 0;
bool wakePowerReleasePending = false;
bool powerReleasedSinceWake = false;
bool pendingPowerOff = false;
bool tiltLock = false;
constexpr unsigned long kShortPressMs = 800;
constexpr unsigned long kWakeSleepGuardMs = 2000;

bool powerHoldAllowed() {
  return powerReleasedSinceWake && (!hasWakeHold || (millis() - wakeHoldStart) >= kWakeSleepGuardMs);
}

bool isLongPowerHold(const HalGPIO& gpio) {
  return gpio.isPressed(HalGPIO::BTN_POWER) && gpio.getPowerButtonHeldTime() > kShortPressMs;
}

bool isLongPowerRelease(const HalGPIO& gpio) {
  return gpio.wasReleased(HalGPIO::BTN_POWER) && gpio.getPowerButtonHeldTime() > kShortPressMs;
}

void paintDeepSleepWhite() {
  // Physical white regardless of night mode: inversion is applied on the
  // way to the panel, so turn it off before filling 0xFF.
  display.setInverted(false);
  display.clearScreen(0xFF);
  display.displayBuffer(HalDisplay::FULL_REFRESH);
}

int iosPtToPx(const int pt) {
  // iOS point: 1pt = 1/163 inch. X3 3.7" 528×792 ≈ 259 PPI.
  constexpr int kPpi = 259;
  return (pt * kPpi + 163 / 2) / 163;
}

void drawReaderCornerDots(const bool gyroOff, const bool powerOff) {
  const int dot = iosPtToPx(8);
  if (gyroOff) {
    gfx.fillRect(1, 1, dot, dot, true);
  }
  if (powerOff) {
    gfx.fillRect(gfx.width() - dot - 1, 1, dot, dot, true);
  }
}

void paintReaderCornerDots(const bool gyroOff, const bool powerOff) {
  // Leave the current page on the panel and paint only the markers.
  drawReaderCornerDots(gyroOff, powerOff);
  gfx.present(HalDisplay::FAST_REFRESH);
}

bool paintLastReadingPage() {
  if (!Storage.ready() || !isXtcPath(settings.lastBookPath) || !Storage.exists(settings.lastBookPath)) {
    return false;
  }
  // Heap-allocate XtcBook (~2 KB) to stay well within the 5 KB main task stack.
  auto book = makeUniqueNoThrow<XtcBook>();
  if (!book) {
    LOG_ERR("SLP", "OOM opening sleep page");
    return false;
  }
  if (book->open(settings.lastBookPath) != xtc::Error::Ok) {
    LOG_ERR("SLP", "Sleep page open failed: %s", xtc::errorName(book->lastError()));
    return false;
  }
  uint32_t page = BookProgress::load(settings.lastBookPath);
  if (page >= book->pageCount()) {
    page = book->pageCount() > 0 ? book->pageCount() - 1 : 0;
  }
  if (!book->blitPage(gfx, page)) {
    LOG_ERR("SLP", "Sleep page %lu blit failed: %s", static_cast<unsigned long>(page),
            xtc::errorName(book->lastError()));
    return false;
  }
  drawReaderCornerDots(false, true);
  feedLoopWDT();
  gfx.present(HalDisplay::HALF_REFRESH);
  return true;
}

void enterDeepSleep() {
  // Sleep prep (panel refresh, GPIO13 latch) must not run at the 10 MHz idle clock.
  HalPowerManager::Lock powerLock;
  screenManager.flushBeforeSleep();
  wifiManager.shutdown();
  feedLoopWDT();
  if (screenManager.isShowingReaderPage()) {
    paintReaderCornerDots(tiltLock, true);
  } else if (!paintLastReadingPage()) {
    paintDeepSleepWhite();
  }
  sdlog::flush();
  halTiltSensor.deepSleep();
  display.deepSleep();
  Storage.shutdown();
  powerManager.startDeepSleep();
}

void setTiltLock(const bool on) {
  if (tiltLock == on) {
    return;
  }
  tiltLock = on;
  if (on) {
    halTiltSensor.deepSleep();
    LOG_INF("SLP", "Gyro lock on");
    if (screenManager.isReader()) {
      paintReaderCornerDots(true, false);
    }
  } else {
    LOG_INF("SLP", "Gyro lock off");
    if (screenManager.isReader()) {
      screenManager.requestUpdate();
    }
  }
}
}  // namespace

void power::noteWakeHold() {
  wakePowerReleasePending = true;
  powerReleasedSinceWake = false;
  pendingPowerOff = false;
  wakeHoldStart = millis();
  hasWakeHold = true;
  lastActivity = wakeHoldStart;
  LOG_DBG("SLP", "Wake hold, sleep allowed in 2s");
}

bool power::consumeWakeRelease(HalGPIO& gpio) {
  if (wakePowerReleasePending && !gpio.isPressed(HalGPIO::BTN_POWER)) {
    wakePowerReleasePending = false;
    powerReleasedSinceWake = true;
    pendingPowerOff = false;
    return true;
  }
  return false;
}

void power::noteUserActivity(HalGPIO& gpio) {
  if (gpio.wasAnyPressed() || gpio.wasAnyReleased() || halTiltSensor.hadActivity()) {
    lastActivity = millis();
    powerManager.setPowerSaving(false);
  }
  if (!gpio.isPressed(HalGPIO::BTN_POWER)) {
    powerReleasedSinceWake = true;
  }
}

void power::pollForHold(HalGPIO& gpio) {
  if (powerHoldAllowed() && isLongPowerHold(gpio)) {
    pendingPowerOff = true;
  }
}

bool power::maybeSleep(HalGPIO& gpio, const Settings& settings) {
  if (lastActivity == 0) {
    lastActivity = millis();
  }
  // blockSleep() only gates the idle timer (file transfer, firmware flash).
  if (powerHoldAllowed() && (pendingPowerOff || isLongPowerHold(gpio) || isLongPowerRelease(gpio))) {
    pendingPowerOff = false;
    LOG_INF("SLP", "Power hold, sleeping");
    enterDeepSleep();
    return true;
  }

  if (screenManager.blocksSleep()) {
    return false;
  }

  const unsigned long idleMs = millis() - lastActivity;
  const unsigned long trueMs = settings.trueSleepTimeoutMs();
  if (trueMs > 0 && idleMs >= trueMs) {
    LOG_INF("SLP", "Idle timeout, deep sleep");
    enterDeepSleep();
    return true;
  }
  const unsigned long gyroMs = settings.gyroAutoOffTimeoutMs();
  if (gyroMs > 0 && !tiltLock && settings.tiltPageTurn && halTiltSensor.isAvailable() && idleMs >= gyroMs) {
    LOG_INF("SLP", "Idle timeout, gyro lock");
    setTiltLock(true);
  }
  return false;
}

bool power::isShortPowerRelease(HalGPIO& gpio) {
  if (wakePowerReleasePending) {
    return false;
  }
  return gpio.wasReleased(HalGPIO::BTN_POWER) && gpio.getPowerButtonHeldTime() <= kShortPressMs;
}

bool power::tiltLocked() { return tiltLock; }

void power::paintGyroOffMarker() { paintReaderCornerDots(true, false); }

void power::maybeUnlockTilt(HalGPIO& gpio) {
  // The release that ends a wake hold is not a key the user meant to press.
  if (wakePowerReleasePending) {
    return;
  }
  // Ignore Power button press/release so holding Power to sleep does not
  // unlock gyro and flash a blocking page refresh right before deep sleep.
  if (gpio.isPressed(HalGPIO::BTN_POWER) || gpio.wasPressed(HalGPIO::BTN_POWER) ||
      gpio.wasReleased(HalGPIO::BTN_POWER)) {
    return;
  }
  if (tiltLock && (gpio.wasAnyPressed() || gpio.wasAnyReleased())) {
    setTiltLock(false);
  }
}

void power::idleDelay() {
  if (MappedInput::hasPendingInput()) {
    yield();
    return;
  }
  // The idle power-saving delay only matters on the reader screen, where the
  // device typically sits for long stretches between button presses. Other
  // screens (home, settings, browser, file transfer) are short, active
  // interactions and shouldn't be throttled — the idle sleep timeout in
  // maybeSleep() still applies regardless.
  if (!screenManager.isReader()) {
    delay(1);
    return;
  }
  if (millis() - lastActivity >= HalPowerManager::IDLE_POWER_SAVING_MS) {
    powerManager.setPowerSaving(true);
    delay(50);
  } else {
    delay(10);
  }
}
