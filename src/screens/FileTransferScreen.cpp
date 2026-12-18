#include "screens/FileTransferScreen.h"

#include <Gfx.h>
#include <HalTime.h>
#include <Logging.h>

#include <cstdio>

#include "app/WifiSession.h"
#include "network/TransferUtils.h"
#include "network/WifiManager.h"
#include "ui/UiText.h"
#include "ui/fontIds.h"

void FileTransferScreen::onEnter() {
  Screen::onEnter();
  wifiManager.prepareForTransfer();
  displayedIp = wifiManager.localIp();
  started = server.begin();
  if (!started) {
    LOG_ERR("XFER", "Failed to start file transfer server");
  }
  requestUpdate();
}

void FileTransferScreen::onExit() {
  server.stop();
  started = false;
  Screen::onExit();
  WifiSession::end(gfx);
}

void FileTransferScreen::onBeforeSleep() {
  if (started) {
    server.stop();
    started = false;
  }
}

void FileTransferScreen::loop() {
  if (started) {
    wifiManager.pollReconnect();
    server.handleClient();
    const bool up = wifiManager.isConnected();
    if (wifiWasUp && !up) {
      const unsigned long now = millis();
      if (!hasLoggedDrop || now - lastDropLogMs >= 5000) {
        lastDropLogMs = now;
        hasLoggedDrop = true;
        wifiDropLogged = true;
        const xfer::RadioSnap radio = xfer::radioSnap();
        LOG_ERR("XFER", "Wi-Fi dropped status=%d rssi=%d usb=%d heap=%u", radio.status, radio.rssi, radio.usb,
                radio.heap);
      }
    } else if (!wifiWasUp && up) {
      if (wifiDropLogged) {
        wifiDropLogged = false;
        LOG_INF("XFER", "Wi-Fi back rssi=%d", wifiManager.rssi());
      }
      const std::string ip = wifiManager.localIp();
      if (ip != displayedIp) {
        displayedIp = ip;
        requestUpdate();
      }
    }
    wifiWasUp = up;
  }
  if (input.wasReleased(MappedInput::Button::Back)) {
    finish();
  }
}

void FileTransferScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, 24, t.fileTransfer);

  if (!started) {
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2, t.serverStartFailed);
  } else {
    char line[80];
    snprintf(line, sizeof(line), t.networkSsid, ssid.c_str());
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 - 60, line);
    if (!server.hostname().empty()) {
      snprintf(line, sizeof(line), "http://%s.local/", server.hostname().c_str());
      gfx.drawCenteredText(FONT_UI, gfx.height() / 2 - 20, line);
    }
    snprintf(line, sizeof(line), "http://%s/", wifiManager.localIp().c_str());
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 + 20, line);
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 + 60, t.browserHint);
  }

  gfx.drawCenteredText(FONT_UI, gfx.height() - 40, t.backToStop);
  presentUi();
}
