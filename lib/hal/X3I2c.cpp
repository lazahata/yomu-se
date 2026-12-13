#include "X3I2c.h"

#include <Wire.h>

#include "X3Pins.h"

namespace x3i2c {

void ensureBus() {
  static bool initialized = false;
  if (initialized) {
    return;
  }
  Wire.begin(x3::kI2cSda, x3::kI2cScl, x3::kI2cHz);
  initialized = true;
}

bool writeReg(const uint8_t addr, const uint8_t reg, const uint8_t value) {
  return writeRegs(addr, reg, &value, 1);
}

bool writeRegs(const uint8_t addr, const uint8_t reg, const uint8_t* src, const uint8_t len) {
  ensureBus();
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (len > 0 && src != nullptr) {
    Wire.write(src, len);
  }
  return Wire.endTransmission() == 0;
}

bool readRegs(const uint8_t addr, const uint8_t reg, uint8_t* dst, const uint8_t len) {
  ensureBus();
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  if (Wire.requestFrom(addr, len, static_cast<uint8_t>(true)) < len) {
    while (Wire.available()) {
      Wire.read();
    }
    return false;
  }
  for (uint8_t i = 0; i < len; ++i) {
    dst[i] = static_cast<uint8_t>(Wire.read());
  }
  return true;
}

bool readReg16LE(const uint8_t addr, const uint8_t reg, uint16_t& out) {
  uint8_t raw[2] = {};
  if (!readRegs(addr, reg, raw, sizeof(raw))) {
    return false;
  }
  out = static_cast<uint16_t>(raw[0]) | (static_cast<uint16_t>(raw[1]) << 8);
  return true;
}

}  // namespace x3i2c
