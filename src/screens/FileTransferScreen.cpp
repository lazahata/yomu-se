#include "screens/FileTransferScreen.h"

#include <Arduino.h>
#include <Gfx.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <WiFi.h>

#include <cstdio>

#include "core/SdLog.h"
#include "core/UiText.h"
#include "core/fontIds.h"
#include "network/ClockSync.h"
#include "network/WifiSession.h"

void FileTransferScreen::onEnter() {
  Screen::onEnter();
  // Keep the radio awake and allow the AP to come back without a reboot.
  // NTP (monthly) / timezone HTTP must finish before WebServer binds sockets.
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
#if FREEINK_DEVICE_X3
  // Dial back from 19.5 dBm max PA bursts on battery so the 3.3V rail and
  // shared SPI SD bus stay clean during sustained writes.
  WiFi.setTxPower(WIFI_POWER_15dBm);
#endif
  ClockSync::onWifiConnected();
  started = server.begin();
  if (!started) {
    LOG_ERR("XFER", "Failed to start file transfer server");
  }
  requestUpdate();
}

void FileTransferScreen::onExit() {
  server.stop();
  Screen::onExit();
  sdlog::flush();
  WifiSession::end(gfx);
}

void FileTransferScreen::loop() {
  // Keep reading even if Wi-Fi status flickers. Skipping a loop lets a stall
  // sit until the socket timeout, which is what drops in-progress transfers.
  if (started) {
    server.handleClient();
    const bool up = WiFi.status() == WL_CONNECTED;
    if (wifiWasUp && !up) {
      const unsigned long now = millis();
      if (!hasLoggedDrop || now - lastDropLogMs >= 5000) {
        lastDropLogMs = now;
        hasLoggedDrop = true;
        wifiDropLogged = true;
        LOG_ERR("XFER", "Wi-Fi dropped status=%d rssi=%d usb=%d heap=%u", static_cast<int>(WiFi.status()), WiFi.RSSI(),
                gpio.isUsbConnected() ? 1 : 0, static_cast<unsigned>(ESP.getFreeHeap()));
      }
    } else if (!wifiWasUp && up && wifiDropLogged) {
      wifiDropLogged = false;
      LOG_INF("XFER", "Wi-Fi back rssi=%d", WiFi.RSSI());
    }
    wifiWasUp = up;
  }
  if (input.wasReleased(MappedInput::Button::Back)) {
    finish();
  }
}

void FileTransferScreen::render() {
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, 24, uiText::fileTransfer);

  if (!started) {
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2, uiText::serverStartFailed);
  } else {
    char line[80];
    snprintf(line, sizeof(line), uiText::networkSsid, ssid.c_str());
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 - 60, line);
    if (!server.hostname().empty()) {
      snprintf(line, sizeof(line), "http://%s.local/", server.hostname().c_str());
      gfx.drawCenteredText(FONT_UI, gfx.height() / 2 - 20, line);
    }
    snprintf(line, sizeof(line), "http://%s/", WiFi.localIP().toString().c_str());
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 + 20, line);
    gfx.drawCenteredText(FONT_UI, gfx.height() / 2 + 60, uiText::browserHint);
  }

  gfx.drawCenteredText(FONT_UI, gfx.height() - 40, uiText::backToStop);
  presentUi();
}
