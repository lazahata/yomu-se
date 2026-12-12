#include <BatteryMonitor.h>
#include <HalGPIO.h>
#include <SPI.h>
#include <Wire.h>
#include <XteinkDetect.h>
#include <esp_sleep.h>

// Global HalGPIO instance
HalGPIO gpio;

namespace X3GPIO {

void ensureWire() {
  static bool initialized = false;
  if (initialized) {
    return;
  }
  const auto& g = BoardConfig::ACTIVE.batteryGauge;
  if (g.i2cSda >= 0 && g.i2cScl >= 0) {
    Wire.begin(g.i2cSda, g.i2cScl, g.i2cHz ? g.i2cHz : 400000);
    initialized = true;
  }
}

bool readI2CReg16LE(uint8_t addr, uint8_t reg, uint16_t* outValue) {
  ensureWire();
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(addr, static_cast<uint8_t>(2), static_cast<uint8_t>(true)) < 2) {
    while (Wire.available()) {
      Wire.read();
    }
    return false;
  }
  const uint8_t lo = Wire.read();
  const uint8_t hi = Wire.read();
  *outValue = (static_cast<uint16_t>(hi) << 8) | lo;
  return true;
}

bool readBQ27220CurrentMA(int16_t* outCurrent) {
  uint16_t raw = 0;
  if (!readI2CReg16LE(I2C_ADDR_BQ27220, BQ27220_CUR_REG, &raw)) {
    return false;
  }
  *outCurrent = static_cast<int16_t>(raw);
  return true;
}

}  // namespace X3GPIO

void HalGPIO::begin() {
#if FREEINK_DEVICE_X3 && !FREEINK_DEVICE_X4 && !FREEINK_DEVICE_X4CLASSIC
  _deviceType = DeviceType::X3;
  BoardConfig::selectDevice(BoardConfig::Board::XteinkX3);
#elif FREEINK_DEVICE_X4CLASSIC && !FREEINK_DEVICE_X3 && !FREEINK_DEVICE_X4
  // Both side keys (Up/GPIO0 and Down/GPIO7) page back in the reader. The four
  // bottom keys are Left, Right, Confirm, and Back. A short power press is Back.
  _deviceType = DeviceType::X4;
  BoardConfig::selectDevice(BoardConfig::Board::XteinkX4Classic);
#else
#error "Build one device per firmware env (e.g. -DFREEINK_DEVICE_X3=1)."
#endif

  // Per-batch panel. X3: UC8253/UC8279. X4 Classic: SSD1677/UC8179/UC8279.
  // Probe before SPI owns the display pins. X3's facade keys off the sibling
  // board profile. X4 Classic has no MISO; the probe reads VER half-duplex.
  freeink::applyXteinkDisplayController();
#if FREEINK_DEVICE_X3
  if (BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) {
    BoardConfig::selectDevice(BoardConfig::Board::XteinkX3Uc8279);
  }
  // Shared with the panel, and Wi-Fi runs on this core. Even 20 MHz still hit
  // sporadic SPI write errors during sustained Wi-Fi uploads on battery;
  // 10 MHz (exact 80 MHz / 8 APB divider) keeps ~1 MB/s while stabilizing writes.
  BoardConfig::ACTIVE.sd.spiHz = 10000000;
  // C3 display bus. X4 Classic pins come from the board profile inside
  // display.begin(); claiming these GPIOs would steal its buttons and reset.
  SPI.begin(EPD_SCLK, SPI_MISO, EPD_MOSI, EPD_CS);
#endif
  inputMgr.begin();
}

const char* HalGPIO::shortName() const {
  if (deviceIsX3()) return "x3";
  return "x4c";
}

void HalGPIO::update() { inputMgr.update(); }

bool HalGPIO::isPressed(uint8_t buttonIndex) const { return inputMgr.isPressed(buttonIndex); }

bool HalGPIO::wasPressed(uint8_t buttonIndex) const { return inputMgr.wasPressed(buttonIndex); }

bool HalGPIO::wasAnyPressed() const { return inputMgr.wasAnyPressed(); }

bool HalGPIO::wasReleased(uint8_t buttonIndex) const { return inputMgr.wasReleased(buttonIndex); }

bool HalGPIO::wasAnyReleased() const { return inputMgr.wasAnyReleased(); }

unsigned long HalGPIO::getPowerButtonHeldTime() const { return inputMgr.getPowerButtonHeldTime(); }

bool HalGPIO::isXteinkDevice() const {
  return BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3Uc8279;
}

bool HalGPIO::verifyPowerButtonWakeup(uint16_t requiredDurationMs, bool shortPressAllowed) {
  // X4 Pro wakes on any power-button press; other boards retain the configured
  // hold-duration verification below.
  if (BoardConfig::isX4Pro() || BoardConfig::ACTIVE.input.power < 0) {
    return true;
  }
  if (shortPressAllowed) {
    // Fast path - no duration check needed
    return true;
  }
  // TODO: Intermittent edge case remains: a single tap followed by another single tap
  // can still power on the device. Tighten wake debounce/state handling here.

  // Calibrate: subtract boot time already elapsed, assuming button held since boot.
  const unsigned long calibration = millis();
  const unsigned long calibratedDuration = (calibration < requiredDurationMs) ? (requiredDurationMs - calibration) : 1;

  const auto start = millis();
  inputMgr.update();
  // inputMgr.isPressed() may take up to ~500ms to return correct state
  while (!inputMgr.isPressed(BTN_POWER) && millis() - start < 1000) {
    delay(10);
    inputMgr.update();
  }
  if (inputMgr.isPressed(BTN_POWER)) {
    do {
      delay(10);
      inputMgr.update();
    } while (inputMgr.isPressed(BTN_POWER) && inputMgr.getPowerButtonHeldTime() < calibratedDuration);
    if (inputMgr.getPowerButtonHeldTime() < calibratedDuration) {
      return false;
    }
  } else {
    return false;
  }
  return true;
}

bool HalGPIO::isUsbConnected() const {
  if (deviceIsX3()) {
    // X3: infer USB/charging via BQ27220 Current() register (0x0C, signed mA).
    // Positive current means charging.
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
      int16_t currentMa = 0;
      if (X3GPIO::readBQ27220CurrentMA(&currentMa)) {
        return currentMa > 0;
      }
      delay(2);
    }
    return false;
  }
  if (BoardConfig::ACTIVE.usbDetect >= 0) {
    return digitalRead(BoardConfig::ACTIVE.usbDetect) == HIGH;
  }
  // X4 Classic has no USB-detect GPIO. The CW2017 cannot see VBUS, so the
  // charge STAT pin (GPIO21, active high) stands in. A full battery that has
  // stopped charging reads as unplugged.
  static const BatteryMonitor battery;
  return battery.isCharging();
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const auto resetReason = esp_reset_reason();

  const bool usbConnected = isUsbConnected();

  if (resetReason == ESP_RST_DEEPSLEEP &&
      (wakeupCause == ESP_SLEEP_WAKEUP_GPIO || wakeupCause == ESP_SLEEP_WAKEUP_EXT1)) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && !usbConnected) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_UNKNOWN && usbConnected) {
    return WakeupReason::AfterFlash;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && usbConnected) {
    return WakeupReason::AfterUSBPower;
  }
  return WakeupReason::Other;
}
