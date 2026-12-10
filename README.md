# mac-ptp-touchpad

User-space macOS driver for Bluetooth keyboards with a **Windows Precision Touchpad (PTP)**.
No kext, no SIP changes. Works on Apple Silicon and Intel Macs.

<img src="ck_pro_series_surface_pro_12_touch_keyboard.jpg" alt="CK Pro Series Surface Pro 12 Touch Keyboard" width="420">

## Problem

Keyboards made for Windows tablets (Surface Pro type covers and clones) connect to a Mac
over Bluetooth and type fine, but the **touchpad does not work on macOS**. macOS has no
driver for Windows Precision Touchpads (HID digitizer, usage page `0x0D`, usage `0x05`).
Windows and Linux (`hid-multitouch`) do.

## Solution

`ptp-touchpad` reads the touchpad's HID reports with IOKit and posts normal macOS
pointer, click, scroll and drag events. Optional: swap Ctrl and Command on that keyboard
so Ctrl+C / Ctrl+V work like on Windows and Linux.

## Tested hardware

- [CK Pro Series Surface Pro 12 Touch Keyboard](https://www.duxducis.com/ck-pro-series-surface-pro-12-touch-keyboard) (Duxducis), Bluetooth
- Shows up as "Bluetooth Keyboard", vendor `0x0A5C`, product `0x0000`

Other keyboards with the same IDs probably work. Run `make check` to see.

## Install

Requires Xcode Command Line Tools (`xcode-select --install`).

```sh
git clone https://github.com/FabioRNobrega/mac-ptp-touchpad.git
cd mac-ptp-touchpad
make install ARGS="--swap-cmd-ctrl"   # omit ARGS to keep Ctrl/Command as is
make permissions
```

Add `~/.local/bin/ptp-touchpad` to **Input Monitoring** and **Accessibility**
(System Settings → Privacy & Security), then run `make restart`.

It starts at login through a launchd agent. To change options, run `make install ARGS="..."`
again with the full list.

## Gestures

| Gesture | Action |
|---|---|
| One finger | Move pointer |
| Press / tap | Left click |
| Double tap | Double click |
| Press bottom-right / press with two fingers / tap with two fingers | Right click |
| Tap then slide, or hold press and slide | Drag |
| Two fingers | Scroll |

## Options

| Option | Effect |
|---|---|
| `--swap-cmd-ctrl` | Swap Ctrl and Command on this keyboard |
| `--speed X` | Pointer speed (default 1.0) |
| `--scroll X` | Scroll speed (default 1.0) |
| `--no-tap` | Disable tap to click |
| `--no-natural` | Traditional scroll direction |
| `--no-corner-click` | Bottom-right press is a left click |
| `--button-area F` | Bottom button strip height, 0–1 (default 0.2) |
| `--vendor 0xVID --product 0xPID` | Match another keyboard |

## Commands

`make check` · `make run` · `make status` · `make logs` · `make restart` · `make uninstall`

## Troubleshooting

- Touchpad does nothing: run `make status`, re-add permissions, `make restart`.
- After `git pull && make install`, macOS may need the permissions granted again.
- Ctrl+C does not copy: don't also remap modifier keys in System Settings; the two swaps cancel out.

## License

MIT. Not affiliated with Duxducis, Microsoft or Apple.

<!-- Keywords: macOS Windows Precision Touchpad driver, PTP touchpad Mac, Bluetooth keyboard touchpad not working on Mac, Surface Pro keyboard on Mac, Surface Pro 12 type cover macOS, HID multitouch macOS, IOKit IOHIDManager touchpad, Apple Silicon touchpad driver, no kext -->
