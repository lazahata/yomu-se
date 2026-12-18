#include "network/WifiManager.h"

#include <HalTime.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <lwip/ip4_addr.h>
#include <nvs_flash.h>

#include <cstdio>
#include <cstring>

WifiManager wifiManager;

namespace {

constexpr uint32_t kAutoReconnectBackoffMs = 1500;
esp_netif_t* s_staNetif = nullptr;

bool isFatalDisconnectReason(const uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
      return true;
    default:
      return false;
  }
}

}  // namespace

void WifiManager::onEvent(void* arg, const char* base, const int32_t id, void* data) {
  auto* self = static_cast<WifiManager*>(arg);
  if (!self) {
    return;
  }
  if (base == WIFI_EVENT) {
    if (id == WIFI_EVENT_SCAN_DONE) {
      const auto* ev = static_cast<const wifi_event_sta_scan_done_t*>(data);
      self->scanStatus = ev ? ev->status : 0;
      if (self->scanStatus != 0) {
        self->scanFailed = true;
      }
      self->scanRunning = false;
      self->scanDone = true;
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
      const auto* ev = static_cast<const wifi_event_sta_disconnected_t*>(data);
      const uint8_t reason = ev ? ev->reason : 0;
      self->connected = false;
      self->ipAddr = 0;
      self->lastDisconnectReason = reason;
      if (self->autoReconnect) {
        const uint32_t now = static_cast<uint32_t>(millis());
        if (now - self->lastReconnectMs >= kAutoReconnectBackoffMs) {
          self->lastReconnectMs = now;
          self->reconnectPending = false;
          (void)esp_wifi_connect();
        } else {
          self->reconnectPending = true;
        }
      } else if (self->connecting) {
        if (isFatalDisconnectReason(reason) || self->connectRetries >= 2) {
          self->connecting = false;
          self->connectFailed = true;
        } else {
          self->connectRetries = static_cast<uint8_t>(self->connectRetries + 1);
          (void)esp_wifi_connect();
        }
      }
    }
  } else if (base == IP_EVENT) {
    if (id == IP_EVENT_STA_GOT_IP) {
      const auto* ev = static_cast<const ip_event_got_ip_t*>(data);
      if (ev) {
        self->ipAddr = ev->ip_info.ip.addr;
      }
      self->connected = true;
      self->connecting = false;
      self->connectFailed = false;
      self->reconnectPending = false;
    } else if (id == IP_EVENT_STA_LOST_IP) {
      self->connected = false;
      self->ipAddr = 0;
    }
  }
}

bool WifiManager::ensureStarted() {
  if (!initialized) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      (void)nvs_flash_erase();
      err = nvs_flash_init();
    }
    if (err != ESP_OK) {
      LOG_ERR("WIFI", "nvs_flash_init failed (%d)", static_cast<int>(err));
      return false;
    }
    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      LOG_ERR("WIFI", "esp_netif_init failed (%d)", static_cast<int>(err));
      return false;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      LOG_ERR("WIFI", "event loop create failed (%d)", static_cast<int>(err));
      return false;
    }
    if (!s_staNetif) {
      s_staNetif = esp_netif_create_default_wifi_sta();
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
      LOG_ERR("WIFI", "esp_wifi_init failed (%d)", static_cast<int>(err));
      return false;
    }
    (void)esp_wifi_set_storage(WIFI_STORAGE_RAM);
    (void)esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiManager::onEvent, this);
    (void)esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiManager::onEvent, this);
    (void)esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &WifiManager::onEvent, this);
    initialized = true;
  }

  if (!started) {
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
      LOG_ERR("WIFI", "esp_wifi_set_mode failed (%d)", static_cast<int>(err));
      return false;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
      LOG_ERR("WIFI", "esp_wifi_start failed (%d)", static_cast<int>(err));
      return false;
    }
    started = true;
  }
  return true;
}

void WifiManager::startScan() {
  if (!ensureStarted()) {
    scanRunning = false;
    scanDone = true;
    scanFailed = true;
    return;
  }
  LOG_INF("WIFI", "Scan starting");
  scanDone = false;
  scanFailed = false;
  scanStatus = 0;
  scanRunning = true;
  wifi_scan_config_t cfg{};
  cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  cfg.scan_time.active.min = 100;
  cfg.scan_time.active.max = 300;
  const esp_err_t err = esp_wifi_scan_start(&cfg, false);
  if (err != ESP_OK) {
    LOG_ERR("WIFI", "esp_wifi_scan_start failed (%d)", static_cast<int>(err));
    scanRunning = false;
    scanDone = true;
    scanFailed = true;
  }
}

bool WifiManager::scanComplete(std::vector<Network>& out) {
  if (scanRunning || !scanDone) {
    return false;
  }
  scanDone = false;
  if (scanFailed) {
    scanFailed = false;
    LOG_ERR("WIFI", "Scan failed (status=%lu)", static_cast<unsigned long>(scanStatus));
    out.clear();
    return true;
  }

  uint16_t count = 0;
  const esp_err_t numErr = esp_wifi_scan_get_ap_num(&count);
  if (numErr != ESP_OK) {
    LOG_ERR("WIFI", "Scan get num failed (%d)", static_cast<int>(numErr));
    out.clear();
    return true;
  }

  out.clear();
  constexpr uint16_t kMaxNetworks = 64;
  uint16_t capped = count > kMaxNetworks ? kMaxNetworks : count;
  if (capped > 0) {
    auto records = makeUniqueNoThrow<wifi_ap_record_t[]>(capped);
    if (!records) {
      (void)esp_wifi_clear_ap_list();
      LOG_ERR("WIFI", "OOM: scan records");
      return true;
    }
    const esp_err_t recErr = esp_wifi_scan_get_ap_records(&capped, records.get());
    if (recErr != ESP_OK) {
      (void)esp_wifi_clear_ap_list();
      LOG_ERR("WIFI", "Scan get records failed (%d)", static_cast<int>(recErr));
      return true;
    }
    out.reserve(capped);
    for (uint16_t i = 0; i < capped; ++i) {
      Network net;
      const char* rawSsid = reinterpret_cast<const char*>(records[i].ssid);
      net.ssid.assign(rawSsid, strnlen(rawSsid, sizeof(records[i].ssid)));
      net.rssi = records[i].rssi;
      net.encrypted = records[i].authmode != WIFI_AUTH_OPEN;
      // Skip duplicate SSIDs (multiple APs on the same network), keeping the strongest.
      bool merged = false;
      for (auto& existing : out) {
        if (existing.ssid == net.ssid) {
          if (net.rssi > existing.rssi) {
            existing.rssi = net.rssi;
            existing.encrypted = net.encrypted;
          }
          merged = true;
          break;
        }
      }
      if (!merged && !net.ssid.empty()) {
        out.push_back(std::move(net));
      }
    }
  }
  LOG_INF("WIFI", "Scan complete: %u network(s)", static_cast<unsigned>(out.size()));
  return true;
}

void WifiManager::connect(const char* ssid, const char* password, const unsigned long timeoutMs) {
  if (!ssid || ssid[0] == '\0') {
    LOG_ERR("WIFI", "Refusing connect with empty SSID");
    connectFailed = true;
    return;
  }
  if (!ensureStarted()) {
    connectFailed = true;
    return;
  }
  autoReconnect = false;
  reconnectPending = false;
  connecting = false;
  connected = false;
  connectFailed = false;
  connectRetries = 0;
  lastDisconnectReason = 0;
  ipAddr = 0;
  currentSsid = ssid;

  LOG_INF("WIFI", "Connecting to '%s'", ssid);
  // Abort any prior connect attempt before updating config.
  (void)esp_wifi_disconnect();

  wifi_config_t cfg{};
  const size_t ssidLen = strnlen(ssid, sizeof(cfg.sta.ssid));
  memcpy(cfg.sta.ssid, ssid, ssidLen);
  const bool hasPass = password && password[0] != '\0';
  if (hasPass) {
    const size_t passLen = strnlen(password, sizeof(cfg.sta.password));
    memcpy(cfg.sta.password, password, passLen);
    cfg.sta.threshold.authmode = WIFI_AUTH_WEP;
  } else {
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
  }
  cfg.sta.pmf_cfg.capable = true;
  cfg.sta.pmf_cfg.required = false;

  if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK) {
    LOG_ERR("WIFI", "esp_wifi_set_config failed");
    connectFailed = true;
    return;
  }
  connecting = true;
  connectStartMs = millis();
  connectTimeoutMs = timeoutMs == 0 ? kConnectTimeoutMs : timeoutMs;
  if (esp_wifi_connect() != ESP_OK) {
    connecting = false;
    connectFailed = true;
    LOG_ERR("WIFI", "esp_wifi_connect failed");
  }
}

void WifiManager::abortConnect() {
  autoReconnect = false;
  reconnectPending = false;
  connecting = false;
  if (started) {
    (void)esp_wifi_disconnect();
  }
}

WifiManager::ConnectState WifiManager::pollConnect() {
  if (connected) {
    // Disable STA modem-sleep: its periodic radio naps add real latency to
    // every received packet and hurt sustained transfer throughput.
    (void)esp_wifi_set_ps(WIFI_PS_NONE);
    LOG_INF("WIFI", "Connected, ip=%s", localIp().c_str());
    return ConnectState::Connected;
  }
  if (connectFailed) {
    LOG_ERR("WIFI", "Connect failed (reason=%u)", static_cast<unsigned>(lastDisconnectReason));
    if (started) {
      (void)esp_wifi_disconnect();
    }
    return ConnectState::Failed;
  }
  if (millis() - connectStartMs > connectTimeoutMs) {
    LOG_ERR("WIFI", "Connect timed out (reason=%u)", static_cast<unsigned>(lastDisconnectReason));
    connecting = false;
    if (started) {
      (void)esp_wifi_disconnect();
    }
    return ConnectState::Failed;
  }
  return ConnectState::Connecting;
}

void WifiManager::prepareForTransfer() {
  if (!started) {
    return;
  }
  (void)esp_wifi_set_ps(WIFI_PS_NONE);
  autoReconnect = true;
  reconnectPending = false;
  // Dial back from 19.5 dBm max PA bursts on battery so the 3.3V rail and
  // shared SPI SD bus stay clean during sustained writes (60 = 15 dBm in 0.25 dBm steps).
  (void)esp_wifi_set_max_tx_power(60);
}

void WifiManager::pollReconnect() {
  if (!started || !autoReconnect || connected || !reconnectPending) {
    return;
  }
  const uint32_t now = static_cast<uint32_t>(millis());
  if (now - lastReconnectMs >= kAutoReconnectBackoffMs) {
    reconnectPending = false;
    lastReconnectMs = now;
    (void)esp_wifi_connect();
  }
}

bool WifiManager::isActive() const { return started; }

bool WifiManager::isConnected() const { return connected; }

int WifiManager::statusCode() const {
  if (connected) {
    return 3;  // connected
  }
  if (connecting) {
    return 0;  // connecting
  }
  return 6;  // disconnected
}

int WifiManager::rssi() const {
  if (!connected) {
    return 0;
  }
  wifi_ap_record_t ap{};
  if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
    return 0;
  }
  return ap.rssi;
}

std::string WifiManager::localIp() const {
  const uint32_t addr = ipAddr;
  if (addr == 0) {
    return "0.0.0.0";
  }
  ip4_addr_t ip{addr};
  char buf[16];
  ip4addr_ntoa_r(&ip, buf, sizeof(buf));
  return buf;
}

std::string WifiManager::connectedSsid() const { return connected ? currentSsid : std::string(); }

void WifiManager::disconnect() {
  autoReconnect = false;
  reconnectPending = false;
  connecting = false;
  connected = false;
  scanRunning = false;
  scanDone = false;
  scanFailed = false;
  ipAddr = 0;
  if (started) {
    (void)esp_wifi_disconnect();
    (void)esp_wifi_stop();
    (void)esp_wifi_set_mode(WIFI_MODE_NULL);
    started = false;
  }
}

void WifiManager::shutdown() {
  disconnect();
  if (initialized) {
    (void)esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiManager::onEvent);
    (void)esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiManager::onEvent);
    (void)esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_LOST_IP, &WifiManager::onEvent);
    (void)esp_wifi_deinit();
    initialized = false;
  }
}
