#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Thin wrapper over ESP-IDF esp_wifi for STA-only join. No AP/hotspot mode.
class WifiManager {
 public:
  struct Network {
    std::string ssid;
    int32_t rssi;
    bool encrypted;
  };

  enum class ConnectState { Connecting, Connected, Failed };

  static constexpr unsigned long kConnectTimeoutMs = 15000;
  static constexpr unsigned long kAutoConnectTimeoutMs = 8000;

  // Starts an async scan. Call scanComplete() to poll for results.
  void startScan();
  // Returns true once the scan has finished (success or failure) and fills `out`.
  // `out` is left unchanged while the scan is still running.
  bool scanComplete(std::vector<Network>& out);

  void connect(const char* ssid, const char* password, unsigned long timeoutMs = kConnectTimeoutMs);
  // Stop an in-progress attempt without powering the radio off.
  void abortConnect();
  // Advances connection state; call every loop() while Connecting.
  ConnectState pollConnect();
  // Configures radio for sustained HTTP transfers (no modem-sleep, reconnect
  // enabled, 15 dBm TX power to keep the shared SD rail clean).
  void prepareForTransfer();
  // Drives rate-limited auto-reconnect attempts after transient disconnects.
  void pollReconnect();
  bool isActive() const;
  bool isConnected() const;
  int statusCode() const;
  int rssi() const;
  std::string localIp() const;
  std::string connectedSsid() const;
  void disconnect();
  // Stops and deinits the Wi-Fi driver to reclaim heap before deep sleep.
  void shutdown();

 private:
  bool ensureStarted();
  static void onEvent(void* arg, const char* base, int32_t id, void* data);

  unsigned long connectStartMs = 0;
  unsigned long connectTimeoutMs = kConnectTimeoutMs;
  bool started = false;
  bool initialized = false;
  volatile bool scanRunning = false;
  volatile bool scanDone = false;
  volatile bool scanFailed = false;
  volatile uint32_t scanStatus = 0;
  volatile bool connecting = false;
  volatile bool connected = false;
  volatile bool connectFailed = false;
  volatile bool autoReconnect = false;
  volatile bool reconnectPending = false;
  volatile uint32_t lastReconnectMs = 0;
  volatile uint8_t connectRetries = 0;
  volatile uint8_t lastDisconnectReason = 0;
  volatile uint32_t ipAddr = 0;
  std::string currentSsid;
};

extern WifiManager wifiManager;
