#pragma once

#include <cstdint>

#include "X3Pins.h"

namespace x3lut {
struct Uc8253Bank;
}

class HalDisplay {
 public:
  enum RefreshMode {
    FULL_REFRESH,  // Full refresh with complete waveform
    HALF_REFRESH,  // Scrub refresh: every pixel driven to target
    FAST_REFRESH   // Fast differential refresh
  };

  // Probe the panel controller via bit-banged VER (0x70) before SPI takes ownership
  // of the display pins. Distinguishes UC8253 vs UC8279d X3 production batches.
  void detectPanel();
  const char* panelName() const { return _isUc8279 ? "xteink_x3_uc8279" : "xteink_x3"; }

  void begin();

  void clearScreen(uint8_t color = 0xFF) const;
  void displayBuffer(RefreshMode mode = RefreshMode::FAST_REFRESH);

  // Optional poll during blocking BUSY waits (button edges the main loop would miss).
  void setBusyWaitSliceHook(bool (*sliceHook)(int8_t busyPin, uint8_t busyLevel)) { _busyWaitSliceHook = sliceHook; }

  // Optional one-shot work invoked once while BUSY_N is LOW during the next
  // displayBuffer() refresh (panel CS is HIGH so SPI2 is idle).
  using BusyWaitWork = void (*)(void* ctx);
  void setBusyWaitWork(BusyWaitWork work, void* ctx) {
    _busyWaitWork = work;
    _busyWaitWorkCtx = ctx;
  }

  // Framebuffer stays in normal polarity. The driver inverts in-place while sending.
  void setInverted(bool inverted);
  void deepSleep();

  uint8_t* getFrameBuffer() const { return _frameBuffer; }
  uint16_t getDisplayWidth() const { return x3::kDisplayWidth; }
  uint16_t getDisplayHeight() const { return x3::kDisplayHeight; }
  uint16_t getDisplayWidthBytes() const { return x3::kDisplayWidthBytes; }

 private:
  // Low-level SPI bus helpers.
  void resetPanel();
  void cmd(uint8_t c);
  void data(uint8_t d);
  void data(const uint8_t* d, uint16_t len);
  void cmdData(uint8_t c, const uint8_t* d, uint16_t len);
  void cmdData2(uint8_t c, uint8_t d0, uint8_t d1);
  void waitBusy();
  void sendPlane(uint8_t ramCmd, const uint8_t* plane);
  void fillPlane(uint8_t ramCmd, uint8_t fillByte);

  // Controller-specific bring-up and B/W refresh.
  void initUc8253();
  void initUc8279();
  void loadUc8253BankCdi(uint8_t cdi0, uint8_t cdi1, const x3lut::Uc8253Bank& bank);
  void loadUc8279Bank(const uint8_t (*bank)[43]);
  void triggerRefresh();
  void displayUc8253(RefreshMode mode);
  void displayUc8279(RefreshMode mode);

  uint8_t* _frameBuffer = nullptr;
  bool (*_busyWaitSliceHook)(int8_t busyPin, uint8_t busyLevel) = nullptr;
  BusyWaitWork _busyWaitWork = nullptr;
  void* _busyWaitWorkCtx = nullptr;

  bool _isUc8279 = false;
  bool _inverted = false;
  bool _inversionDirty = false;
  bool _isScreenOn = false;

  // UC8253 / UC8279 refresh tracking.
  bool _baselineValid = false;
  bool _firstRefresh = true;
  bool _forceFullSyncNext = false;
  uint8_t _initialFullsRemaining = 0;
};

extern HalDisplay display;
