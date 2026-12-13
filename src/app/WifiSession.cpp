#include "app/WifiSession.h"

#include <Gfx.h>
#include <HalTime.h>
#include <Logging.h>
#include <Xtc.h>
#include <esp_system.h>

#include "app/SdLog.h"
#include "network/WifiManager.h"
#include "ui/UiText.h"
#include "ui/fontIds.h"

void WifiSession::begin() { XtcBook::releaseScratchBuffers(); }

[[noreturn]] void WifiSession::end(Gfx& gfx) {
  wifiManager.disconnect();
  LOG_INF("WIFI", "Restarting to restore reader heap");
  sdlog::flush();
  // E-ink holds this frame across esp_restart() until Home paints.
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI, gfx.height() / 2, uiText::tr().loading);
  gfx.present(HalDisplay::HALF_REFRESH);
  delay(50);
  esp_restart();
  for (;;) {
  }
}
