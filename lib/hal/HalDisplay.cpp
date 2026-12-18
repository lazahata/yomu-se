#include "HalDisplay.h"

#include <HalTime.h>
#include <Logging.h>
#include <driver/gpio.h>

#include <cstdlib>
#include <cstring>

#include "HalGPIO.h"
#include "X3PanelLuts.h"
#include "X3Spi.h"

HalDisplay display;

namespace {

// Shared UltraChip command set (UC8253 & UC8279d).
constexpr uint8_t CMD_PANEL_SETTING = 0x00;
constexpr uint8_t CMD_POWER_SETTING = 0x01;
constexpr uint8_t CMD_POWER_OFF = 0x02;
constexpr uint8_t CMD_POWER_OFF_SEQ = 0x03;
constexpr uint8_t CMD_POWER_ON = 0x04;
constexpr uint8_t CMD_BOOSTER_SOFT_START = 0x06;
constexpr uint8_t CMD_DEEP_SLEEP = 0x07;
constexpr uint8_t CMD_DTM1 = 0x10;
constexpr uint8_t CMD_DATA_STOP = 0x11;
constexpr uint8_t CMD_DISPLAY_REFRESH = 0x12;
constexpr uint8_t CMD_DTM2 = 0x13;
constexpr uint8_t CMD_LUT_VCOM = 0x20;
constexpr uint8_t CMD_LUT_WW = 0x21;
constexpr uint8_t CMD_LUT_BW = 0x22;
constexpr uint8_t CMD_LUT_WB = 0x23;
constexpr uint8_t CMD_LUT_BB = 0x24;
constexpr uint8_t CMD_PLL_CONTROL = 0x30;
constexpr uint8_t CMD_VCOM_DATA_INTERVAL = 0x50;
constexpr uint8_t CMD_RESOLUTION = 0x61;
constexpr uint8_t CMD_GATE_SOURCE_START = 0x65;
constexpr uint8_t CMD_VER = 0x70;
constexpr uint8_t CMD_VCOM_DC = 0x82;
constexpr uint8_t CMD_PARTIAL_WINDOW = 0x90;
constexpr uint8_t CMD_PARTIAL_IN = 0x91;
constexpr uint8_t CMD_PARTIAL_OUT = 0x92;
constexpr uint8_t CMD_LV_SELECTION = 0xE1;

constexpr uint8_t kFullWindow[9] = {0x00, 0x00, 0x03, 0x17, 0x00, 0x00, 0x02, 0x0F, 0x01};
constexpr unsigned long kBusyHookThresholdMs = 20;

inline void setPin(const int8_t pin, const int level) { gpio_set_level(static_cast<gpio_num_t>(pin), level); }

inline int getPin(const int8_t pin) { return gpio_get_level(static_cast<gpio_num_t>(pin)); }

void pinOutput(const int8_t pin, const int level) {
  const auto g = static_cast<gpio_num_t>(pin);
  gpio_config_t cfg{};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_OUTPUT;
  gpio_config(&cfg);
  gpio_set_level(g, level);
}

void pinInput(const int8_t pin, const bool pullup = false) {
  gpio_config_t cfg{};
  cfg.pin_bit_mask = 1ULL << pin;
  cfg.mode = GPIO_MODE_INPUT;
  cfg.pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  gpio_config(&cfg);
}

const char* refreshName(const HalDisplay::RefreshMode mode) {
  switch (mode) {
    case HalDisplay::FULL_REFRESH:
      return "full";
    case HalDisplay::HALF_REFRESH:
      return "half";
    case HalDisplay::FAST_REFRESH:
    default:
      return "fast";
  }
}

void invertBytes(uint8_t* buf, const size_t len) {
  if (!buf) {
    return;
  }
  size_t i = 0;
  if ((reinterpret_cast<uintptr_t>(buf) & 3u) == 0) {
    auto* words = reinterpret_cast<uint32_t*>(buf);
    const size_t nWords = len / 4;
    for (size_t w = 0; w < nWords; ++w) {
      words[w] = ~words[w];
    }
    i = nWords * 4;
  }
  for (; i < len; ++i) {
    buf[i] = static_cast<uint8_t>(~buf[i]);
  }
}

void bitbangWriteByte(uint8_t b) {
  for (uint8_t i = 0; i < 8; ++i) {
    setPin(x3::kSpiMosi, (b & 0x80) ? 1 : 0);
    delayMicroseconds(1);
    setPin(x3::kSpiSclk, 1);
    delayMicroseconds(1);
    setPin(x3::kSpiSclk, 0);
    b <<= 1;
  }
}

}  // namespace

void HalDisplay::detectPanel() {
  // Stock X3 V6.3.15 panel identification: reset, bounded BUSY wait, half-duplex
  // 3-byte VER (0x70) read on MOSI/SDA. Byte 2 == 0x66 selects UC8279d.
  pinOutput(x3::kEpdCs, 1);
  pinOutput(x3::kSpiSclk, 0);
  pinOutput(x3::kEpdDc, 1);
  pinOutput(x3::kSpiMosi, 0);
  pinInput(x3::kEpdBusy);

  // Release any deep-sleep hold on RST before pulsing.
  gpio_hold_dis(static_cast<gpio_num_t>(x3::kEpdRst));
  pinOutput(x3::kEpdRst, 1);
  delay(10);
  setPin(x3::kEpdRst, 0);
  delay(50);
  setPin(x3::kEpdRst, 1);
  delay(50);

  const unsigned long start = millis();
  bool busyTimedOut = false;
  while (true) {
    delay(1);
    if (getPin(x3::kEpdBusy) == 1) {
      break;
    }
    if (millis() - start >= 300) {
      busyTimedOut = true;
      break;
    }
  }

  uint8_t ver[3] = {};
  setPin(x3::kEpdCs, 0);
  setPin(x3::kEpdDc, 0);
  bitbangWriteByte(CMD_VER);
  setPin(x3::kEpdDc, 1);
  delayMicroseconds(1);
  pinInput(x3::kSpiMosi);  // stock releases SDA without pull-up
  delayMicroseconds(2);
  for (uint8_t i = 0; i < 3; ++i) {
    uint8_t b = 0;
    for (uint8_t bit = 0; bit < 8; ++bit) {
      setPin(x3::kSpiSclk, 0);
      delayMicroseconds(1);
      setPin(x3::kSpiSclk, 1);
      delayMicroseconds(1);
      b = static_cast<uint8_t>((b << 1) | (getPin(x3::kSpiMosi) == 1 ? 1 : 0));
    }
    ver[i] = b;
    setPin(x3::kSpiSclk, 0);
    delayMicroseconds(1);
  }
  setPin(x3::kEpdCs, 1);

  // Release pins cleanly before SPI2 claims them.
  pinInput(x3::kSpiSclk);
  pinInput(x3::kSpiMosi);
  pinInput(x3::kEpdCs, true);
  pinInput(x3::kEpdDc);
  pinInput(x3::kEpdRst);

  _isUc8279 = (ver[2] == 0x66);
  LOG_INF("EPD", "VER=%02X %02X %02X busyTimeout=%u -> %s", ver[0], ver[1], ver[2], busyTimedOut ? 1 : 0,
          _isUc8279 ? "UC8279" : "UC8253");
}

void HalDisplay::begin() {
  (void)x3spi::epdDevice();
  pinOutput(x3::kEpdCs, 1);
  pinOutput(x3::kEpdDc, 1);
  gpio_hold_dis(static_cast<gpio_num_t>(x3::kEpdRst));
  pinOutput(x3::kEpdRst, 1);
  pinInput(x3::kEpdBusy);

  if (!_frameBuffer) {
    _frameBuffer = static_cast<uint8_t*>(malloc(x3::kFrameBufferSize));
  }
  if (_frameBuffer) {
    memset(_frameBuffer, 0xFF, x3::kFrameBufferSize);
  }

  resetPanel();
  _isScreenOn = false;
  _baselineValid = false;
  _firstRefresh = true;
  _forceFullSyncNext = false;

  if (_isUc8279) {
    initUc8279();
  } else {
    initUc8253();
  }

  // Resync after a wake that did not leave the panel showing this framebuffer.
  const auto wakeupReason = gpio.getWakeupReason();
  if (wakeupReason == HalGPIO::WakeupReason::PowerButton || wakeupReason == HalGPIO::WakeupReason::AfterFlash ||
      wakeupReason == HalGPIO::WakeupReason::Other) {
    _forceFullSyncNext = true;
  }
}

void HalDisplay::clearScreen(const uint8_t color) const {
  if (_frameBuffer) {
    memset(_frameBuffer, color, x3::kFrameBufferSize);
  }
}

void HalDisplay::setInverted(const bool inverted) {
  if (_inverted == inverted) {
    return;
  }
  _inverted = inverted;
  _inversionDirty = true;
}

void HalDisplay::displayBuffer(RefreshMode mode) {
  if (!_frameBuffer) {
    _busyWaitWork = nullptr;
    _busyWaitWorkCtx = nullptr;
    return;
  }
  if (_inversionDirty && mode == FAST_REFRESH) {
    mode = HALF_REFRESH;
  }

  const uint32_t t0 = millis();
  if (_inverted) {
    invertBytes(_frameBuffer, x3::kFrameBufferSize);
  }
  if (_isUc8279) {
    displayUc8279(mode);
  } else {
    displayUc8253(mode);
  }
  if (_inverted) {
    invertBytes(_frameBuffer, x3::kFrameBufferSize);
  }
  _busyWaitWork = nullptr;
  _busyWaitWorkCtx = nullptr;
  _inversionDirty = false;
  LOG_INF("PERF", "panel %s %lums", refreshName(mode), static_cast<unsigned long>(millis() - t0));
}

void HalDisplay::deepSleep() {
  if (_isScreenOn) {
    cmd(CMD_POWER_OFF);
    waitBusy();
    _isScreenOn = false;
  }
  cmd(CMD_DEEP_SLEEP);
  data(0xA5);
}

// -----------------------------------------------------------------------------
// Low-level SPI bus
// -----------------------------------------------------------------------------

void HalDisplay::resetPanel() {
  setPin(x3::kEpdRst, 1);
  delay(10);
  setPin(x3::kEpdRst, 0);
  delay(10);
  setPin(x3::kEpdRst, 1);
  delay(60);  // 10 ms + 50 ms X3 settle
}

void HalDisplay::cmd(const uint8_t c) {
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdDc, 0);
  setPin(x3::kEpdCs, 0);
  x3spi::writeByte(dev, c);
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::data(const uint8_t d) {
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdDc, 1);
  setPin(x3::kEpdCs, 0);
  x3spi::writeByte(dev, d);
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::data(const uint8_t* d, const uint16_t len) {
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdDc, 1);
  setPin(x3::kEpdCs, 0);
  x3spi::writeBytes(dev, d, len);
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::cmdData(const uint8_t c, const uint8_t* d, const uint16_t len) {
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdCs, 0);
  setPin(x3::kEpdDc, 0);
  x3spi::writeByte(dev, c);
  if (len > 0 && d != nullptr) {
    setPin(x3::kEpdDc, 1);
    x3spi::writeBytes(dev, d, len);
  }
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::cmdData2(const uint8_t c, const uint8_t d0, const uint8_t d1) {
  const uint8_t d[2] = {d0, d1};
  cmdData(c, d, 2);
}

void HalDisplay::waitBusy() {
  // X3 two-phase BUSY_N: wait for LOW edge (up to 1 s), then wait back to HIGH (up to 30 s).
  const unsigned long start = millis();
  uint8_t fastPolls = 40;
  while (getPin(x3::kEpdBusy) == 1) {
    if (fastPolls > 0) {
      --fastPolls;
      delayMicroseconds(50);
    } else {
      delay(1);
    }
    if (millis() - start > 1000) {
      return;
    }
  }
  bool longWait = false;
  while (getPin(x3::kEpdBusy) == 0) {
    if (!longWait && millis() - start > kBusyHookThresholdMs) {
      longWait = true;
    }
    if (longWait && _busyWaitWork) {
      if (_busyWaitSliceHook) {
        _busyWaitSliceHook(x3::kEpdBusy, 0);
      }
      BusyWaitWork work = _busyWaitWork;
      void* ctx = _busyWaitWorkCtx;
      _busyWaitWork = nullptr;
      _busyWaitWorkCtx = nullptr;
      work(ctx);
      if (_busyWaitSliceHook) {
        _busyWaitSliceHook(x3::kEpdBusy, 0);
      }
      continue;
    }
    if (!(longWait && _busyWaitSliceHook && _busyWaitSliceHook(x3::kEpdBusy, 0))) {
      delay(1);
    }
    if (millis() - start > 30000) {
      break;
    }
  }
}

void HalDisplay::sendPlane(const uint8_t ramCmd, const uint8_t* plane) {
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdCs, 0);
  setPin(x3::kEpdDc, 0);
  x3spi::writeByte(dev, ramCmd);
  setPin(x3::kEpdDc, 1);
  x3spi::writeBytes(dev, plane, x3::kFrameBufferSize);
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::fillPlane(const uint8_t ramCmd, const uint8_t fillByte) {
  alignas(4) uint8_t chunk[512];
  memset(chunk, fillByte, sizeof(chunk));
  spi_device_handle_t dev = x3spi::epdDevice();
  x3spi::acquire(dev);
  setPin(x3::kEpdCs, 0);
  setPin(x3::kEpdDc, 0);
  x3spi::writeByte(dev, ramCmd);
  setPin(x3::kEpdDc, 1);
  size_t remaining = x3::kFrameBufferSize;
  while (remaining > 0) {
    const size_t n = remaining > sizeof(chunk) ? sizeof(chunk) : remaining;
    x3spi::writeBytes(dev, chunk, n);
    remaining -= n;
  }
  setPin(x3::kEpdCs, 1);
  x3spi::release(dev);
}

void HalDisplay::triggerRefresh() {
  // PON only when rails are down; redundant PON gives no BUSY LOW edge.
  if (!_isScreenOn) {
    cmd(CMD_POWER_ON);
    waitBusy();
    _isScreenOn = true;
  }
  cmd(CMD_DISPLAY_REFRESH);
  waitBusy();
}

// -----------------------------------------------------------------------------
// UC8253 (original X3)
// -----------------------------------------------------------------------------

void HalDisplay::loadUc8253BankCdi(const uint8_t cdi0, const uint8_t cdi1, const x3lut::Uc8253Bank& bank) {
  cmdData2(CMD_VCOM_DATA_INTERVAL, cdi0, cdi1);
  cmdData(CMD_LUT_VCOM, bank.vcom, x3lut::kUc8253LutLen);
  cmdData(CMD_LUT_WW, bank.ww, x3lut::kUc8253LutLen);
  cmdData(CMD_LUT_BW, bank.bw, x3lut::kUc8253LutLen);
  cmdData(CMD_LUT_WB, bank.wb, x3lut::kUc8253LutLen);
  cmdData(CMD_LUT_BB, bank.bb, x3lut::kUc8253LutLen);
}

void HalDisplay::initUc8253() {
  static constexpr uint8_t kPanelSetting[] = {0x3F, 0x0A};
  static constexpr uint8_t kResolution[] = {0x03, 0x18, 0x02, 0x58};
  static constexpr uint8_t kGateStart[] = {0x00, 0x00, 0x00, 0x00};
  static constexpr uint8_t kPowerSetting[] = {0x07, 0x17, 0x3F, 0x3F, 0x17};
  static constexpr uint8_t kBooster[] = {0x25, 0x25, 0x3C, 0x37};

  cmdData(CMD_PANEL_SETTING, kPanelSetting, sizeof(kPanelSetting));
  cmdData(CMD_RESOLUTION, kResolution, sizeof(kResolution));
  cmdData(CMD_GATE_SOURCE_START, kGateStart, sizeof(kGateStart));
  cmd(CMD_POWER_OFF_SEQ);
  data(0x20);
  cmdData(CMD_POWER_SETTING, kPowerSetting, sizeof(kPowerSetting));
  cmd(CMD_VCOM_DC);
  data(0x24);
  cmdData(CMD_BOOSTER_SOFT_START, kBooster, sizeof(kBooster));
  cmd(CMD_PLL_CONTROL);
  data(0x09);
  cmd(CMD_LV_SELECTION);
  data(0x02);

  fillPlane(CMD_DTM1, 0xFF);
  cmd(CMD_DATA_STOP);
  fillPlane(CMD_DTM2, 0xFF);
  cmd(CMD_DATA_STOP);

  _initialFullsRemaining = 1;
}

void HalDisplay::displayUc8253(RefreshMode mode) {
  if (!_isScreenOn) {
    mode = HALF_REFRESH;
  }

  const bool fastMode = (mode == FAST_REFRESH);
  const bool halfMode = (mode == HALF_REFRESH);
  const bool doFullSync = (!fastMode && !halfMode) || !_baselineValid || _initialFullsRemaining > 0 || _forceFullSyncNext;
  const bool doHalfSync = halfMode && !doFullSync;

  if (doFullSync) {
    loadUc8253BankCdi(0x29, 0x07, x3lut::kUc8253Full);
    fillPlane(CMD_DTM1, 0xFF);
    cmd(CMD_DATA_STOP);
    sendPlane(CMD_DTM2, _frameBuffer);
  } else if (doHalfSync) {
    loadUc8253BankCdi(0xA9, 0x07, x3lut::kUc8253Half);
    sendPlane(CMD_DTM2, _frameBuffer);
  } else {
    loadUc8253BankCdi(0x29, 0x07, x3lut::kUc8253Fast);
    sendPlane(CMD_DTM2, _frameBuffer);
  }

  triggerRefresh();
  if (!fastMode) {
    delay(200);
  }

  // Initial post-boot conditioning pass (skipped on explicit resync with 0 passes).
  if (doFullSync && !_forceFullSyncNext && _initialFullsRemaining == 1) {
    loadUc8253BankCdi(0xA9, 0x07, x3lut::kUc8253Normal);
    cmd(CMD_PARTIAL_IN);
    cmdData(CMD_PARTIAL_WINDOW, kFullWindow, sizeof(kFullWindow));
    sendPlane(CMD_DTM2, _frameBuffer);
    cmd(CMD_PARTIAL_OUT);
    triggerRefresh();
  }

  sendPlane(CMD_DTM1, _frameBuffer);
  cmd(CMD_DATA_STOP);
  _baselineValid = true;

  // First differential after a full garbles on UC8253; spend a no-op fast settle.
  if (doFullSync) {
    loadUc8253BankCdi(0x29, 0x07, x3lut::kUc8253Fast);
    sendPlane(CMD_DTM2, _frameBuffer);
    triggerRefresh();
    sendPlane(CMD_DTM1, _frameBuffer);
    cmd(CMD_DATA_STOP);
  }

  if (doFullSync && _initialFullsRemaining > 0) {
    _initialFullsRemaining--;
  }
  _forceFullSyncNext = false;
}

// -----------------------------------------------------------------------------
// UC8279d (newer X3 batch)
// -----------------------------------------------------------------------------

void HalDisplay::loadUc8279Bank(const uint8_t (*bank)[43]) {
  for (int t = 0; t < 5; ++t) {
    cmd(bank[t][0]);
    data(&bank[t][1], 42);
  }
}

void HalDisplay::initUc8279() {
  uint16_t i = 0;
  while (i < sizeof(x3lut::kUc8279Init)) {
    const uint8_t c = x3lut::kUc8279Init[i++];
    const uint8_t n = x3lut::kUc8279Init[i++];
    cmdData(c, n > 0 ? &x3lut::kUc8279Init[i] : nullptr, n);
    i += n;
  }
  _initialFullsRemaining = 2;
}

void HalDisplay::displayUc8279(const RefreshMode mode) {
  const bool unknownOld = !_baselineValid;
  const bool useGc = (mode != FAST_REFRESH) || unknownOld || _forceFullSyncNext || _initialFullsRemaining > 0;

  // Without a baseline, write target to BOTH DTM1 and DTM2 so GC selects only the
  // DC-balanced WW/BB rows instead of one-way WB.
  if (unknownOld) {
    cmd(CMD_PARTIAL_IN);
    cmdData(CMD_PARTIAL_WINDOW, kFullWindow, sizeof(kFullWindow));
    sendPlane(CMD_DTM1, _frameBuffer);
    cmd(CMD_DATA_STOP);
  } else {
    cmd(CMD_PARTIAL_IN);
  }
  sendPlane(CMD_DTM2, _frameBuffer);
  cmd(CMD_DATA_STOP);

  cmd(CMD_VCOM_DATA_INTERVAL);
  data(_firstRefresh ? x3lut::kUc8279CdiFirst : x3lut::kUc8279CdiLater);
  loadUc8279Bank(useGc ? x3lut::kUc8279BwGc : x3lut::kUc8279BwDu);

  triggerRefresh();

  cmd(CMD_VCOM_DATA_INTERVAL);
  data(x3lut::kUc8279CdiLater);

  // Sync DTM1 inside the PTL window before PTOUT so subsequent DU diffs align.
  sendPlane(CMD_DTM1, _frameBuffer);
  cmd(CMD_DATA_STOP);
  cmd(CMD_PARTIAL_OUT);

  _baselineValid = true;
  _firstRefresh = false;
  _forceFullSyncNext = false;
  if (useGc && _initialFullsRemaining > 0) {
    _initialFullsRemaining--;
  }
}
