#include "app/BookProgress.h"

#include <HalStorage.h>
#include <Logging.h>

#include <cstdio>
#include <cstring>

#include "app/Settings.h"

namespace BookProgress {

namespace {
void formatSidecarPath(char* out, const size_t outSize, const char* prefix, const uint32_t h) {
  snprintf(out, outSize, "%s/%s_%08lx.bin", Settings::kDir, prefix, static_cast<unsigned long>(h));
}
}  // namespace

uint32_t key(const char* path) {
  uint32_t h = 2166136261u;
  if (!path) {
    return h;
  }
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p; ++p) {
    h ^= *p;
    h *= 16777619u;
  }
  return h;
}

uint32_t load(const char* bookPath) {
  char p[64];
  formatSidecarPath(p, sizeof(p), "p", key(bookPath));
  HalFile f;
  if (!Storage.openFileForRead("PRG", p, f)) {
    LOG_INF("RDR", "No progress file, start at 0");
    return 0;
  }
  uint32_t saved = 0;
  if (f.read(&saved, sizeof(saved)) == static_cast<int>(sizeof(saved))) {
    LOG_INF("RDR", "Progress %s -> page %lu", p, static_cast<unsigned long>(saved));
    return saved;
  }
  LOG_ERR("RDR", "Progress file %s unreadable", p);
  return 0;
}

void save(const char* bookPath, const uint32_t page) {
  char p[64];
  formatSidecarPath(p, sizeof(p), "p", key(bookPath));
  // Overwrite in place without O_TRUNC so FAT does not free/reallocate a cluster
  // on every page turn; create the sidecar directory only if open fails.
  HalFile f = Storage.open(p, O_RDWR | O_CREAT);
  if (!f) {
    Storage.ensureDirectoryExists(Settings::kDir);
    f = Storage.open(p, O_RDWR | O_CREAT);
  }
  if (!f) {
    LOG_ERR("PRG", "Could not write %s", p);
    return;
  }
  const size_t n = f.write(&page, sizeof(page));
  if (n != sizeof(page)) {
    LOG_ERR("PRG", "Short progress write (%u of %u)", static_cast<unsigned>(n), static_cast<unsigned>(sizeof(page)));
  }
}

void removeFor(const char* bookPath) {
  if (!bookPath || bookPath[0] == '\0') {
    return;
  }
  const uint32_t h = key(bookPath);
  char p[64];
  for (const char* prefix : {"a", "t", "c", "p"}) {
    formatSidecarPath(p, sizeof(p), prefix, h);
    if (Storage.exists(p)) {
      if (Storage.remove(p)) {
        LOG_INF("CACHE", "Removed %s", p);
      } else {
        LOG_ERR("CACHE", "Failed to remove %s", p);
      }
    }
  }
  if (settings.lastBookPath[0] && strcmp(settings.lastBookPath, bookPath) == 0) {
    settings.lastBookPath[0] = '\0';
    settings.save();
  }
}

}  // namespace BookProgress
