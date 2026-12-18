#include "screens/ReaderScreen.h"

#include <Gfx.h>
#include <HalDisplay.h>
#include <HalPowerManager.h>
#include <HalTiltSensor.h>
#include <HalTime.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "app/BookProgress.h"
#include "app/Power.h"
#include "app/Settings.h"
#include "screens/ChapterSelectionScreen.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

namespace {
constexpr unsigned long kProgressSaveDelayMs = 1500;

const char* xtcErrorText(const xtc::Error err) {
  const auto& t = uiText::tr();
  switch (err) {
    case xtc::Error::FileNotFound:
      return t.fileNotFound;
    case xtc::Error::InvalidMagic:
      return t.invalidFormat;
    case xtc::Error::InvalidVersion:
      return t.unsupportedVersion;
    case xtc::Error::CorruptedHeader:
      return t.corrupted;
    case xtc::Error::PageOutOfRange:
      return t.pageOutOfRange;
    case xtc::Error::ReadError:
      return t.couldNotReadFile;
    case xtc::Error::TooLarge:
      return t.pageTooLarge;
    case xtc::Error::OutOfMemory:
      return t.outOfMemory;
    case xtc::Error::DecodeFailed:
      return t.decodeFailed;
    case xtc::Error::Ok:
    default:
      return t.unknownError;
  }
}
}  // namespace

ReaderScreen::ReaderScreen(Gfx& gfx, MappedInput& input, const char* path) : Screen("Reader", gfx, input) {
  snprintf(bookPath, sizeof(bookPath), "%s", path ? path : "");
}

bool ReaderScreen::tryOpen() {
  renderedPage = false;
  if (book.open(bookPath) != xtc::Error::Ok) {
    LOG_ERR("RDR", "Failed to open %s: %s", bookPath, xtc::errorName(book.lastError()));
    loaded = false;
    return false;
  }
  loaded = true;
  pageFailed = false;
  memFailed = false;
  progressDirty = false;
  lastTurnDir = 1;
  page = BookProgress::load(bookPath);
  if (page >= book.pageCount()) {
    LOG_INF("RDR", "Saved page %lu past end (%u), clamping", static_cast<unsigned long>(page), book.pageCount());
    page = book.pageCount() > 0 ? book.pageCount() - 1 : 0;
  }
  if (strcmp(settings.lastBookPath, bookPath) != 0) {
    snprintf(settings.lastBookPath, sizeof(settings.lastBookPath), "%s", bookPath);
    settings.save();
  }
  LOG_INF("RDR", "Open %s page %lu/%u '%s'", bookPath, static_cast<unsigned long>(page + 1), book.pageCount(),
          book.title());
  return true;
}

void ReaderScreen::flushProgress() {
  if (!loaded || !progressDirty) {
    return;
  }
  HalPowerManager::Lock powerLock;
  BookProgress::save(bookPath, page);
  progressDirty = false;
}

void ReaderScreen::onEnter() {
  Screen::onEnter();
  pagesUntilFull = 1;
  tryOpen();
  requestUpdate();
}

void ReaderScreen::onExit() {
  flushProgress();
  renderedPage = false;
  book.close();
  halTiltSensor.clearPendingEvents();
  Screen::onExit();
}

void ReaderScreen::onResume() {
  pagesUntilFull = 1;
  renderedPage = false;
}

void ReaderScreen::onBeforeSleep() { flushProgress(); }

void ReaderScreen::loop() {
  if (!loaded) {
    (void)input.consumeReaderPageDelta();
    if (input.wasReleased(MappedInput::Button::Back)) {
      finish();
    } else if (input.wasReleased(MappedInput::Button::Confirm)) {
      tryOpen();
      requestUpdate();
    }
    return;
  }

  if (pageFailed || memFailed) {
    if (input.wasReleased(MappedInput::Button::Back)) {
      finish();
      return;
    }
    if (input.wasReleased(MappedInput::Button::Confirm)) {
      pageFailed = false;
      memFailed = false;
      requestUpdate();
      return;
    }
  } else if (input.wasReleased(MappedInput::Button::Back)) {
    finish();
    return;
  } else if (input.wasReleased(MappedInput::Button::Confirm)) {
    flushProgress();
    pagesUntilFull = 1;
    const auto& chapterList = book.getChapters();
    if (!pushNew<ChapterSelectionScreen>(
            "chapters", chapterList, page, book.pageCount(), [this](const uint32_t target) { jumpToPage(target); },
            book.chapterReadFailed())) {
      memFailed = true;
      notice = nullptr;
      requestUpdate();
    }
    return;
  }

  bool moved = false;
  const int delta = input.consumeReaderPageDelta();
  if (delta > 0) {
    const uint32_t maxForward = book.pageCount() > 0 ? book.pageCount() - 1 - page : 0;
    const uint32_t step = std::min(static_cast<uint32_t>(delta), maxForward);
    if (step > 0) {
      page += step;
      lastTurnDir = 1;
      moved = true;
    } else {
      LOG_DBG("RDR", "Already last page");
    }
  } else if (delta < 0) {
    const uint32_t step = std::min(static_cast<uint32_t>(-delta), page);
    if (step > 0) {
      page -= step;
      lastTurnDir = -1;
      moved = true;
    } else {
      LOG_DBG("RDR", "Already first page");
    }
  }
  if (moved) {
    pageFailed = false;
    memFailed = false;
    progressDirty = true;
    progressDirtyAt = millis();
    LOG_DBG("RDR", "Page %lu/%u", static_cast<unsigned long>(page + 1), book.pageCount());
    requestUpdate();
  } else if (progressDirty && (millis() - progressDirtyAt) >= kProgressSaveDelayMs) {
    flushProgress();
  }
}

void ReaderScreen::showStatus(const char* title, const char* detail, const char* hint) {
  gfx.clear(false);
  const char* lines[] = {title, detail, hint};
  ui::drawCenteredLines(gfx, lines, 3, true, 36);
  gfx.present(HalDisplay::HALF_REFRESH);
  pagesUntilFull = 1;
}

void ReaderScreen::jumpToPage(const uint32_t targetPage) {
  if (!loaded || targetPage >= book.pageCount()) {
    return;
  }
  page = targetPage;
  lastTurnDir = 1;
  pageFailed = false;
  memFailed = false;
  pagesUntilFull = 1;
  progressDirty = true;
  progressDirtyAt = millis();
  LOG_INF("RDR", "Jumped to page %lu/%u", static_cast<unsigned long>(page + 1), book.pageCount());
  requestUpdate();
}

void ReaderScreen::showPageError() {
  const auto& t = uiText::tr();
  const char* detail = xtcErrorText(book.lastError());
  const char* title = t.couldNotReadFile;
  if (detail == title || detail == t.outOfMemory) {
    title = detail;
    detail = nullptr;
  }
  showStatus(title, detail, t.confirmRetry);
}

void ReaderScreen::prefetchNext() {
  const int queued = input.queuedPageDelta();
  if (queued >= -1 && queued <= 1) {
    const int dir = (queued != 0) ? queued : lastTurnDir;
    if (dir > 0 && page + 1 < book.pageCount()) {
      book.prefetchPage(page + 1, gfx.width(), gfx.height());
    } else if (dir < 0 && page > 0) {
      book.prefetchPage(page - 1, gfx.width(), gfx.height());
    }
  } else {
    LOG_DBG("RDR", "Skip prefetch (queued delta %d)", queued);
  }
}

void ReaderScreen::render() {
  const auto& t = uiText::tr();
  if (!loaded) {
    renderedPage = false;
    showStatus(t.couldNotOpenBook, xtcErrorText(book.lastError()), t.confirmRetry);
    return;
  }
  if (memFailed) {
    renderedPage = false;
    showStatus(t.outOfMemory, nullptr, t.confirmRetry);
    return;
  }
  if (pageFailed) {
    renderedPage = false;
    showPageError();
    return;
  }

  // Run next-page SD prefetch while the panel drives the refresh (EPD CS is HIGH).
  struct PrefetchCtx {
    ReaderScreen* self;
    bool ran;
  };
  PrefetchCtx prefetchCtx{this, false};
  display.setBusyWaitWork(
      [](void* raw) {
        auto* ctx = static_cast<PrefetchCtx*>(raw);
        ctx->ran = true;
        ctx->self->prefetchNext();
      },
      &prefetchCtx);

  const bool painted = book.drawPage(gfx, page, pagesUntilFull, settings.refreshEveryNPages);
  display.setBusyWaitWork(nullptr, nullptr);
  if (!painted) {
    LOG_ERR("RDR", "Blit page %lu failed: %s", static_cast<unsigned long>(page), xtc::errorName(book.lastError()));
    renderedPage = false;
    pageFailed = true;
    showPageError();
    return;
  }
  renderedPage = true;
  if (power::tiltLocked()) {
    power::paintGyroOffMarker();
  }
  if (!prefetchCtx.ran) {
    prefetchNext();
  }
}
