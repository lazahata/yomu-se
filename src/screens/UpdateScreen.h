#pragma once

#include "ui/Screen.h"
#include "update/SdUpdate.h"

class UpdateScreen final : public Screen {
  char firmwarePath[512]{};
  sdUpdate::Check check{};
  enum class State { Confirm, Updating, Failed } state = State::Confirm;
  bool started = false;
  sdUpdate::Error error = sdUpdate::Error::None;

 public:
  UpdateScreen(Gfx& gfx, MappedInput& input, const char* path);
  void onEnter() override;
  void loop() override;
  void render() override;
  bool blocksSleep() const override { return true; }
};
