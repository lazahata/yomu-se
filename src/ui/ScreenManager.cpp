#include "ui/ScreenManager.h"

#include <HalPowerManager.h>
#include <Logging.h>
#include <Memory.h>

#include "screens/BrowserScreen.h"
#include "screens/HomeScreen.h"
#include "screens/LanguageScreen.h"
#include "screens/MessageScreen.h"
#include "screens/ReaderScreen.h"
#include "screens/SettingsScreen.h"
#include "screens/WifiListScreen.h"

namespace {
template <typename T, typename... Args>
std::unique_ptr<T> makeScreen(Gfx& gfx, MappedInput& input, const char* tag, Args&&... args) {
  auto screen = makeUniqueNoThrow<T>(gfx, input, std::forward<Args>(args)...);
  if (!screen) {
    LOG_ERR("SCR", "OOM: %s", tag);
  }
  return screen;
}
}  // namespace

void ScreenManager::applyPending() {
  while (pendingAction != Pending::None) {
    input.resetPendingPageTaps();

    // Snapshot and clear before calling onExit()/onEnter()/onResume() so any
    // transition queued inside a lifecycle hook is preserved and processed on
    // the next iteration instead of being clobbered.
    const Pending action = pendingAction;
    int popLevels = pendingPopLevels;
    std::unique_ptr<Screen> next = std::move(pending);
    pendingAction = Pending::None;
    pendingPopLevels = 1;

    if (action == Pending::Pop) {
      while (popLevels > 0) {
        if (current) {
          current->onExit();
          current.reset();
        }
        if (pendingAction != Pending::None) {
          break;
        }
        if (stack.empty()) {
          goHome();
          break;
        }
        current = std::move(stack.back());
        stack.pop_back();
        --popLevels;
      }
      if (pendingAction == Pending::None && current) {
        current->onResume();
        dirty = true;
      }
      continue;
    }

    if (!next) {
      continue;
    }

    if (action == Pending::Replace) {
      if (current) {
        current->onExit();
        current.reset();
      }
      while (!stack.empty()) {
        std::unique_ptr<Screen> stacked = std::move(stack.back());
        stack.pop_back();
        if (stacked) {
          stacked->onExit();
        }
      }
    } else if (action == Pending::Push) {
      if (current) {
        stack.push_back(std::move(current));
      }
    }

    current = std::move(next);
    if (current) {
      current->onEnter();
    }
    dirty = true;
  }
}

void ScreenManager::loop() {
  applyPending();
  if (current) {
    current->loop();
  }
  applyPending();
  if (dirty && current) {
    dirty = false;
    HalPowerManager::Lock powerLock;
    const uint32_t t0 = millis();
    current->render();
    // Includes drawing and the panel refresh. Subtract the PERF panel/base/gray
    // lines printed inside render() to see CPU time alone.
    LOG_INF("PERF", "ui %s %lums", current->name, static_cast<unsigned long>(millis() - t0));
  }
}

void ScreenManager::replace(std::unique_ptr<Screen> screen) {
  pending = std::move(screen);
  pendingAction = Pending::Replace;
}

void ScreenManager::push(std::unique_ptr<Screen> screen) {
  pending = std::move(screen);
  pendingAction = Pending::Push;
}

void ScreenManager::pop(const int levels) {
  pending.reset();
  pendingPopLevels = levels > 1 ? levels : 1;
  pendingAction = Pending::Pop;
}

void ScreenManager::goHome() {
  LOG_INF("SCR", "Home");
  auto home = makeScreen<HomeScreen>(gfx, input, "home");
  if (home) {
    replace(std::move(home));
  }
}

void ScreenManager::goToLanguageSetup() {
  LOG_INF("SCR", "Language setup");
  auto language = makeScreen<LanguageScreen>(gfx, input, "language", true);
  if (language) {
    replace(std::move(language));
  }
}

bool ScreenManager::goToReader(const char* path) {
  LOG_INF("SCR", "Reader %s", path ? path : "");
  auto reader = makeScreen<ReaderScreen>(gfx, input, "reader", path);
  if (!reader) {
    return false;
  }
  push(std::move(reader));
  return true;
}

bool ScreenManager::goToBrowser() {
  LOG_INF("SCR", "Browser");
  auto browser = makeScreen<BrowserScreen>(gfx, input, "browser", "/");
  if (!browser) {
    return false;
  }
  push(std::move(browser));
  return true;
}

bool ScreenManager::goToSettings() {
  LOG_INF("SCR", "Settings");
  auto settingsScreen = makeScreen<SettingsScreen>(gfx, input, "settings");
  if (!settingsScreen) {
    return false;
  }
  push(std::move(settingsScreen));
  return true;
}

bool ScreenManager::goToFirmwareUpdate(const bool recovery) {
  LOG_INF("SCR", "Firmware picker recovery=%d", recovery ? 1 : 0);
  auto browser = makeScreen<BrowserScreen>(gfx, input, "firmware", "/", BrowserScreen::Mode::Firmware);
  if (!browser) {
    return false;
  }
  if (recovery) {
    replace(std::move(browser));
  } else {
    push(std::move(browser));
  }
  return true;
}

bool ScreenManager::goToWifiFileTransfer() {
  LOG_INF("SCR", "Wi-Fi file transfer");
  auto wifiList = makeScreen<WifiListScreen>(gfx, input, "wifi");
  if (!wifiList) {
    return false;
  }
  push(std::move(wifiList));
  return true;
}

void ScreenManager::showMessage(const char* text, const bool rebootOnDismiss) {
  LOG_INF("SCR", "Message: %s", text ? text : "");
  auto message = makeScreen<MessageScreen>(gfx, input, "message", text, rebootOnDismiss);
  if (message) {
    replace(std::move(message));
  }
}

void ScreenManager::flushBeforeSleep() {
  if (current) {
    current->onBeforeSleep();
  }
  for (auto& stacked : stack) {
    if (stacked) {
      stacked->onBeforeSleep();
    }
  }
}
