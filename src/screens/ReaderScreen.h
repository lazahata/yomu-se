#pragma once

#include <Xtc.h>

#include "ui/Screen.h"

class ReaderScreen final : public Screen {
  char bookPath[512]{};
  XtcBook book;
  uint32_t page = 0;
  int pagesUntilFull = 0;
  int lastTurnDir = 1;
  bool loaded = false;
  bool progressDirty = false;
  unsigned long progressDirtyAt = 0;
  // Held over the page until Confirm retries or a page turn leaves it.
  bool pageFailed = false;
  bool memFailed = false;
  bool renderedPage = false;

  bool tryOpen();
  void flushProgress();
  void prefetchNext();
  void showStatus(const char* title, const char* detail = nullptr, const char* hint = nullptr);
  void showPageError();

 public:
  ReaderScreen(Gfx& gfx, MappedInput& input, const char* path);
  void onEnter() override;
  void onExit() override;
  void onResume() override;
  void onBeforeSleep() override;
  void loop() override;
  void render() override;
  bool isReader() const override { return true; }
  bool isShowingReaderPage() const override { return loaded && !pageFailed && !memFailed && renderedPage; }

  void jumpToPage(uint32_t targetPage);
};
