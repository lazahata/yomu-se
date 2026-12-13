#pragma once

#include <cstdint>

// Shared I2C bus helpers for the X3's BQ27220, DS3231, and QMI8658 on Wire.
namespace x3i2c {

void ensureBus();
bool writeReg(uint8_t addr, uint8_t reg, uint8_t value);
bool writeRegs(uint8_t addr, uint8_t reg, const uint8_t* src, uint8_t len);
bool readRegs(uint8_t addr, uint8_t reg, uint8_t* dst, uint8_t len);
bool readReg16LE(uint8_t addr, uint8_t reg, uint16_t& out);

}  // namespace x3i2c
