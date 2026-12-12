#pragma once

class HalGPIO;
struct Settings;

// Wake, idle timeout, and power-button hold-to-sleep. Owned by the main loop,
// not by individual screens.
namespace power {
void noteWakeHold();
bool consumeWakeRelease(HalGPIO& gpio);
void noteUserActivity(HalGPIO& gpio);
// Latch a long power hold sampled outside the main loop (blocking panel BUSY
// wait). maybeSleep() consumes it so a hold that ends before the refresh
// returns still powers the device off.
void pollForHold(HalGPIO& gpio);
bool maybeSleep(HalGPIO& gpio, const Settings& settings);
void idleDelay();

// True on the frame a power press is released before the deep-sleep hold.
// The release that ends a wake hold is not a short press. MappedInput treats
// this as Back. A long power hold still deep-sleeps.
bool isShortPowerRelease(HalGPIO& gpio);

// Idle timeout locks the gyroscope so picking the device up cannot turn pages.
// Any key press clears the lock and is still handled. A long power hold still
// deep-sleeps.
bool tiltLocked();
void maybeUnlockTilt(HalGPIO& gpio);
// 8pt top-left marker on the current reader page. Call after a page blit
// if tiltLocked() so the indicator is present when opening a book already locked.
void paintGyroOffMarker();
}  // namespace power
