#pragma once

#include <cstddef>
#include <cstdint>

// Flash an ESP32 app image from the SD card into the next OTA slot.
namespace sdUpdate {

enum class Error : uint8_t {
  None,
  FileNotFound,
  CouldNotOpen,
  CouldNotRead,
  FileTooSmall,
  FileTooLarge,
  InvalidFormat,
  WrongDevice,
  InvalidFirmware,
  WriteFailed,
};

struct Check {
  bool ok = false;
  size_t size = 0;
  Error error = Error::InvalidFirmware;
};

Check inspect(const char* path);

// Writes the image. Does not restart. Does not paint (SD and the panel share SPI).
Error flash(const char* path);

const char* errorName(Error err);

}  // namespace sdUpdate
