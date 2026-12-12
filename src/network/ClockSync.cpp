#include "network/ClockSync.h"

#include <HalClock.h>
#include <Logging.h>
#include <WiFi.h>
#include <WiFiClient.h>

#include <cstdlib>
#include <cstring>

#include "core/Settings.h"

namespace {
bool secondsToBiased(const int seconds, uint8_t& out) {
  const int quarters = seconds >= 0 ? (seconds + 450) / 900 : (seconds - 450) / 900;
  const int biased = quarters + 48;
  if (biased < 0 || biased > 104) {
    return false;
  }
  out = static_cast<uint8_t>(biased);
  return true;
}

bool parseOffsetJson(const char* body, uint8_t& out) {
  if (!body) {
    return false;
  }
  const char* p = strstr(body, "\"offset\"");
  if (p) {
    p = strchr(p + 8, ':');
    if (p) {
      ++p;
      while (*p == ' ' || *p == '\t') {
        ++p;
      }
      char* end = nullptr;
      const long secs = strtol(p, &end, 10);
      if (end != p && (*end == ',' || *end == '}' || *end == ' ' || *end == '\t' || *end == '\r' || *end == '\n' ||
                       *end == '\0')) {
        return secondsToBiased(static_cast<int>(secs), out);
      }
    }
  }
  p = strstr(body, "\"utc_offset\"");
  if (!p) {
    return false;
  }
  p = strchr(p + 12, ':');
  if (!p) {
    return false;
  }
  ++p;
  while (*p == ' ' || *p == '\t') {
    ++p;
  }
  if (*p != '"') {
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

// http://host[:port]/path  — plain TCP. HTTPS is not linked.
bool parseHttpUrl(const char* url, char* host, const size_t hostSize, uint16_t& port, const char*& path) {
  constexpr char kScheme[] = "http://";
  if (!url || strncmp(url, kScheme, sizeof(kScheme) - 1) != 0) {
    return false;
  }
  const char* start = url + (sizeof(kScheme) - 1);
  const char* slash = strchr(start, '/');
  const char* hostEnd = slash ? slash : start + strlen(start);
  const char* colon = nullptr;
  for (const char* c = start; c < hostEnd; ++c) {
    if (*c == ':') {
      colon = c;
    }
  }
  const size_t hostLen = static_cast<size_t>((colon ? colon : hostEnd) - start);
  if (hostLen == 0 || hostLen >= hostSize) {
    return false;
  }
  memcpy(host, start, hostLen);
  host[hostLen] = '\0';
  port = 80;
  if (colon) {
    const int parsed = atoi(colon + 1);
    if (parsed <= 0 || parsed > 65535) {
      return false;
    }
    port = static_cast<uint16_t>(parsed);
  }
  path = slash ? slash : "/";
  return true;
}

bool httpGetBody(const char* url, char* buf, const size_t bufSize) {
  if (bufSize < 2) {
    return false;
  }
  char host[96];
  uint16_t port = 80;
  const char* path = "/";
  if (!parseHttpUrl(url, host, sizeof(host), port, path)) {
    LOG_ERR("CLK", "Bad URL %s", url ? url : "");
    return false;
  }

  WiFiClient client;
  if (!client.connect(host, port, 3000)) {
    LOG_ERR("CLK", "Connect %s:%u failed", host, port);
    return false;
  }
  client.print("GET ");
  client.print(path);
  client.print(" HTTP/1.0\r\nHost: ");
  client.print(host);
  client.print("\r\nConnection: close\r\n\r\n");

  char line[160];
  size_t lineLen = 0;
  bool lineOverflow = false;
  int status = -1;
  bool inHeader = true;
  size_t bodyLen = 0;
  buf[0] = '\0';
  const unsigned long startMs = millis();
  while ((client.connected() || client.available()) && (millis() - startMs) < 4000) {
    if (!client.available()) {
      delay(10);
      continue;
    }
    const int c = client.read();
    if (c < 0) {
      break;
    }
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
        line[lineLen++] = static_cast<char>(c);
      } else {
        lineOverflow = true;
      }
      continue;
    }
    if (bodyLen + 1 >= bufSize) {
      break;
    }
    buf[bodyLen++] = static_cast<char>(c);
    buf[bodyLen] = '\0';
  }
  client.stop();
  if (status != 200 || bodyLen == 0) {
    LOG_ERR("CLK", "GET %s -> %d (%u bytes)", url, status, static_cast<unsigned>(bodyLen));
    return false;
  }
  return true;
}

bool fetchTimezoneOffset(uint8_t& out) {
  char body[512];
  constexpr const char* kUrls[] = {"http://ip-api.com/json/?fields=status,offset", "http://worldtimeapi.org/api/ip"};
  for (const char* url : kUrls) {
    if (!httpGetBody(url, body, sizeof(body))) {
      continue;
    }
    if (parseOffsetJson(body, out)) {
      LOG_INF("CLK", "Timezone offset q=%u from %s", out, url);
      return true;
    }
  }
  LOG_ERR("CLK", "Timezone lookup failed");
  return false;
}
}  // namespace

void ClockSync::onWifiConnected() {
  if (WiFi.status() != WL_CONNECTED) {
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
      if (halClock.syncFromNTP()) {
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
