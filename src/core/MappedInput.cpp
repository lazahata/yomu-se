#include "core/MappedInput.h"

#include <HalDisplay.h>
#include <HalTiltSensor.h>

#include "core/Power.h"
#include "core/ScreenManager.h"
#include "core/Settings.h"

uint16_t MappedInput::pendingUpTaps = 0;
uint16_t MappedInput::pendingDownTaps = 0;
uint16_t MappedInput::pendingLeftTaps = 0;
uint16_t MappedInput::pendingRightTaps = 0;
uint16_t MappedInput::pendingConfirmTaps = 0;
uint16_t MappedInput::pendingCancelTaps = 0;

uint8_t MappedInput::map(const Button button) const {
  switch (button) {
    case Button::Back:
      return HalGPIO::BTN_BACK;
    case Button::Confirm:
      return HalGPIO::BTN_CONFIRM;
    case Button::Left:
      return HalGPIO::BTN_LEFT;
    case Button::Right:
      return HalGPIO::BTN_RIGHT;
    case Button::Up:
      return HalGPIO::BTN_UP;
    case Button::Down:
      return HalGPIO::BTN_DOWN;
    case Button::Power:
      return HalGPIO::BTN_POWER;
    case Button::PageBack:
      return HalGPIO::BTN_UP;
    case Button::PageForward:
      return HalGPIO::BTN_DOWN;
  }
  return HalGPIO::BTN_CONFIRM;
}

bool MappedInput::wasPressed(const Button button) const { return gpio.wasPressed(map(button)); }
bool MappedInput::wasReleased(const Button button) const {
  if (button == Button::Confirm) return confirmLatched;
  if (button == Button::Back) return backLatched;
  return gpio.wasReleased(map(button));
}
bool MappedInput::isPressed(const Button button) const { return gpio.isPressed(map(button)); }

void MappedInput::update() {
  gpio.update();
  // Always drain queued taps unconditionally (no || short-circuit) so a live
  // release on the same tick cannot leave a phantom tap for the next frame.
  const uint16_t queuedConfirm = consumePending(pendingConfirmTaps);
  const uint16_t queuedCancel = consumePending(pendingCancelTaps);
  confirmLatched = gpio.wasReleased(HalGPIO::BTN_CONFIRM) || queuedConfirm > 0;
  backLatched = gpio.wasReleased(HalGPIO::BTN_BACK) || power::isShortPowerRelease(gpio) || queuedCancel > 0;
}

// Catch release edges the main loop misses during a blocking refresh.
bool MappedInput::busyWaitPoll(int8_t /*busyPin*/, uint8_t /*busyLevel*/) {
  ::gpio.update();
  power::pollForHold(::gpio);
  if (::gpio.wasReleased(HalGPIO::BTN_UP)) {
    ++pendingUpTaps;
  }
  if (::gpio.wasReleased(HalGPIO::BTN_DOWN)) {
    ++pendingDownTaps;
  }
  if (::gpio.wasReleased(HalGPIO::BTN_LEFT)) {
    ++pendingLeftTaps;
  }
  if (::gpio.wasReleased(HalGPIO::BTN_RIGHT)) {
    ++pendingRightTaps;
  }
  if (::gpio.wasReleased(HalGPIO::BTN_CONFIRM)) {
    ++pendingConfirmTaps;
  }
  if (::gpio.wasReleased(HalGPIO::BTN_BACK) || power::isShortPowerRelease(::gpio)) {
    ++pendingCancelTaps;
  }
  // This hook consumes the edge. The main loop never sees it, so a few seconds
  // of tap-ahead looks idle, drops the CPU to 10 MHz, and the next page turn
  // waits on a slow SPI clock.
  if (::gpio.wasAnyPressed() || ::gpio.wasAnyReleased()) {
    power::noteUserActivity(::gpio);
  }
  return false;  // let the driver still run its normal fallback delay
}

void MappedInput::installBusyWaitPoll() { display.setBusyWaitSliceHook(&MappedInput::busyWaitPoll); }

uint16_t MappedInput::consumePending(uint16_t& counter) {
  const uint16_t n = counter;
  counter = 0;
  return n;
}

void MappedInput::resetPendingPageTaps() {
  pendingUpTaps = 0;
  pendingDownTaps = 0;
  pendingLeftTaps = 0;
  pendingRightTaps = 0;
  pendingConfirmTaps = 0;
  pendingCancelTaps = 0;
  confirmLatched = false;
  backLatched = false;
}

int MappedInput::queuedPageDelta() const {
  if (screenManager.isReader()) {
    return static_cast<int>(pendingRightTaps) -
           static_cast<int>(pendingLeftTaps + pendingUpTaps + pendingDownTaps);
  }
  return static_cast<int>(pendingRightTaps + pendingDownTaps) -
         static_cast<int>(pendingLeftTaps + pendingUpTaps);
}

int MappedInput::consumeNavigationDelta() {
  int delta = 0;
  if (wasReleased(Button::PageForward) || wasReleased(Button::Right) || wasReleased(Button::Down)) {
    ++delta;
  }
  if (wasReleased(Button::PageBack) || wasReleased(Button::Left) || wasReleased(Button::Up)) {
    --delta;
  }
  delta += static_cast<int>(consumePending(pendingRightTaps) + consumePending(pendingDownTaps));
  delta -= static_cast<int>(consumePending(pendingLeftTaps) + consumePending(pendingUpTaps));
  return delta;
}

int MappedInput::consumeHorizontalDelta() {
  int delta = 0;
  if (wasReleased(Button::Right)) {
    ++delta;
  }
  if (wasReleased(Button::Left)) {
    --delta;
  }
  delta += static_cast<int>(consumePending(pendingRightTaps));
  delta -= static_cast<int>(consumePending(pendingLeftTaps));
  return delta;
}

int MappedInput::consumeVerticalDelta() {
  int delta = 0;
  if (wasReleased(Button::Down)) {
    ++delta;
  }
  if (wasReleased(Button::Up)) {
    --delta;
  }
  delta += static_cast<int>(consumePending(pendingDownTaps));
  delta -= static_cast<int>(consumePending(pendingUpTaps));
  return delta;
}

int MappedInput::consumeReaderPageDelta() {
  int delta = 0;
  if (wasReleased(Button::Right)) {
    ++delta;
  }
  if (wasReleased(Button::Left) || wasReleased(Button::Up) || wasReleased(Button::PageBack) ||
      wasReleased(Button::PageForward) || wasReleased(Button::Down)) {
    --delta;
  }
  // A flick pages forward, in either direction.
  if (settings.tiltPageTurn && halTiltSensor.consumeFlick()) {
    ++delta;
  }
  delta += static_cast<int>(consumePending(pendingRightTaps));
  delta -= static_cast<int>(consumePending(pendingLeftTaps) + consumePending(pendingUpTaps) +
                            consumePending(pendingDownTaps));
  return delta;
}
