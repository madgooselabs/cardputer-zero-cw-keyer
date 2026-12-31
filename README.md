# cardputer-cw-keyer

A slim LVGL v9.5 CW (Morse) keyer and decoder for the CardputerZero's 1.9" LCD
(`/dev/fb0`). A straight key or paddle on the Grove port is read via libgpiod;
the screen shows live dits/dahs, decoded text, keyer mode, WPM, and a key-down
dot. It can also present to a host PC over USB as a keyboard or serial port and
send the CW as typed text or raw keying.

<table>
<tr>
<td align="center"><img src="docs/screen-main.png" width="380" alt="Main screen: keyer mode, WPM, key-down dot, live dits/dahs, decoded text"><br><sub>Main — live keying &amp; decode</sub></td>
<td align="center"><img src="docs/screen-help.png" width="380" alt="Help overlay with the full key legend"><br><sub>Help (<code>H</code>) — key legend</sub></td>
</tr>
</table>

## Wiring

Key/paddle on the top-edge Grove HY2.0-4P port. The Grove pins mux to the UART
peripheral — BCM GPIO15 (dit) / GPIO14 (dah); the app requests them as libgpiod
inputs with pull-up bias and sets the Grove mux to UART (`grove_fun=0`) at start.

| Grove wire | Signal | Paddle | Straight key |
|------------|--------|--------|--------------|
| Yellow | G15 | dit (tip) | key contact |
| White | G14 | dah (ring) | unused |
| Black | GND | common | common |
| Red | 5V | unused | unused |

Dry contacts, 3.3 V logic. Override pins/chip with `--dit=N --dah=N --chip=/dev/gpiochipN`.

## Controls

| Key | Action |
|-----|--------|
| `k` | cycle keyer: straight → paddle → iambic-A → iambic-B |
| `[` / `]` | WPM down / up |
| `-` / `=` | sidetone pitch down / up (50 Hz steps, 200–1200) |
| `,` / `.` | sidetone volume down / up (10% steps) |
| `s` | mute / unmute the sidetone |
| `u` | USB output: off → HID → serial → WinKeyer |
| `r` | USB content: decoded ↔ raw |
| `y` | serial raw signalling: RTS line ↔ `1`/`0` bytes |
| `g` | USB gadget up / down (prompts for the device password) |
| `H` | help screen; `H` or `Esc` closes |
| hold `ESC` | quit (back to APPLaunch); a short tap is ignored |

The main screen shows the live status with an `H  help` footer; the full key
legend lives on the Help overlay.

On the Cardputer keyboard `[ ] - = , .` sit on the Alt layer; the app keys off
the symbol keycodes, so Alt+key works.

CLI flags: `--straight`, `--paddle`, `--wpm=18`, `--tone=700` (Hz), `--vol=50`
(%), `--no-tone`. Keyer mode, WPM, and tone state persist in
`$XDG_CONFIG_HOME/cardputer-cw-keyer/cardputer-cw-keyer.conf` (else
`~/.config/...`); flags override saved values.

## Sidetone

A click-free sine follows the keyed output, so iambic/paddle elements beep, not
just the raw contacts. Pitch 200–1200 Hz (`-`/`=`, default 700), volume `,`/`.`
(default 50%), mute `s`; all persist.

Audio goes out over ALSA. On the CardputerZero card 0 is `vc4-hdmi` (no speaker)
and card 1 is the ES8389 codec driving the onboard speaker, so the app
auto-selects the speaker (first ES83xx / non-HDMI card, `plughw:<card>,0`),
falling back to `default` (PipeWire's ALSA shim). Force a PCM with
`--pcm=<device>` or `CW_KEYER_PCM`. If nothing opens, it runs silent.

## Screen handoff (APPLaunch)

There is one framebuffer (`/dev/fb_lcd` → `/dev/fb0`), shared by the launcher
and every app. APPLaunch coordinates drawing with a page UI lock — an exclusive
`flock` on `…/M5CardputerZero-APPLaunch_fcntl.lock`. An app that writes the
framebuffer directly must hold it, or the launcher draws its status bar on top
and never cleanly resumes on exit.

- The app takes the lock (non-blocking `flock`, path resolved as the launcher
  does: `$XDG_RUNTIME_DIR`, else `/run/user/<uid>`, else `/tmp`) and releases it
  last on exit.
- The lock pauses the launcher's page, but its status-bar widgets repaint on
  their own timers, so the app re-asserts its whole screen each tick (~50 ms).
- APPLaunch stops apps with `SIGINT`/`SIGTERM`; handlers break the main loop so
  the app still reaches its blank-and-release on exit.
- Before releasing the lock it blanks the framebuffer so no last frame lingers.
- Framebuffer device: `/dev/fb_lcd`, else `APPLAUNCH_LINUX_FBDEV_DEVICE`, else
  `/dev/fb0`; `CW_KEYER_FBDEV` overrides for SSH testing.

## Build — desktop preview

```sh
sudo apt install -y build-essential cmake ninja-build git libsdl2-dev
cmake -S . -B build-desktop -G Ninja -DUSE_DESKTOP=ON
cmake --build build-desktop
./build-desktop/cardputer-cw-keyer      # 320x170 SDL window (layout preview; no live key)
```

## Build + package — device

Native build on the Zero (its own Trixie libs, so libgpiod is just the apt
package):

```sh
sudo apt install -y build-essential cmake git libgpiod-dev libasound2-dev
cmake -S . -B build-dev -DUSE_DESKTOP=OFF
cmake --build build-dev -j1            # -j1: LVGL is the heavy compile
( cd build-dev && cpack )              # -> dist/cardputer-cw-keyer_<ver>-<rev>_arm64.deb
sudo dpkg -i dist/cardputer-cw-keyer_*.deb
sudo systemctl restart APPLaunch.service   # if it doesn't show in the menu
```

Then launch CW Keyer from the on-device menu. Any aarch64 Trixie environment
builds it the same way; avoid a different Debian release (a Bookworm host gives
libgpiod v1 and a glibc mismatch).

## USB-as-device output

The Zero can present to a host PC over USB in four modes (two axes):

| target → content | decoded | raw |
|---|---|---|
| HID keyboard | types decoded characters | holds a key while keyed |
| CDC serial | writes decoded text to `/dev/ttyGS0` | RTS line or `1`/`0` bytes |

The app runs unprivileged. Creating the configfs gadget needs root, but the
store forbids a bundled root service, so the app brings the gadget up on demand
through `sudo`, with the device password typed on-screen. No sudoers file and no
systemd service are installed.

Press `g` to run the helper (`/usr/lib/cardputer-cw-keyer/cw-usb-gadget.sh up`)
via `sudo -S -k`; the password is piped to sudo on stdin and saved nowhere. On
success the gadget appears, the app opens `/dev/hidg0` + `/dev/ttyGS0`, and the
keyer is plug-and-play. Press `g` again to take it down and return the port to
adb. With passwordless `sudo` there's no prompt. `u` switches routing (off / HID
/ serial) with no privilege.

For an SSH dev run where the helper isn't installed, point the app at the repo
copy:

```sh
CW_KEYER_GADGET="$PWD/scripts/cw-usb-gadget.sh" ./build-dev/cardputer-cw-keyer
```

Requirements: USB device mode (`dtoverlay=dwc2` in `/boot/firmware/config.txt`)
and the Host/Slave switch in the device position. The helper `modprobe`s
`libcomposite` and builds a composite gadget — HID keyboard (`hid.usb0` →
`/dev/hidg0`) + CDC-ACM serial (`acm.usb0` → `/dev/ttyGS0`) — binds it, and
`chmod 0666`s both nodes. The stock image binds an adb gadget to the same
controller; only one binds at a time, so `up` unbinds it and `down` restores it.

Mode details:

- HID decoded — decoded chars written as HID reports on a dedicated thread.
  Letters type lowercase; digits, space and `. , / ? - = + : @ '` are mapped,
  others skipped.
- HID raw — the keyed edge holds/releases a key (default space; change with
  `--raw-key=<HID usage>`, e.g. `0xE0` for Left-Ctrl).
- Serial decoded — decoded text bytes to `/dev/ttyGS0` (raw 8N1).
- Serial raw — selectable with `y` (or `--serial-key=rts|ascii`): RTS
  asserts/deasserts the RTS modem line (fldigi, N1MM, rig keying); `1/0` writes
  an ASCII `'1'` (down) / `'0'` (up) byte per edge.
- WinKeyer — a fifth `u` stop (status `USB WK`) that presents to the host as a
  K1EL WinKeyer (reports v3.1) over `/dev/ttyGS0`, so CW logging/contest software
  (N1MM, fldigi, K1EL's own WK3demo) drives it: host text is keyed as CW on the
  sidetone and paddle-sent characters are echoed back. Keys the sidetone only
  today — see To-do.

The top status row shows target/content (and `RTS` or `1/0` in serial+raw), with
a `(no dev)` cue if the gadget isn't up. Startup defaults: `--usb=hid|serial|off`,
`--usb-raw` / `--usb-decoded`, `--serial-key=rts|ascii`; node overrides
`--hidg=` / `CW_KEYER_HIDG`, `--ttygs=` / `CW_KEYER_TTYGS`.

## Permissions

The app opens GPIO lines, writes `grove_fun`, and reads `/dev/input/event*`.
Launched from APPLaunch it runs with the same device access as the stock apps;
for a manual run, use `sudo` or add your user to the `gpio`/`input` groups with a
udev rule. `grove_fun` (`/sys/class/leds/grove_fun/brightness`) needs root to
flip to UART — set it once at boot if not running as root. The sidetone needs an
ALSA/PipeWire device reachable by the running user; if none opens, it runs silent.

## To-do

- **Rig keying.** WinKeyer mode (and the keyer in general) drives the sidetone
  but has no output to a transmitter's key line, so it can't put CW on the air
  yet. An opto-isolated key output (a GPIO → opto → the rig's KEY jack) would
  make it a real on-air keyer and light up the WinKeyer PTT/tune commands, which
  are parsed but idle until then. (Note: clean on-air CW from a non-realtime
  Linux loop needs tighter key-edge timing than the ~5 ms main-loop tick.)
  Left for later — contributions welcome.

## Layout

```
CMakeLists.txt            FetchContent LVGL, link libgpiod on device, CPack .deb
app-builder.json          store-upload manifest
src/main.cpp              LVGL fbdev/SDL UI + evdev controls + main loop
src/lv_conf.h             LVGL config (16bpp device / 32bpp SDL)
src/cw/                   portable keyer + Morse decoder (straight/paddle/iambic A/B)
src/platform/cw_input.*   libgpiod v2 key reader on a worker thread
src/platform/sidetone.*   ALSA sidetone, driven by the keyer edge
src/platform/usb_hid.*    USB-HID keyboard writer (decoded typing + raw key hold)
src/platform/usb_output.* CDC serial writer + mode router (HID/serial, decoded/raw)
src/platform/usb_gadget.* on-demand gadget up/down via sudo (in-app password)
scripts/cw-usb-gadget.sh  root up/down of the composite HID+ACM gadget
cmake/                    .deb packaging + APPLaunch .desktop
assets/icon.png           256x256 store/app icon
screenshot/               store screenshots
docs/                     README screen renders
```
