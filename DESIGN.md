# huesync-qt: Philips Hue screen sync for Linux (Qt6/C++, works on LXQt, sway, labwc, KDE, ...)

Working name. Goal: official-Hue-Sync-for-PC quality screen sync for Linux desktops that have no
GNOME Shell extension, as a small Qt6 tray app + daemon. Intended to be published (GPL-3.0-or-later)
once it works on real lamps, and offered to the LXQt project (as a recommended app; a panel plugin
only if they want one).

## Source of the colour model
Port of the pure-JS core of the GNOME extension (vchlum/smart-home, `extension/screen-sync/`,
merged upstream; own fork ~/Dokumente/smart-home, branch `robust-black-bars`, plus
~/Dokumente/huhusync4all/gnome-extension/HUE-SYNC-ANALYSIS.md for the official defaults):
official presets and zones, trimean zone colour, CIELAB smoothing, black-bar detection,
"sync only while media plays" gate, restoring the lamps afterwards. Keep it a separate library
(`src/model/`, no Qt GUI) with the same test vectors as the JS tests, so both stay equivalent.

## Pieces
| piece | choice | status |
|---|---|---|
| Capture | `ext-image-copy-capture-v1` (standard Wayland staging protocol; labwc/wlroots, KDE; no portal dialog), shm buffers. Second backend later: PipeWire ScreenCast portal for GNOME | **spike works**: `spikes/capture`, 75 fps at 2560x1440 (13 ms/frame), 60 fps on the 1080p panel |
| Hue API | HTTPS v2 (`/clip/v2`), pairing with the link button, entertainment areas, start/stop streaming | **works** (done in Python for now: paired 2026-12-04, 3 areas found, start/stop + lamp snapshot/restore in `tools/hue-stream-test.py`) |
| Streaming | HueStream v2 over DTLS 1.2 PSK (UDP 2100), `QDtls` with the OpenSSL backend (`pskRequired`), ~60 Hz 16-bit | **handshake + 25 msg/s work** (`tools/dtls-test.cpp`); gotcha: pick the cipher from `QSslConfiguration::supportedCiphers()` by name `PSK-AES128-GCM-SHA256` (Qt tags it TLSv1.2, a hand-built DtlsV1_2 cipher is rejected as empty list); Qt logs to the journal when JOURNAL_STREAM is set, use QT_FORCE_STDERR_LOGGING=1 in tests; whether the lamps visibly lit still needs the user's eyes |
| Model | port of the JS core, see above | not started |
| UI | StatusNotifierItem tray icon (shows in lxqt-panel and every other desktop) + small settings window (QtWidgets), `huesync` CLI for pair/areas/start/stop | not started |
| Media gate | MPRIS (D-Bus) + PipeWire sink state | not started |

## Things the spike found
- The compositor offers `XRGB2101010` buffers when the output is in HDR, `XRGB8888` otherwise. Handle both.
- **HDR output carries PQ-encoded values.** Averaging them as if they were sRGB gives wrong colours and
  brightness. Needs PQ -> linear -> tone map (BT.2390 / reference white ~203 nit) -> sRGB before the
  model. Detect HDR from the buffer format and the output's colour state; make it a setting.
- Capture needs no user dialog on labwc. The foreign-toplevel capture source also exists
  (could later sync a single video window instead of the whole screen).
- The Hue bridge is discoverable via mDNS (`_hue._tcp`) and the bridge's `/api/config`.

## Milestones
1. `huesync pair` + `huesync areas`: pair (user presses the link button), list entertainment areas, store the
   application key and client key in `~/.config/huesync/` (mode 0600). Needs the user to press the button.
2. `huesync test-color`: DTLS stream a fixed colour to an area (proves DTLS-PSK with `QDtls`).
3. Capture + model + stream: lamps follow the screen (SDR first, then HDR tone mapping).
4. Tray + settings + autostart entry; media gate; restore lamps after.
5. Packaging (AUR PKGBUILD), README with screenshots, announce to LXQt / Hue-on-Linux users.

## Rules
Never commit or push without being asked. Do not store or print bridge credentials in the repo.
