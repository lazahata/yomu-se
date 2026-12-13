#pragma once

#include <cstddef>
#include <cstdint>

// Adapts SD write parameters (SPI clock, write slice size, CMD24 vs CMD25,
// inter-slice yield, and browser chunk/pacing hints) to each SD card on the X3.
//
// Starts from the card's saved level in `/.yomu/xfer.txt` (or the default),
// demotes immediately on any write retry or failure, and promotes after sustained
// error-free writes up to a session ceiling.
class WritePacer {
 public:
  struct Profile {
    uint32_t spiHz;        // SD SPI clock (Hz)
    uint16_t sliceBytes;   // Max bytes per HalFile::write() call
    uint8_t sliceYieldMs;  // Extra delay after each slice (ms)
    bool multiSector;      // True when sliceBytes > 512 (CMD25 on SPI)
    uint32_t initChunk;    // Suggested browser chunk size (bytes)
    uint32_t maxChunk;     // Maximum browser chunk size (bytes)
    uint16_t paceMs;       // Inter-chunk pause hint for browser (ms)
  };

  void begin();
  // Saves any pending learned level and restores the boot SPI clock.
  // Caller must close all open HalFiles first.
  void stop();

  const Profile& profile() const;
  uint8_t level() const { return currentLevel; }
  uint8_t levelCount() const;
  int maxWriteAttempts() const;

  bool needsRecovery() const { return recoveryPending; }
  bool needsClockChange() const;
  bool needsRemount() const { return recoveryPending || needsClockChange(); }
  bool needsSave() const { return savePending; }
  bool needsBusAction() const { return needsRemount() || savePending; }

  // Inter-chunk pause to send in the HTTP reply. Adds a brief window when a
  // clock remount is about to run after the reply is sent.
  uint16_t responsePaceMs() const;

  void onChunkAccepted(uint64_t atOffset, uint64_t bytes, uint32_t sliceRetries);
  void onWriteFailed(const char* reason, uint64_t atOffset);
  void requestRecovery() { recoveryPending = true; }

  // Runs any pending card recovery, SPI clock remount, or learned-level save.
  // Caller must ensure no HalFile is open while this executes. Returns false
  // only if the card could not be remounted.
  bool applyBusAction();

 private:
  void loadLearnedLevel();
  void saveLearnedLevel();
  void demote(uint8_t targetLevel, const char* reason, uint64_t atOffset);

  uint8_t currentLevel = 0;
  uint8_t ceilingLevel = 0;
  int8_t savedLevel = -1;
  uint32_t bootSpiHz = 0;
  uint32_t activeSpiHz = 0;
  bool recoveryPending = false;
  bool savePending = false;
  uint64_t cleanBytesAtLevel = 0;
  uint64_t cleanBytesSinceCeiling = 0;
};
