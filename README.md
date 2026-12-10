# mac-ptp-touchpad

Make the touchpad of a Bluetooth keyboard with a **Windows Precision Touchpad** work on macOS.

Many Bluetooth keyboards built for Windows tablets have a precision touchpad. On a Mac
the keys work but the touchpad does nothing, because macOS has no driver for Windows
precision touchpads. Linux and Windows do, which is why the same keyboard works there.

This is a small user-space driver: it reads the touchpad's finger reports and turns them
into normal macOS pointer events. It can also swap Control and Command on the keyboard,
so Ctrl+C, Ctrl+V and the rest work as they do on Windows and Linux. It needs no kernel extension and no change to macOS
security settings, and it uninstalls cleanly.

## Supported keyboard

Tested with the **CK Pro Series Surface Pro 12 Touch Keyboard**
([product page](https://www.duxducis.com/ck-pro-series-surface-pro-12-touch-keyboard)),
connected over Bluetooth, on an Apple Silicon Mac.

macOS lists it as **"Bluetooth Keyboard"** with vendor ID `0x0A5C` and product ID `0x0000`.
Other keyboards that show up the same way (`make check` tells you) probably use the same
touchpad firmware and should work too. The driver checks the touchpad's report layout
before using it and skips touchpads it doesn't recognise, so it is safe to try.

## Install

You need the Xcode Command Line Tools (`xcode-select --install`) and the keyboard
paired with your Mac.

```sh
git clone https://github.com/FabioRNobrega/mac-ptp-touchpad.git
cd mac-ptp-touchpad
make install ARGS="--swap-cmd-ctrl"   # builds it, installs it to ~/.local/bin, starts it at every login
                                      # (leave out ARGS to keep Command/Control as they are)
make permissions   # opens the two privacy settings it needs
```

macOS only lets a program read a keyboard and move the cursor if you allow it.
In **System Settings → Privacy & Security**, add `~/.local/bin/ptp-touchpad` to **both**:

- **Input Monitoring**, to read the touchpad
- **Accessibility**, to move the cursor and click

`make permissions` opens both lists and shows the file in Finder: drag it into each list,
or click **+**, press **Cmd+Shift+G** and paste `~/.local/bin/ptp-touchpad`. Then:

```sh
make restart
```

The touchpad should now work, and keep working after a restart, after sleep, and when
the keyboard reconnects.

> **After updating** (`git pull && make install`), macOS may treat the rebuilt program
> as a new app. If the touchpad stops responding, remove `ptp-touchpad` from both lists,
> add it again, and run `make restart`.

### Try it first without installing

```sh
make check   # finds the keyboard and shows the touchpad mode
make run     # runs the driver in this terminal until Ctrl+C
```

Running from a terminal uses the terminal app's permissions, so allow **Terminal**
(or iTerm, VS Code…) in Input Monitoring and Accessibility instead, and reopen it.

## Gestures

It follows the way Linux (libinput) and Windows handle precision touchpads. The bottom
strip of the pad (20% of its height) acts as two buttons.

| What you do | Result |
|---|---|
| One finger moves | Move the pointer |
| Press the pad | Left click |
| Press the bottom-right of the pad | Right click |
| Press with two fingers on the pad | Right click |
| Thumb holds the bottom strip pressed, another finger moves | Click and drag (select text, move windows) |
| Press anywhere and slide the same finger | Click and drag |
| Tap / double tap | Click / double click |
| Tap, then touch again and slide | Drag until you lift the finger |
| Tap with two fingers | Right click |
| Two fingers move | Scroll (follows your macOS scroll direction) |

A finger resting in the bottom strip doesn't move the pointer or start a scroll, so you
can keep your thumb on the "button".

## Ctrl+C / Ctrl+V: swap Control and Command

The keyboard has a Windows layout (`Ctrl` `Fn` `Win` `Alt`). On a Mac, `Win` acts as
Command, so copy is Win+C. With `--swap-cmd-ctrl` the driver swaps the two on this
keyboard only (your Mac's built-in keyboard is unchanged):

| Key on the keyboard | Acts as |
|---|---|
| Ctrl | Command: Ctrl+C copies, Ctrl+V pastes, Ctrl+Space opens Spotlight |
| Win | Control |

The swap is applied every time the keyboard connects. To turn it on:

```sh
make install ARGS="--swap-cmd-ctrl"
```

Prefer to do it without the driver? macOS can do it too: **System Settings → Keyboard →
Keyboard Shortcuts… → Modifier Keys**, pick "Bluetooth Keyboard", and set Control to
Command and Command to Control. **Use one or the other, not both**: both together cancel
each other out.

## Options

Pass options with `ARGS`, for example `make install ARGS="--speed 1.4 --no-tap"`.

| Option | Effect |
|---|---|
| `--swap-cmd-ctrl` | Swap Control and Command on this keyboard |
| `--speed X` | Pointer speed multiplier (default 1.0) |
| `--scroll X` | Scroll speed multiplier (default 1.0) |
| `--no-tap` | Turn off tap to click |
| `--no-natural` | Traditional scroll direction, whatever macOS is set to |
| `--button-area F` | Height of the bottom button strip, 0–1 of the pad (default 0.2) |
| `--no-corner-click` | The bottom-right of the pad left-clicks too |
| `--ignore-confidence` | Accept touches the pad marks as palms |
| `--vendor 0xVID --product 0xPID` | Match a different keyboard |
| `--force` | Use a touchpad whose report layout isn't the known one |
| `-v` | Print raw reports while driving |

Tap timing is set by `TAP_MAX_TIME` and `TAP_DRAG_WINDOW` in `ptp-touchpad.c`.

## Commands

| Command | What it does |
|---|---|
| `make status` | Is it running, plus the last log lines |
| `make logs` | Follow the log (`~/Library/Logs/ptp-touchpad.log`) |
| `make restart` / `make stop` / `make start` | Control the login agent |
| `make probe` | Print raw touch reports, useful for bug reports |
| `make uninstall` | Stop it and remove everything `make install` added |

## Troubleshooting

- **Touchpad does nothing.** Run `make status`. `Permission denied` means Input Monitoring
  is missing; an Accessibility warning means the cursor can't be moved. Allow
  `ptp-touchpad` in both lists, then `make restart`.
- **"Waiting for keyboard…" and nothing else.** The keyboard isn't connected, or yours has
  different IDs. Find them with `hidutil list | grep -i keyboard` and pass
  `ARGS="--vendor 0x… --product 0x…"`.
- **"report layout differs".** Your touchpad sends its data in a different format. Please
  open an issue with the output of
  `ioreg -r -c IOHIDDevice -l | grep -E '"Product"|ReportDescriptor'`.
- **Ctrl+C still doesn't copy.** Check `make status` for "Control and Command swapped".
  If you also set Modifier Keys in System Settings for this keyboard, the two swaps cancel
  out: reset that setting to defaults.
- **Pointer too slow or too fast.** Reinstall with `ARGS="--speed 1.5"` (or lower).

## How it works

The keyboard describes itself to the Mac as several HID devices in one: a keyboard,
media keys, a basic mouse, and a Windows Precision Touchpad (HID digitizer page `0x0D`,
usage `0x05`). macOS drives the keyboard parts but ignores the touchpad.

The driver uses IOKit's `IOHIDManager` to open the keyboard (without taking it away from
macOS, so typing is unaffected) and:

1. makes sure the touchpad is in precision-touchpad mode (feature report `0x0F` = 3, the
   same switch Linux's `hid-multitouch` and Windows send),
2. reads touch report `0x07`, which holds up to 4 fingers (tip, confidence, ID, X 0–1684,
   Y 0–836), a scan time, the finger count and the click button,
3. tracks fingers by ID and turns the motion into pointer, click, drag and scroll events
   with Core Graphics (`CGEventPost`),
4. with `--swap-cmd-ctrl`, sets a `UserKeyMapping` on this keyboard's HID service (the same
   per-device remap `hidutil property --set` makes). macOS drops it when the keyboard
   disconnects, so the driver sets it again on every connect.

It runs at login as a launchd agent (`~/Library/LaunchAgents/io.github.fabiornobrega.ptp-touchpad.plist`),
which restarts it if it ever exits. When the keyboard disconnects it waits for it to come back.

## License

MIT. See [LICENSE](LICENSE).

This project isn't affiliated with or endorsed by the keyboard's maker, Microsoft or Apple.
