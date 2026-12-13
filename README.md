# yomu

XTC reader for the Xteink X3 (ESP32-C3). This checkout is `yomu-se`. On the device the name is yomu. Books are `.xtc` files on the SD card: pre-rendered 1-bit page bitmaps (528×792 portrait on the 792×528 landscape panel). This firmware blits them. It does not lay out text or scale pages. Panel refresh is black and white only: FAST, HALF, and FULL.

## Layout

```
src/main.cpp          boot + loop
src/app/              settings, book progress, input, power, SD log, Wi-Fi session
src/ui/               screen stack, shared widgets, localized UI text
src/update/           SD firmware image verification + OTA flashing
src/network/          Wi-Fi join, HTTP file transfer, resumable uploads, clock sync
src/screens/          home, browser, reader, chapters, page jump, wifi, transfer, keyboard, language, settings, update
src/platform/         chip workarounds
lib/hal               X3 hardware drivers (UC8253/UC8279 display, SPI SD, ADC buttons, BQ27220, DS3231, QMI8658, deep sleep)
lib/Gfx               portrait framebuffer + UI text
lib/Xtc               XTC container + page blit
lib/EpdFont           Ubuntu + JP UI fonts
lib/Utf8              UTF-8 decoding helpers
lib/Logging           serial + RTC ring-buffer logging
lib/Memory            no-throw unique_ptr helpers
freeink-sdk/          upstream reference submodule (not a build dependency)
```

Settings and per-book progress live in `/.yomu` on the SD card. A card that still has `/.crossxtch` is renamed to `/.yomu` on boot.
INF and ERR logs are appended to `/.yomu/log.txt` (rolled to `/.yomu/log.1.txt` past 64 KB). DBG stays on the Serial console. Timing lines are not written to the card. On a unit with no serial console, pull the card and read that file.

Firmware update from SD (same idea as CrossPoint):

- Settings → **Update firmware** → pick a `.bin` → confirm.
- Recovery picker: hold **up + power** at wake. Back returns to home.

The stock Xteink updater is gone once this firmware is installed.

## Build

```bash
pio run
pio run -t upload
pio device monitor
```

## Release

Bump `[yomu] version` in `platformio.ini` to match the tag, push `develop`, then:

```bash
git tag -a v0.1.0 -m "v0.1.0"
git push origin v0.1.0
```

GitHub Actions builds `yomu-x3.bin` and attaches it to a GitHub Release for that tag.

Optional `platformio.local.ini` for a local upload port (gitignored).

`freeink-sdk/` is an optional reference submodule (not needed to build).
