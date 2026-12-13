#include "screens/WifiListScreen.h"

#include <Gfx.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>

#include "app/WifiSession.h"
#include "network/WifiCredentialStore.h"
#include "screens/FileTransferScreen.h"
#include "screens/KeyboardScreen.h"
#include "ui/UiText.h"
#include "ui/UiWidgets.h"
#include "ui/fontIds.h"

void WifiListScreen::onEnter() {
  Screen::onEnter();
  WifiSession::begin();
  wifiCredentials.load();
  state = State::Scanning;
  networks.clear();
  index = 0;
  window = 0;
  pendingSsid.clear();
  enteredPassword.clear();
  usedSavedPassword = false;
  autoConnecting = false;
  skipAutoJoin = false;
  wifiManager.startScan();
  requestUpdate();
}

void WifiListScreen::onExit() {
  Screen::onExit();
  WifiSession::end(gfx);
}

bool WifiListScreen::promptPassword() {
  return pushNew<KeyboardScreen>(
      "keyboard", uiText::tr().wifiPassword, WifiCredentialStore::kPasswordLen - 1,
      [this](const std::string& password) { onPasswordEntered(password); }, [this]() { showNetworkList(); });
}

void WifiListScreen::showNetworkList() {
  autoConnecting = false;
  usedSavedPassword = false;
  if (state != State::NetworkList) {
    requestCleanRefresh();
  }
  state = State::NetworkList;
  requestUpdate();
}

void WifiListScreen::selectNetwork(const bool fromAutoJoin) {
  if (networks.empty()) {
    return;
  }
  const auto& net = networks[static_cast<size_t>(index)];
  pendingSsid = net.ssid;
  enteredPassword.clear();
  usedSavedPassword = false;
  autoConnecting = fromAutoJoin;

  if (!net.encrypted) {
    startConnecting(nullptr);
    return;
  }

  if (const auto* cred = wifiCredentials.find(net.ssid.c_str())) {
    enteredPassword = cred->password;
    usedSavedPassword = true;
    startConnecting(cred->password);
    return;
  }

  promptPassword();
}

bool WifiListScreen::tryAutoJoin() {
  if (skipAutoJoin || networks.empty()) {
    return false;
  }

  int best = -1;
  const char* last = wifiCredentials.lastConnected();
  if (last[0] != '\0' && wifiCredentials.find(last)) {
    for (size_t i = 0; i < networks.size(); ++i) {
      if (networks[i].ssid == last) {
        best = static_cast<int>(i);
        break;
      }
    }
  }
  if (best < 0) {
    int32_t bestRssi = 0;
    for (size_t i = 0; i < networks.size(); ++i) {
      if (!wifiCredentials.find(networks[i].ssid.c_str())) {
        continue;
      }
      if (best < 0 || networks[i].rssi > bestRssi) {
        best = static_cast<int>(i);
        bestRssi = networks[i].rssi;
      }
    }
  }
  if (best < 0) {
    return false;
  }

  index = best;
  LOG_INF("WIFI", "Auto-joining '%s'", networks[static_cast<size_t>(best)].ssid.c_str());
  selectNetwork(true);
  return true;
}

void WifiListScreen::startConnecting(const char* password) {
  const unsigned long timeout =
      autoConnecting ? WifiManager::kAutoConnectTimeoutMs : WifiManager::kConnectTimeoutMs;
  wifiManager.connect(pendingSsid.c_str(), password, timeout);
  if (state != State::Connecting) {
    requestCleanRefresh();
  }
  state = State::Connecting;
  requestUpdate();
}

void WifiListScreen::onPasswordEntered(const std::string& password) {
  enteredPassword = password;
  usedSavedPassword = false;
  autoConnecting = false;
  startConnecting(password.c_str());
}

void WifiListScreen::onConnectFailed() {
  state = usedSavedPassword ? State::ClearPassword : State::Failed;
  autoConnecting = false;
  requestCleanRefresh();
  requestUpdate();
}

void WifiListScreen::goToFileTransfer() {
  if (!enteredPassword.empty()) {
    wifiCredentials.addOrUpdate(pendingSsid.c_str(), enteredPassword.c_str());
  }
  wifiCredentials.setLastConnected(pendingSsid.c_str());

  // Release scan results and password before allocating the HTTP server.
  std::vector<WifiManager::Network>().swap(networks);
  std::fill(enteredPassword.begin(), enteredPassword.end(), '\0');
  enteredPassword.clear();
  enteredPassword.shrink_to_fit();

  if (!pushNew<FileTransferScreen>("file transfer", pendingSsid)) {
    showNetworkList();
  }
}

void WifiListScreen::loop() {
  if (state == State::Scanning || state == State::NetworkList) {
    if (input.wasReleased(MappedInput::Button::Back)) {
      finish();
      return;
    }
  }

  switch (state) {
    case State::Scanning:
      if (input.wasReleased(MappedInput::Button::Confirm)) {
        skipAutoJoin = true;
      }
      if (wifiManager.scanComplete(networks)) {
        std::sort(networks.begin(), networks.end(), [](const WifiManager::Network& a, const WifiManager::Network& b) {
          const bool aSaved = wifiCredentials.find(a.ssid.c_str()) != nullptr;
          const bool bSaved = wifiCredentials.find(b.ssid.c_str()) != nullptr;
          if (aSaved != bSaved) {
            return aSaved;
          }
          return a.rssi > b.rssi;
        });
        index = 0;
        window = 0;
        if (tryAutoJoin()) {
          return;
        }
        showNetworkList();
      }
      return;
    case State::NetworkList: {
      const int count = static_cast<int>(networks.size());
      if (ui::applyDelta(index, input.consumeNavigationDelta(), count)) {
        requestUpdate();
      } else if (count > 0 && input.wasReleased(MappedInput::Button::Confirm)) {
        selectNetwork();
      }
      return;
    }
    case State::Connecting:
      if (input.wasReleased(MappedInput::Button::Back) ||
          (autoConnecting && input.wasReleased(MappedInput::Button::Confirm))) {
        wifiManager.abortConnect();
        skipAutoJoin = true;
        showNetworkList();
        return;
      }
      {
        const WifiManager::ConnectState result = wifiManager.pollConnect();
        if (result == WifiManager::ConnectState::Connected) {
          goToFileTransfer();
        } else if (result == WifiManager::ConnectState::Failed) {
          onConnectFailed();
        }
      }
      return;
    case State::Failed:
      if (input.wasReleased(MappedInput::Button::Confirm) || input.wasReleased(MappedInput::Button::Back)) {
        showNetworkList();
      }
      return;
    case State::ClearPassword:
      if (input.wasReleased(MappedInput::Button::Confirm)) {
        wifiCredentials.remove(pendingSsid.c_str());
        usedSavedPassword = false;
        enteredPassword.clear();
        LOG_INF("WIFI", "Cleared saved password for '%s'", pendingSsid.c_str());
        if (!promptPassword()) {
          showNetworkList();
        }
      } else if (input.wasReleased(MappedInput::Button::Back)) {
        showNetworkList();
      }
      return;
  }
}

void WifiListScreen::render() {
  const auto& t = uiText::tr();
  gfx.clear(false);
  gfx.drawCenteredText(FONT_UI_BOLD, 24, t.wifi);

  switch (state) {
    case State::Scanning: {
      const char* lines[] = {wifiCredentials.hasAny() ? t.lookingForSavedWifi : t.scanning,
                             wifiCredentials.hasAny() ? t.confirmToPickNetwork : nullptr};
      ui::drawCenteredLines(gfx, lines, 2, false, 36);
      break;
    }
    case State::NetworkList: {
      if (networks.empty()) {
        gfx.drawCenteredText(FONT_UI, gfx.height() / 2, t.noNetworks);
        break;
      }
      char label[80];
      ui::drawWindowedList(gfx, 64, notice ? 48 : 24, static_cast<int>(networks.size()), index, window,
                           [&](const int i) {
                             const auto& net = networks[static_cast<size_t>(i)];
                             const bool saved = wifiCredentials.find(net.ssid.c_str()) != nullptr;
                             const char* mark = saved ? t.savedMark : (net.encrypted ? t.lockedMark : "");
                             snprintf(label, sizeof(label), "%s%s", net.ssid.c_str(), mark);
                             return label;
                           });
      break;
    }
    case State::Connecting: {
      char msg[80];
      snprintf(msg, sizeof(msg), t.connectingTo, pendingSsid.c_str());
      const char* lines[] = {msg, autoConnecting ? t.confirmToPickNetwork : nullptr};
      ui::drawCenteredLines(gfx, lines, 2, false, 36);
      break;
    }
    case State::Failed: {
      const char* lines[] = {t.connectionFailed, t.confirmRetry};
      ui::drawCenteredLines(gfx, lines, 2, false, 40);
      break;
    }
    case State::ClearPassword: {
      const char* lines[] = {t.connectionFailed, pendingSsid.c_str(), t.confirmClearPassword, t.backToKeepPassword};
      ui::drawCenteredLines(gfx, lines, 4, true, 38);
      break;
    }
  }

  drawNotice();
  presentUi();
}
