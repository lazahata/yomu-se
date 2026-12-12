#include "network/WritePacer.h"

#include <BoardConfig.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "core/Settings.h"

namespace {
constexpr const char* kXferProfilePath = "/.yomu/xfer.txt";
constexpr const char* kXferProfileTmpPath = "/.yomu/xfer.txt.tmp";

// Promote after 8 MB with zero retries; clear a session ceiling after 64 MB clean.
constexpr uint64_t kPromoteBytes = 8ull * 1024 * 1024;
constexpr uint64_t kCeilingClearBytes = 64ull * 1024 * 1024;
constexpr uint16_t kRemountPaceMs = 250;

constexpr uint32_t kDefaultBootSpiHz = 10000000;
constexpr uint8_t kDefaultLevel = 2;
constexpr uint8_t kSafeCmd24Level = 2;

// Exact 80 MHz APB dividers: /20=4 MHz, /10=8 MHz, /8=10 MHz, /5=16 MHz, /4=20 MHz.
constexpr WritePacer::Profile kProfiles[] = {
    {4000000, 512, 2, false, 64u * 1024, 128u * 1024, 120},
    {8000000, 512, 0, false, 128u * 1024, 256u * 1024, 40},
    {10000000, 512, 0, false, 256u * 1024, 512u * 1024, 0},
    {10000000, 4096, 0, true, 256u * 1024, 1024u * 1024, 0},
    {16000000, 4096, 0, true, 512u * 1024, 1024u * 1024, 0},
    {20000000, 4096, 0, true, 512u * 1024, 1024u * 1024, 0},
};

constexpr uint8_t kLevelCount = static_cast<uint8_t>(sizeof(kProfiles) / sizeof(kProfiles[0]));

int8_t readStoredLevel() {
  char buf[128];
  if (Storage.readFileToBuffer(kXferProfilePath, buf, sizeof(buf)) == 0) {
    return -1;
  }
  const char* p = buf;
  while (*p) {
    char key[16];
    int lvl = -1;
    if (sscanf(p, "%15s %d", key, &lvl) == 2 && strcmp(key, "x3") == 0 && lvl >= 0 &&
        lvl < static_cast<int>(kLevelCount)) {
      return static_cast<int8_t>(lvl);
    }
    const char* nl = strchr(p, '\n');
    if (!nl) {
      break;
    }
    p = nl + 1;
  }
  return -1;
}
}  // namespace

void WritePacer::begin() {
  currentLevel = kDefaultLevel;
  ceilingLevel = kLevelCount;
  savedLevel = -1;
  recoveryPending = false;
  savePending = false;
  cleanBytesAtLevel = 0;
  cleanBytesSinceCeiling = 0;
  bootSpiHz = BoardConfig::ACTIVE.sd.spiHz != 0 ? BoardConfig::ACTIVE.sd.spiHz : kDefaultBootSpiHz;
  activeSpiHz = bootSpiHz;

  loadLearnedLevel();
  if (needsClockChange()) {
    applyBusAction();
  }
  const Profile& p = profile();
  LOG_INF("XFER", "Write pacer ready: level=%u/%u clk=%lu slice=%u saved=%d",
          static_cast<unsigned>(currentLevel + 1), static_cast<unsigned>(kLevelCount),
          static_cast<unsigned long>(p.spiHz), static_cast<unsigned>(p.sliceBytes), static_cast<int>(savedLevel));
}

void WritePacer::stop() {
  if (savePending && Storage.ready()) {
    saveLearnedLevel();
  }
  if (bootSpiHz != 0 && activeSpiHz != bootSpiHz) {
    if (Storage.remount(bootSpiHz, false)) {
      activeSpiHz = bootSpiHz;
      LOG_INF("XFER", "Restored SD SPI clock to %lu Hz", static_cast<unsigned long>(bootSpiHz));
    } else {
      LOG_ERR("XFER", "Failed to restore SD SPI clock to %lu Hz", static_cast<unsigned long>(bootSpiHz));
    }
  }
}

const WritePacer::Profile& WritePacer::profile() const { return kProfiles[currentLevel]; }

uint8_t WritePacer::levelCount() const { return kLevelCount; }

int WritePacer::maxWriteAttempts() const {
  // On SPI, a failed CMD25 write leaves SdFat without STOP_TRAN, so retrying
  // in place wastes 600 ms per attempt on a wedged card. Fail fast and recover.
  return profile().multiSector ? 1 : 6;
}

bool WritePacer::needsClockChange() const { return profile().spiHz != activeSpiHz; }

uint16_t WritePacer::responsePaceMs() const {
  const uint16_t base = profile().paceMs;
  if (needsClockChange()) {
    return std::max<uint16_t>(base, kRemountPaceMs);
  }
  return base;
}

void WritePacer::demote(const uint8_t targetLevel, const char* reason, const uint64_t atOffset) {
  const uint8_t prev = currentLevel;
  const uint8_t cap = prev > 0 ? prev : 1;
  if (cap < ceilingLevel) {
    ceilingLevel = cap;
  }
  currentLevel = targetLevel < prev ? targetLevel : prev;
  cleanBytesAtLevel = 0;
  cleanBytesSinceCeiling = 0;
  if (savedLevel < 0 || static_cast<int8_t>(currentLevel) < savedLevel) {
    savedLevel = static_cast<int8_t>(currentLevel);
    savePending = true;
  }
  LOG_INF("XFER", "Write level %u -> %u (%s at %llu, ceiling=%u)", static_cast<unsigned>(prev + 1),
          static_cast<unsigned>(currentLevel + 1), reason ? reason : "error",
          static_cast<unsigned long long>(atOffset), static_cast<unsigned>(ceilingLevel));
}

void WritePacer::onChunkAccepted(const uint64_t atOffset, const uint64_t bytes, const uint32_t sliceRetries) {
  if (sliceRetries > 0) {
    const uint8_t target = currentLevel > 0 ? static_cast<uint8_t>(currentLevel - 1) : 0;
    demote(target, "slice retry", atOffset);
    return;
  }

  cleanBytesAtLevel += bytes;
  if (ceilingLevel < kLevelCount) {
    cleanBytesSinceCeiling += bytes;
    if (cleanBytesSinceCeiling >= kCeilingClearBytes) {
      ceilingLevel = kLevelCount;
      cleanBytesSinceCeiling = 0;
      LOG_INF("XFER", "Write ceiling cleared after 64 MB clean");
    }
  }

  if (cleanBytesAtLevel >= kPromoteBytes) {
    if (savedLevel < static_cast<int8_t>(currentLevel)) {
      savedLevel = static_cast<int8_t>(currentLevel);
      savePending = true;
    }
    if (currentLevel + 1 < ceilingLevel) {
      const uint8_t prev = currentLevel;
      ++currentLevel;
      cleanBytesAtLevel = 0;
      LOG_INF("XFER", "Write level %u -> %u (promoted after 8 MB clean)", static_cast<unsigned>(prev + 1),
              static_cast<unsigned>(currentLevel + 1));
    } else {
      cleanBytesAtLevel = kPromoteBytes;
    }
  }
}

void WritePacer::onWriteFailed(const char* reason, const uint64_t atOffset) {
  uint8_t target = currentLevel > 0 ? static_cast<uint8_t>(currentLevel - 1) : 0;
  if (profile().multiSector) {
    // Drop straight to safe single-sector CMD24 and power-cycle the card in
    // case SdFat aborted CMD25 without STOP_TRAN.
    recoveryPending = true;
    target = std::min<uint8_t>(target, kSafeCmd24Level);
  }
  demote(target, reason, atOffset);
}

bool WritePacer::applyBusAction() {
  bool mounted = Storage.ready();

  if (recoveryPending) {
    recoveryPending = false;
    mounted = false;
    for (;;) {
      const uint32_t targetHz = profile().spiHz;
      if (Storage.remount(targetHz, true)) {
        activeSpiHz = targetHz;
        mounted = true;
        LOG_INF("XFER", "Card recovered at level %u/%u clk=%lu", static_cast<unsigned>(currentLevel + 1),
                static_cast<unsigned>(kLevelCount), static_cast<unsigned long>(targetHz));
        break;
      }
      if (currentLevel == 0) {
        LOG_ERR("XFER", "Card recovery failed at minimum level");
        break;
      }
      demote(static_cast<uint8_t>(currentLevel - 1), "remount failed", 0);
    }
  } else if (needsClockChange()) {
    const uint32_t prevHz = activeSpiHz;
    const uint32_t targetHz = profile().spiHz;
    if (Storage.remount(targetHz, false)) {
      activeSpiHz = targetHz;
      mounted = true;
      LOG_INF("XFER", "SD SPI clock %lu -> %lu Hz (level %u/%u)", static_cast<unsigned long>(prevHz),
              static_cast<unsigned long>(targetHz), static_cast<unsigned>(currentLevel + 1),
              static_cast<unsigned>(kLevelCount));
    } else {
      // Probed clock did not mount cleanly; step down and recover at a safe clock.
      const uint8_t target = currentLevel > 0 ? static_cast<uint8_t>(currentLevel - 1) : 0;
      demote(target, "clock probe failed", 0);
      recoveryPending = true;
      return applyBusAction();
    }
  }

  if (mounted && savePending) {
    saveLearnedLevel();
  }
  return mounted;
}

void WritePacer::loadLearnedLevel() {
  const int8_t loaded = readStoredLevel();
  if (loaded >= 0 && loaded < static_cast<int8_t>(kLevelCount)) {
    currentLevel = static_cast<uint8_t>(loaded);
    savedLevel = loaded;
  }
}

void WritePacer::saveLearnedLevel() {
  savePending = false;
  if (savedLevel < 0 || savedLevel >= static_cast<int8_t>(kLevelCount)) {
    return;
  }
  if (!Storage.ensureDirectoryExists(Settings::kDir)) {
    return;
  }
  char buf[32];
  const int len = snprintf(buf, sizeof(buf), "x3 %d\n", static_cast<int>(savedLevel));
  if (len <= 0 || len >= static_cast<int>(sizeof(buf))) {
    return;
  }
  HalFile tmp = Storage.open(kXferProfileTmpPath, O_WRONLY | O_CREAT | O_TRUNC);
  if (!tmp) {
    return;
  }
  const bool wrote =
      tmp.write(buf, static_cast<size_t>(len)) == static_cast<size_t>(len) && tmp.sync() && tmp.close();
  tmp = HalFile();
  if (!wrote) {
    Storage.remove(kXferProfileTmpPath);
    return;
  }
  Storage.remove(kXferProfilePath);
  if (!Storage.rename(kXferProfileTmpPath, kXferProfilePath)) {
    Storage.remove(kXferProfileTmpPath);
    return;
  }
  LOG_INF("XFER", "Saved write profile x3=%d", static_cast<int>(savedLevel + 1));
}
