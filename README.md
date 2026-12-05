# huesync-qt

Philips Hue screen sync for Wayland desktops, with an LXQt panel plugin.

The lamps in a Hue Entertainment area follow the colours at the edges of your screen, much like the
official Hue Sync app for Windows and macOS. It is written in C++ and Qt 6.

![Lamp map](docs/lamp-map.png)

*The lamp map in the settings window, drawn here with made-up data. Each lamp shows the zone of the
screen it follows.*

## What it does

- **Screen capture** through the standard Wayland protocol `ext-image-copy-capture-v1`. No portal
  dialog is needed. HDR outputs (PQ-encoded buffers) are tone-mapped before the colours are computed.
- **Hue Entertainment streaming** (HueStream v2 over DTLS-PSK, 60 Hz) to the lamps of one entertainment area.
- **Colour model** with four intensity presets (Subtle to Intense), smoothing in CIELAB, a speed-up on
  hard scene cuts, dark colours fading to neutral, and black-bar detection for letterboxed video.
- **Lamp map** showing the lamps from above, with one screen zone per lamp. Zones are automatic by
  default, and you can drag them in the "Edit zones" mode.
- **"Only while a video or game plays":** sync starts and stops by itself, using MPRIS and PipeWire/PulseAudio.
  It is off by default.
- **Pairing in the window:** find the bridge (mDNS), press the link button, done. Credentials are kept
  in `~/.config/huesync/bridge.json` with mode 0600.
- **Panel button** in the LXQt panel: click to switch the sync on or off, and open the settings from
  the plugin's configuration. The same window is available stand-alone as `huesync-settings`.
- **Start at login** option.

## How it is built

| Program | Role |
|---|---|
| `huesyncd` | the daemon: capture, colour model, streaming, Hue REST. Plain C++20 on sd-bus/sd-event, libwayland and OpenSSL, no Qt. D-Bus activated (`org.huesync.Daemon` on the session bus) |
| `huesync-settings` | the settings window (Qt Widgets), a pure D-Bus client, only running while it is open |
| `libhuesync.so` | the LXQt panel plugin: a button plus the same settings window |

**Light on resources by design.** Nothing runs while the sync is off: the daemon starts when you click
and exits by itself 30 seconds after the sync stopped (0 wakeups while it waits). While syncing it
sends at 60 Hz only when the colours move and a 10 Hz heartbeat when the picture is still. The "only
while a video plays" option listens for MPRIS and PipeWire events instead of polling. The panel button
and the settings window only talk to the daemon over D-Bus. Details are in [DESIGN.md](DESIGN.md).

## Requirements

- A Wayland compositor with `ext-image-copy-capture-v1`: labwc (wlroots) is the one tested. Other
  compositors that implement the protocol should work, but have not been tried. GNOME's Mutter does
  not implement it, so GNOME is not supported.
- A Hue Bridge (v2) on the same network, and at least one **Entertainment area** set up in the Hue app.
- For the daemon: `wayland`, `systemd` (libsystemd), `openssl` (build: `nlohmann-json`, `wayland-protocols`).
  For the settings window and the panel plugin: Qt 6 (Core, Network, DBus, Widgets) and `lxqt-panel` (its
  plugin headers).
- Optional: `avahi` (the "Find bridge" button), `pactl` from `libpulse` (media check on PipeWire or PulseAudio).

## Build and install

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
ctest --test-dir build
sudo cmake --install build
```

On Arch and derivatives there is a [PKGBUILD](packaging/PKGBUILD) (not on the AUR yet).

Then add the plugin to the panel: right-click the panel, open its configuration, go to the widgets
list and add **Hue Sync**. If the plugin does not show up, check that `~/.config/lxqt/panel.conf` has a
`[huesync]` section with `type=huesync` and that `huesync` is in the panel's `plugins=` list.
The panel only loads plugins at start, so restart it after installing.

## First use

1. Open the settings (panel plugin configuration, or run `huesync-settings`).
2. Enter the bridge's IP address or press **Find bridge**, then **Pair** and press the link button on
   the bridge within 90 seconds. Command line: `huesyncd --pair <bridge-ip>`.
3. Choose the entertainment area, then press **Start** (or click the panel button).

## Status

This is an early version (0.1). Tested on one machine only: labwc 0.20 with LXQt 2.5 on an AMD laptop,
a Hue bridge with several lamps, SDR and HDR output. Please report what works and what doesn't on yours.

Known limits:

- **The bridge's TLS certificate is pinned, not checked against a CA.** The bridge uses a certificate signed
  by Signify's private CA. The daemon remembers the bridge's public key the first time it talks to it
  (pairing) and refuses a different one later. If you replace the bridge or it gets a new key, use
  "Forget" and pair again. The very first contact is trusted blindly, so pair on a network you trust.
- **HDR:** the tone mapping assumes a reference white of 203 nits (adjustable in the settings). Colours
  on HDR screens are plausible but not calibrated.
- The settings window has no keyboard-only zone editing yet.
- No pause on a frozen picture or silent audio, which the Android app (HuHuSync4All) does have.
- Capture follows one whole output. Capturing a single window is not implemented.

## Colour model

The colour model follows the Android app **HuHuSync4All** by the same author, and an earlier
JavaScript implementation in the GNOME Shell extension of
[smart-home](https://github.com/vchlum/smart-home). `tests/model-test.cpp` holds the reference values.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). Philips Hue is a trademark of Signify. This project is not
affiliated with or endorsed by Signify.
