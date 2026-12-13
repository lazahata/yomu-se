#include "network/ClockSync.h"

#include <HalClock.h>
#include <HalTime.h>
#include <Logging.h>
#include <esp_sntp.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/Settings.h"
#include "network/WifiManager.h"

namespace {
bool secondsToBiased(const int seconds, uint8_t& out) {
  const int quarters = seconds >= 0 ? (seconds + 450) / 900 : (seconds - 450) / 900;
  const int biased = quarters + Settings::kUtcOffsetBias;
  if (biased < 0 || biased > Settings::kUtcOffsetMax) {
    return false;
  }
  out = static_cast<uint8_t>(biased);
  return true;
}

const char* findJsonValue(const char* body, const char* key) {
  const char* p = strstr(body, key);
  if (!p) {
    return nullptr;
  }
  p = strchr(p + strlen(key), ':');
  if (!p) {
    return nullptr;
  }
  ++p;
  while (*p == ' ' || *p == '\t') {
    ++p;
  }
  return p;
}

bool parseOffsetJson(const char* body, uint8_t& out) {
  if (!body) {
    return false;
  }
  if (const char* p = findJsonValue(body, "\"offset\"")) {
    char* end = nullptr;
    const long secs = strtol(p, &end, 10);
    if (end != p && (*end == ',' || *end == '}' || *end == ' ' || *end == '\t' || *end == '\r' || *end == '\n' ||
                     *end == '\0')) {
      return secondsToBiased(static_cast<int>(secs), out);
    }
  }
  const char* p = findJsonValue(body, "\"utc_offset\"");
  if (!p || *p != '"') {
    return false;
  }
  ++p;
  const char* closeQuote = strchr(p, '"');
  if (!closeQuote) {
    return false;
  }
  int sign = 1;
  if (*p == '+') {
    ++p;
  } else if (*p == '-') {
    sign = -1;
    ++p;
  }
  if (p >= closeQuote || *p < '0' || *p > '9') {
    return false;
  }
  char* end = nullptr;
  const long hours = strtol(p, &end, 10);
  if (end == p || end > closeQuote) {
    return false;
  }
  long mins = 0;
  if (end < closeQuote && *end == ':') {
    const char* minStart = end + 1;
    char* minEnd = nullptr;
    mins = strtol(minStart, &minEnd, 10);
    if (minEnd == minStart || minEnd > closeQuote) {
      return false;
    }
  }
  return secondsToBiased(sign * static_cast<int>(hours * 3600 + mins * 60), out);
}

struct HttpEndpoint {
  const char* host;
  const char* path;
};

// Plain HTTP on port 80; HTTPS is not linked.
bool httpGetBody(const HttpEndpoint& ep, char* buf, const size_t bufSize) {
  if (bufSize < 2) {
    return false;
  }

  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  if (getaddrinfo(ep.host, "80", &hints, &res) != 0 || !res) {
    LOG_ERR("CLK", "DNS %s failed", ep.host);
    return false;
  }

  const int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd < 0) {
    freeaddrinfo(res);
    return false;
  }

  const timeval tv{3, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
    freeaddrinfo(res);
    close(fd);
    LOG_ERR("CLK", "Connect %s:80 failed", ep.host);
    return false;
  }
  freeaddrinfo(res);

  char req[192];
  const int reqLen =
      snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", ep.path, ep.host);
  if (reqLen <= 0 || static_cast<size_t>(reqLen) >= sizeof(req) || send(fd, req, reqLen, 0) != reqLen) {
    close(fd);
    return false;
  }

  char line[160];
  size_t lineLen = 0;
  bool lineOverflow = false;
  int status = -1;
  bool inHeader = true;
  size_t bodyLen = 0;
  buf[0] = '\0';

  const unsigned long startMs = millis();
  uint8_t chunk[128];
  while ((millis() - startMs) < 4000) {
    const int n = recv(fd, chunk, sizeof(chunk), 0);
    if (n <= 0) {
      break;
    }
    for (int i = 0; i < n; ++i) {
      const char c = static_cast<char>(chunk[i]);
      if (inHeader) {
        if (c == '\r') {
          continue;
        }
        if (c == '\n') {
          line[lineLen] = '\0';
          if (lineLen == 0 && !lineOverflow) {
            inHeader = false;
          } else if (status < 0 && !lineOverflow && strncmp(line, "HTTP/", 5) == 0) {
            const char* sp = strchr(line, ' ');
            status = sp ? atoi(sp + 1) : -1;
          }
          lineLen = 0;
          lineOverflow = false;
          continue;
        }
        if (lineLen + 1 < sizeof(line)) {
          line[lineLen++] = c;
        } else {
          lineOverflow = true;
        }
        continue;
      }
      if (bodyLen + 1 >= bufSize) {
        break;
      }
      buf[bodyLen++] = c;
      buf[bodyLen] = '\0';
    }
    if (!inHeader && bodyLen + 1 >= bufSize) {
      break;
    }
  }
  close(fd);
  if (status != 200 || bodyLen == 0) {
    LOG_ERR("CLK", "GET http://%s%s -> %d (%u bytes)", ep.host, ep.path, status, static_cast<unsigned>(bodyLen));
    return false;
  }
  return true;
}

bool fetchTimezoneOffset(uint8_t& out) {
  char body[512];
  constexpr HttpEndpoint kEndpoints[] = {
      {"ip-api.com", "/json/?fields=status,offset"},
      {"worldtimeapi.org", "/api/ip"},
  };
  for (const auto& ep : kEndpoints) {
    if (!httpGetBody(ep, body, sizeof(body))) {
      continue;
    }
    if (parseOffsetJson(body, out)) {
      LOG_INF("CLK", "Timezone offset q=%u from %s", out, ep.host);
      return true;
    }
  }
  LOG_ERR("CLK", "Timezone lookup failed");
  return false;
}

bool syncRtcFromNtp() {
  if (!halClock.isAvailable()) {
    return false;
  }
  if (!wifiManager.isConnected()) {
    LOG_ERR("CLK", "WiFi not connected, cannot sync NTP");
    return false;
  }

  LOG_INF("CLK", "Starting NTP sync...");
  esp_sntp_stop();
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  setenv("TZ", "UTC0", 1);
  tzset();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, "pool.ntp.org");
  esp_sntp_setservername(1, "time.nist.gov");
  esp_sntp_init();

  for (int i = 0; i < 50; ++i) {
    if (!wifiManager.isConnected()) {
      LOG_ERR("CLK", "WiFi dropped during NTP sync");
      esp_sntp_stop();
      return false;
    }
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      const time_t now = time(nullptr);
      struct tm timeinfo {};
      gmtime_r(&now, &timeinfo);

      HalClock::DateTime dt;
      dt.year = static_cast<uint16_t>(timeinfo.tm_year + 1900);
      dt.month = static_cast<uint8_t>(timeinfo.tm_mon + 1);
      dt.day = static_cast<uint8_t>(timeinfo.tm_mday);
      dt.hour = static_cast<uint8_t>(timeinfo.tm_hour);
      dt.minute = static_cast<uint8_t>(timeinfo.tm_min);
      dt.second = static_cast<uint8_t>(timeinfo.tm_sec);
      dt.weekday = static_cast<uint8_t>(timeinfo.tm_wday);

      const bool ok = halClock.setUtc(dt);
      esp_sntp_stop();
      if (ok) {
        LOG_INF("CLK", "RTC set to %04u-%02u-%02u %02u:%02u:%02u UTC", dt.year, dt.month, dt.day, dt.hour, dt.minute,
                dt.second);
      }
      return ok;
    }
    delay(100);
    feedLoopWDT();
  }

  LOG_ERR("CLK", "NTP sync timed out");
  esp_sntp_stop();
  return false;
}
}  // namespace

void ClockSync::onWifiConnected() {
  if (!wifiManager.isConnected()) {
    return;
  }

  bool dirty = false;
  const bool needTimezone = !settings.clockHasBeenSynced;
  if (halClock.isAvailable()) {
    bool ntpDue = true;
    HalClock::DateTime now{};
    if (halClock.nowUtc(now) && now.year >= 2020 && settings.ntpSyncYear >= 2020 && settings.ntpSyncMonth >= 1 &&
        settings.ntpSyncMonth <= 12) {
      const int last = static_cast<int>(settings.ntpSyncYear) * 12 + settings.ntpSyncMonth;
      const int cur = static_cast<int>(now.year) * 12 + now.month;
      ntpDue = cur != last;
    }
    if (ntpDue) {
      LOG_INF("CLK", "Monthly NTP sync");
      if (syncRtcFromNtp()) {
        HalClock::DateTime after{};
        if (halClock.nowUtc(after)) {
          settings.ntpSyncYear = after.year;
          settings.ntpSyncMonth = after.month;
        }
        dirty = true;
      }
    }
  }

  // Timezone HTTP is slow (~2s) and rarely changes. First connect looks it
  // up; later connects (or a manual set from the file-manager page) only
  // correct RTC drift via NTP. Only mark synced once timezone succeeds so a
  // failed offline first connect still retries next time.
  if (needTimezone) {
    uint8_t offsetQ = 0;
    if (fetchTimezoneOffset(offsetQ)) {
      settings.clockUtcOffsetQ = offsetQ;
      settings.clockHasBeenSynced = 1;
      dirty = true;
    }
  }
  if (dirty) {
    settings.save();
  }
}
