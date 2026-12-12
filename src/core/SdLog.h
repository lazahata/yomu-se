#pragma once

// INF and ERR go to /.yomu/log.txt. DBG stays on Serial. Call begin() only
// after Storage.begin() succeeds.
namespace sdlog {
void begin();
void flush();
void poll();
// When true, log lines stay buffered in RAM instead of opening /.yomu/log.txt
// mid-transfer and thrashing SdFat's single sector cache during active SD writes.
void setDeferred(bool deferred);
}  // namespace sdlog
