#include "ui/UiWidgets.h"

#include <HalClock.h>
#include <HalPowerManager.h>

#include <cstdio>

#include "app/Settings.h"

namespace ui {

void drawMenuRow(Gfx& gfx, const int y, const int rowH, const char* label, const bool selected) {
  if (selected) {
    gfx.fillRect(24, y - 4, gfx.width() - 48, rowH, true);
    gfx.drawText(FONT_UI, 40, y, label, false);
  } else {
    gfx.drawText(FONT_UI, 40, y, label, true);
  }
}

void drawMenu(Gfx& gfx, const int startY, const char* const* labels, const int count, const int selected) {
  const int rowH = gfx.lineHeight(FONT_UI) + 10;
  for (int i = 0; i < count; ++i) {
    drawMenuRow(gfx, startY + i * rowH, rowH, labels[i], i == selected);
  }
}

void drawRow(Gfx& gfx, const int y, const int rowH, const char* label, const bool selected) {
  if (selected) {
    gfx.fillRect(8, y - 2, gfx.width() - 16, rowH, true);
  }
  gfx.drawText(FONT_UI, 16, y, label, !selected);
}

void drawCenteredLines(Gfx& gfx, const char* const* lines, const int count, const bool boldFirst, const int spacing) {
  int validCount = 0;
  const char* valid[4]{};
  for (int i = 0; i < count && validCount < 4; ++i) {
    if (lines[i] && lines[i][0] != '\0') {
      valid[validCount++] = lines[i];
    }
  }
  if (validCount == 0) {
    return;
  }
  const int mid = gfx.height() / 2;
  const int startY = mid - ((validCount - 1) * spacing) / 2;
  for (int i = 0; i < validCount; ++i) {
    const int font = (i == 0 && boldFirst) ? FONT_UI_BOLD : FONT_UI;
    gfx.drawCenteredText(font, startY + i * spacing, valid[i]);
  }
}

bool statusMinuteChanged(const uint8_t shownMinute) {
  uint8_t hour = 0;
  uint8_t minute = 0;
  return halClock.getLocalTime(hour, minute, settings.clockUtcOffsetQ) && minute != shownMinute;
}

void drawStatusBar(Gfx& gfx, uint8_t& shownMinute) {
  uint8_t hour = 0;
  uint8_t minute = 0;
  if (halClock.getLocalTime(hour, minute, settings.clockUtcOffsetQ)) {
    char clock[8];
    snprintf(clock, sizeof(clock), "%02u:%02u", hour, minute);
    gfx.drawCenteredText(FONT_UI_BOLD, kHeaderY, clock);
    shownMinute = minute;
  }

  char bat[8];
  snprintf(bat, sizeof(bat), "%u%%", static_cast<unsigned>(powerManager.getBatteryPercentage()));
  gfx.drawText(FONT_UI, gfx.width() - gfx.textWidth(FONT_UI, bat) - 12, kHeaderY, bat);
}

}  // namespace ui
