#include "screens/BrowserScreen.h"

#include <Gfx.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>

#include "ui/ScreenManager.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"
#include "screens/UpdateScreen.h"

namespace {
bool hasExt(const char* name, const char* ext) {
  const size_t n = strlen(name);
  const size_t e = strlen(ext);
  if (n < e) {
    return false;
  }
  for (size_t i = 0; i < e; ++i) {
    char a = name[n - e + i];
    if (a >= 'A' && a <= 'Z') {
      a = static_cast<char>(a - 'A' + 'a');
    }
    if (a != ext[i]) {
      return false;
    }
  }
  return true;
}

std::string joinPath(const char* dir, const char* name) {
  if (!dir || dir[0] == '\0' || (dir[0] == '/' && dir[1] == '\0')) {
    std::string out = "/";
    out += name ? name : "";
    return out;
  }
  std::string out = dir;
  if (out.back() != '/') {
    out += '/';
  }
  out += name ? name : "";
  return out;
}
}  // namespace

BrowserScreen::BrowserScreen(Gfx& gfx, MappedInput& input, const char* initialPath, const Mode mode)
    : Screen(mode == Mode::Firmware ? "Firmware" : "Browser", gfx, input),
      path(initialPath && initialPath[0] ? initialPath : "/"),
      mode(mode) {}

void BrowserScreen::load() {
  entries.clear();
  entries.reserve(64);
  unreadable = false;
  HalFile root = Storage.open(path.c_str());
  if (!root || !root.isDirectory()) {
    unreadable = true;
    LOG_ERR("DIR", "Cannot open %s", path.c_str());
    return;
  }
  constexpr size_t kMaxEntries = 256;
  char name[HalFile::kMaxNameBytes];
  for (HalFile file = root.openNextFile(); file; file = root.openNextFile()) {
    if (entries.size() >= kMaxEntries) {
      break;
    }
    if (file.getName(name, sizeof(name)) == 0) {
      continue;
    }
    if (name[0] == '.' || strcmp(name, "System Volume Information") == 0) {
      continue;
    }
    if (file.isDirectory()) {
      std::string row = name;
      row += '/';
      entries.push_back(std::move(row));
    } else if (mode == Mode::Firmware ? hasExt(name, ".bin") : hasExt(name, ".xtc")) {
      entries.emplace_back(name);
    }
  }
  std::sort(entries.begin(), entries.end(), [](const std::string& a, const std::string& b) {
    const bool aDir = !a.empty() && a.back() == '/';
    const bool bDir = !b.empty() && b.back() == '/';
    if (aDir != bDir) {
      return aDir;
    }
    return strcasecmp(a.c_str(), b.c_str()) < 0;
  });
  if (index >= static_cast<int>(entries.size())) {
    index = 0;
  }
  window = 0;
  LOG_INF("DIR", "%s (%u items)", path.c_str(), static_cast<unsigned>(entries.size()));
}

void BrowserScreen::onEnter() {
  Screen::onEnter();
  load();
  requestUpdate();
}

void BrowserScreen::onResume() {
  Screen::onResume();
  load();
}

void BrowserScreen::goUp() {
  notice = nullptr;
  if (path == "/") {
    finish();
    return;
  }
  const auto slash = path.find_last_of('/');
  if (slash == std::string::npos || slash == 0) {
    path = "/";
  } else {
    path.resize(slash);
  }
  index = 0;
  load();
  requestUpdate();
}

void BrowserScreen::activate() {
  if (entries.empty()) {
    return;
  }
  const std::string& name = entries[static_cast<size_t>(index)];
  if (!name.empty() && name.back() == '/') {
    notice = nullptr;
    path = joinPath(path.c_str(), name.substr(0, name.size() - 1).c_str());
    LOG_DBG("DIR", "Enter %s", path.c_str());
    index = 0;
    load();
    requestUpdate();
    return;
  }
  const std::string next = joinPath(path.c_str(), name.c_str());
  LOG_INF("DIR", "Open %s", next.c_str());

  // Release listing heap before allocating the target screen; reload on OOM.
  entries.clear();
  entries.shrink_to_fit();
  const bool ok =
      (mode == Mode::Firmware) ? pushNew<UpdateScreen>("update", next.c_str()) : screenManager.goToReader(next.c_str());
  if (!ok) {
    setNotice(uiText::tr().outOfMemory);
    load();
    requestUpdate();
    return;
  }
  notice = nullptr;
}

void BrowserScreen::loop() {
  if (input.wasReleased(MappedInput::Button::Back)) {
    goUp();
    return;
  }
  if (ui::statusMinuteChanged(shownMinute)) {
    requestUpdate();
  }
  const int count = static_cast<int>(entries.size());
  if (ui::applyDelta(index, input.consumeNavigationDelta(), count)) {
    requestUpdate();
  } else if (count > 0 && input.wasReleased(MappedInput::Button::Confirm)) {
    activate();
  }
}

void BrowserScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  ui::drawStatusBar(gfx, shownMinute);

  const int pathY = ui::kHeaderY + gfx.lineHeight(FONT_UI_BOLD) + 6;
  gfx.drawText(FONT_UI_BOLD, 12, pathY, path.c_str());

  const int top = pathY + gfx.lineHeight(FONT_UI_BOLD) + 8;
  const int bottomPad = (mode == Mode::Firmware ? 56 : 24) + (notice ? 28 : 0);
  if (unreadable) {
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2, t.couldNotOpenFile);
  } else if (entries.empty()) {
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2, mode == Mode::Firmware ? t.noBinFiles : t.noBooks);
  } else {
    ui::drawWindowedList(gfx, top, bottomPad, static_cast<int>(entries.size()), index, window,
                         [&](const int i) { return entries[static_cast<size_t>(i)].c_str(); });
  }
  if (notice) {
    drawNotice(mode == Mode::Firmware ? gfx.height() - 68 : -1);
  } else if (mode == Mode::Firmware) {
    gfx.drawCenteredText(FONT_UI, gfx.height() - 36, t.backToCancel);
  }
  presentUi();
}
