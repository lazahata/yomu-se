#pragma once

#include <Logging.h>
#include <Memory.h>

#include <memory>
#include <utility>

#include "app/MappedInput.h"
#include "ui/UiText.h"

class Gfx;

class Screen {
  friend class ScreenManager;

 protected:
  const char* name;
  Gfx& gfx;
  MappedInput& input;

 public:
  Screen(const char* name, Gfx& gfx, MappedInput& input) : name(name), gfx(gfx), input(input) {}
  virtual ~Screen() = default;

  virtual void onEnter();
  virtual void onExit();
  // Pop restores the parent without onEnter(); override to refresh state that
  // must change when this screen is uncovered. Call the base so the next
  // presentUi() uses HALF_REFRESH.
  virtual void onResume();
  // Called on every live screen (active and stacked) right before deep sleep
  // shuts down storage. Override to flush deferred SD writes.
  virtual void onBeforeSleep() {}
  virtual void loop() {}
  virtual void render() {}
  virtual bool isReader() const { return false; }
  virtual bool isShowingReaderPage() const { return false; }
  virtual bool blocksSleep() const { return false; }

  void requestUpdate();
  // levels > 1 pops through intermediate screens without resuming them.
  void finish(int levels = 1);
  void push(std::unique_ptr<Screen> screen);
  void goHome();

  // Allocates a child screen with nothrow new, logs + shows OOM notice on
  // failure, clears notice and pushes on success.
  template <typename T, typename... Args>
  bool pushNew(const char* tag, Args&&... args) {
    auto screen = makeUniqueNoThrow<T>(gfx, input, std::forward<Args>(args)...);
    if (!screen) {
      LOG_ERR("SCR", "OOM: %s", tag);
      setNotice(uiText::tr().outOfMemory);
      return false;
    }
    notice = nullptr;
    push(std::move(screen));
    return true;
  }

  // HALF_REFRESH on the first paint after enter/resume, FAST afterwards.
  void presentUi();

 protected:
  void requestCleanRefresh() { needsCleanRefresh = true; }
  // One line a screen can show after a failure that would otherwise look like
  // a dead button. Cleared by the screen when the next action succeeds.
  const char* notice = nullptr;
  void setNotice(const char* text);
  // y < 0 draws just above the bottom edge.
  void drawNotice(int y = -1);

 private:
  bool needsCleanRefresh = true;
};
