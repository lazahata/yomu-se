#pragma once

#include <HalGPIO.h>

#include <cstdint>

class MappedInput {
 public:
  enum class Button : uint8_t { Back, Confirm, Left, Right, Up, Down, Power };

  explicit MappedInput(HalGPIO& gpio) : gpio(gpio) {}

  void update();
  bool wasReleased(Button button) const;

  // Call once from appSetup() after display.begin().
  static void installBusyWaitPoll();
  static bool hasPendingInput() {
    return (pendingUpTaps | pendingDownTaps | pendingLeftTaps | pendingRightTaps | pendingConfirmTaps |
            pendingCancelTaps) != 0;
  }

  void resetPendingPageTaps();

  // Taps queued during a blocking refresh (busy-wait poll). Does not consume.
  // Positive = net forward, negative = net back.
  int queuedPageDelta() const;

  // Net list/page delta from this frame's release edges plus taps drained during a blocking refresh.
  int consumeNavigationDelta();
  // 2D directional deltas for grid screens (Keyboard, PageJump).
  int consumeHorizontalDelta();
  int consumeVerticalDelta();
  // Reader paging: Up, Down, and Left go back; Right goes forward; flick goes forward.
  int consumeReaderPageDelta();

 private:
  HalGPIO& gpio;
  static uint8_t toGpio(Button button);
  static uint16_t consumePending(uint16_t& counter);

  // Latched once per update() so any screen can check Confirm/Back release any
  // number of times this tick and get a consistent answer.
  bool confirmLatched = false;
  bool backLatched = false;

  static bool busyWaitPoll(int8_t busyPin, uint8_t busyLevel);
  static uint16_t pendingUpTaps;
  static uint16_t pendingDownTaps;
  static uint16_t pendingLeftTaps;
  static uint16_t pendingRightTaps;
  static uint16_t pendingConfirmTaps;
  static uint16_t pendingCancelTaps;
};
