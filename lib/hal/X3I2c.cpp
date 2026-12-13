#include "X3I2c.h"

#include <driver/i2c_master.h>

#include <cstring>

#include "X3Pins.h"

namespace x3i2c {

namespace {

constexpr int kTimeoutMs = 50;
constexpr size_t kMaxDevices = 4;
constexpr size_t kMaxWriteLen = 16;

struct DeviceEntry {
  uint8_t addr = 0;
  i2c_master_dev_handle_t handle = nullptr;
};

i2c_master_bus_handle_t s_bus = nullptr;
DeviceEntry s_devices[kMaxDevices];
size_t s_deviceCount = 0;

i2c_master_dev_handle_t deviceFor(const uint8_t addr) {
  ensureBus();
  if (!s_bus) {
    return nullptr;
  }
  for (size_t i = 0; i < s_deviceCount; ++i) {
    if (s_devices[i].addr == addr) {
      return s_devices[i].handle;
    }
  }
  if (s_deviceCount >= kMaxDevices) {
    return nullptr;
  }
  i2c_device_config_t devCfg{};
  devCfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  devCfg.device_address = addr;
  devCfg.scl_speed_hz = x3::kI2cHz;
  i2c_master_dev_handle_t handle = nullptr;
  if (i2c_master_bus_add_device(s_bus, &devCfg, &handle) != ESP_OK) {
    return nullptr;
  }
  s_devices[s_deviceCount++] = {addr, handle};
  return handle;
}

}  // namespace

void ensureBus() {
  if (s_bus) {
    return;
  }
  i2c_master_bus_config_t busCfg{};
  busCfg.i2c_port = I2C_NUM_0;
  busCfg.sda_io_num = static_cast<gpio_num_t>(x3::kI2cSda);
  busCfg.scl_io_num = static_cast<gpio_num_t>(x3::kI2cScl);
  busCfg.clk_source = I2C_CLK_SRC_DEFAULT;
  busCfg.glitch_ignore_cnt = 7;
  busCfg.flags.enable_internal_pullup = true;
  (void)i2c_new_master_bus(&busCfg, &s_bus);
}

bool writeReg(const uint8_t addr, const uint8_t reg, const uint8_t value) {
  return writeRegs(addr, reg, &value, 1);
}

bool writeRegs(const uint8_t addr, const uint8_t reg, const uint8_t* src, const uint8_t len) {
  if (len > kMaxWriteLen || (len > 0 && src == nullptr)) {
    return false;
  }
  i2c_master_dev_handle_t dev = deviceFor(addr);
  if (!dev) {
    return false;
  }
  uint8_t buf[1 + kMaxWriteLen];
  buf[0] = reg;
  if (len > 0) {
    memcpy(buf + 1, src, len);
  }
  return i2c_master_transmit(dev, buf, 1u + len, kTimeoutMs) == ESP_OK;
}

bool readRegs(const uint8_t addr, const uint8_t reg, uint8_t* dst, const uint8_t len) {
  if (!dst || len == 0) {
    return false;
  }
  i2c_master_dev_handle_t dev = deviceFor(addr);
  if (!dev) {
    return false;
  }
  return i2c_master_transmit_receive(dev, &reg, 1, dst, len, kTimeoutMs) == ESP_OK;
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
