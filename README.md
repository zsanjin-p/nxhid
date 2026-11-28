# NXHID KVM

Turn a homebrew-enabled Nintendo Switch into a USB **keyboard and wired Pro
Controller** for another device, driven over Wi-Fi from a computer or a browser.

Fork of [NXHID](https://github.com/hyln9/nxhid). The Pro Controller protocol is
ported from [ns2-console](https://github.com/dougchansan/ns2-console)'s
`esp32_pro` sketch; see [NOTICE](NOTICE).

```text
nxhid.py ── TCP 24872 ─┐
                       ├─► Switch (NXHID KVM) ── USB-C ─► target: keyboard + Pro Controller
browser ─── HTTP 8080 ─┘
```

## Setup

You need a homebrew-enabled Switch running Horizon OS 5.0.0+, a USB data cable,
and a computer or phone on the same LAN.

1. Copy `nxhid-kvm.nro` to `/switch/nxhid-kvm/nxhid-kvm.nro` on the SD card.
2. Hold **R** while launching a game to open Homebrew Menu in full application
   mode, then launch NXHID KVM. Album/applet mode is not supported.
3. Connect the Switch's own USB-C port directly to the target device.
4. On a Switch target, enable **Pro Controller Wired Communication** in System
   Settings → Controllers and Accessories.
5. Open the web UI address shown on screen, or use `client/nxhid.py`.

| Button | Action |
|---|---|
| **X** | Cycle USB mode (drops senders, re-enumerates); senders can also switch with `MODE <name>` |
| **Y** | Web UI on/off, saved to `sdmc:/switch/nxhid-kvm/settings.txt` (default on) |
| **B** | Disconnect senders, stop the song, release everything |
| **Up / Down** | Pick a song |
| **A** | Play / stop the picked song |
| **R** | Reload the song list from the SD card |
| **+** | Exit |

## USB modes

| Mode | Target sees | Use |
|---|---|---|
| KVM (default) | `057E:2009` "Pro Controller" with a second, boot-keyboard interface | Both at once |
| Keyboard | `1209:0001` NXHID keyboard (upstream identity) | Fallback if the target rejects KVM |
| Controller | `057E:2009` Pro Controller only | Fallback if the target rejects KVM |

KVM mode depends on the target binding both interfaces of one device; if it
does not, use the fallback modes. In games the controller usually has to be
Player 1 (Change Grip/Order). If the target never binds the keyboard, the
controller keeps working and a sender that types is disconnected.

## Senders

One TCP sender (`nxhid.py`) and one browser can be connected at the same time.
Each holds its own keys, buttons and sticks; the Switch sends their merge
(keys and buttons combine, stick offsets add). Disconnecting releases only that
sender's input. A second sender on the same transport is refused.

## Songs: play a stored button sequence on the Switch itself

The Switch can replay a prepared sequence of controller states from a file on its SD card, with its own
clock, so there is no computer, browser or Wi-Fi delay in the timing. Several songs can be stored.

1. Put `.nxs` files in `sdmc:/switch/nxhid-kvm/songs/` (the folder is created on first launch). Names may use
   letters, digits, `_` and `-` (max 31); other files are ignored. Songs are listed alphabetically, so
   `01_intro.nxs`, `02_theme.nxs` sets the order. At most 32 songs of 4096 events each.
2. Start NXHID KVM, connect the USB cable, pick a song with **Up/Down** and press **A**. **A** or **B** stops it.
   The screen is not redrawn while a song plays (redrawing takes milliseconds and would make the timing uneven).
3. Or from a computer, which only starts the song and is not needed afterwards:

```sh
python3 client/nxhid.py 192.168.1.50 songs            # list
python3 client/nxhid.py 192.168.1.50 play 2           # or: play kuon
python3 client/nxhid.py 192.168.1.50 play kuon --wait # show progress; Ctrl+C stops
python3 client/nxhid.py 192.168.1.50 playing
python3 client/nxhid.py 192.168.1.50 stop
```

A song file is text, one event per line: `<ms> <buttons:6> <lx:3> <ly:3> <rx:3> <ry:3>`, the same hex fields as
the `PAD` command. At `ms` (from the start of the song, never decreasing) the controller state becomes the
given one and stays until the next event. `#` starts a comment. End the song with an all-released event.

```text
0    000008 800 800 800 800   # A down
200  000000 800 800 800 800   # released
400  000000 800 f00 800 800   # stick up
600  000000 800 800 800 800
```

`client/ocarina_play_tab.py` shows how to generate one: `python3 ocarina_play_tab.py x --export kuon.nxs`
writes the whole song (or `--from-bar/--to-bar` part of it) as an `.nxs` file.

The song plays as its own sender, so it merges with a computer's or browser's input like any other sender and
keeps playing if they disconnect. Protocol: `SONGS` -> `SONGS <n>`; `SONG <i>` -> `SONG <i> <name>`; `PLAY <i>`
-> `OK`, `NONE` (no such song) or `FAIL` (cannot start: USB not ready, no controller in this mode, bad file);
`STOP`; `PLAYING` -> `PLAYING <i> <elapsed ms> <total ms>` (`PLAYING 0 0 0` when idle). Numbers are 1-based.

## Web UI

Open `http://<switch-ip>:8080/` **by IP address**. It has an on-screen Pro
Controller with drag sticks, keyboard capture (keys go to the keyboard, or are
mapped to controller buttons), a text box that types US-layout ASCII, and the
target's Caps Lock state.

- Physical gamepads use the browser Gamepad API, which most browsers only allow
  over HTTPS or on localhost; over plain LAN HTTP use the on-screen controls or
  keyboard mapping.
- Browsers keep some shortcuts (such as Ctrl+W) for themselves; send those with
  `nxhid.py press`.
- Anyone on the LAN can use the web UI and TCP port while the app runs. The
  WebSocket only accepts pages opened from the Switch's IP address, so other
  websites cannot drive it through your browser.

## Controller from the command line

```sh
python3 client/nxhid.py 192.168.1.50 pad a                 # tap A
python3 client/nxhid.py 192.168.1.50 pad zl+zr --hold 0.5
python3 client/nxhid.py 192.168.1.50 pad none --left=0,1 --hold 1   # left stick up for 1 s
python3 client/nxhid.py 192.168.1.50 release                # keys, buttons and sticks
```

Buttons: `a b x y l r zl zr minus plus home capture up down left right l3 r3`.
Stick axes run from -1 to 1 with positive Y up; write negative values as
`--left=-1,0`.

### Protocol additions

`PAD <buttons:6 hex> <lx> <ly> <rx> <ry>` sets this sender's controller state;
buttons use the Pro Controller report bits (mask `cf3fcf`) and sticks are 12-bit
(`800` centre, `100`-`f00` full range, larger Y is up). `MODE` answers
`MODE kvm|keyboard|controller`; `MODE kvm`, `MODE keyboard` or `MODE controller`
switches: the reply is `OK`, then every sender is disconnected while the target
re-detects USB, so reconnect and check `MODE` (an unknown name ends the session;
the current mode changes nothing). The web UI has the same switch as a menu.

Bulk text is typed by the Switch itself, so key timing does not depend on the
network: `TYPE <hex>` queues up to 45 characters (hex-encoded US-layout ASCII,
`0a` for Enter, `09` for Tab) and answers `OK`, or `FULL` when the 1024-step
queue lacks room (retry shortly). `PACE <hold_ms> <gap_ms>` sets how long each
key is held and the pause after it (1-1000 ms, default 20/20). A gap of `0`
types like [CivSwitch](https://github.com/Gezine/CivSwitch)'s Pico: each key
replaces the previous one with no release in between, released only before
the same key again and after the text; `PACE 32 0` is the Pico's own timing
(`nxhid.py text --pico`, or delay 0 in the web UI). `QUEUE` answers
`QUEUE <steps left>`; `QUEUE 0` means everything was typed. A `REPORT` sent
while text is still typing waits its turn, held like a typed key, so a final
Enter or Alt+Enter cannot land early. `RELEASE` stops typing and resets the
pace. `nxhid.py text` and the web UI's text box use this.
`RELEASE` releases keys and controller. The
browser speaks the same line protocol over a WebSocket at `/ws`, one command per
text frame.

## Send text

Replace `192.168.1.50` with your Switch IP. Text and `live` need a mode with a keyboard.

```sh
# Literal text.
python3 client/nxhid.py 192.168.1.50 text 'Hello!'

# File input.
python3 client/nxhid.py 192.168.1.50 text --file notes.txt

# Stream stdin as it arrives.
printf 'Hello\n' | python3 client/nxhid.py 192.168.1.50 text

# Avoid SmileBASIC auto-indent with ENTER,HOME,CTRL+DELETE at each newline.
python3 client/nxhid.py 192.168.1.50 text --delay 0.02 \
  --newline-sequence 'ENTER,HOME,CTRL+DELETE' < notes.txt
```

`--newline-sequence` replaces each newline with the sequence in order. Each step
is held for 50 ms, then released. `--delay` sets the pause after each text
character and sequence step, including the last step; the default is 0.02 seconds.
Without a sequence, a newline sends Enter. CRLF counts as one newline; blank
lines and trailing newlines also run the sequence.

Stdin streams before EOF and keeps the connection alive during pauses. Producers
must flush their output for immediate delivery. `--file -` also selects stdin.
Interactive terminals normally buffer input until Enter.

Text uses a **US keyboard layout** and supports printable ASCII, newlines, tabs,
and backspace. Caps Lock is compensated using the target's latest LED report.
Unsupported characters stop sending; already-streamed characters cannot be undone.

## Live input

```sh
python3 client/nxhid.py 192.168.1.50 live
```

Requires Tkinter. Type in the focused window; Escape stops forwarding and losing
focus releases keys. Live mode forwards physical key states, with lock state
controlled by the target. Run `python3 client/nxhid.py --help` for other commands.

On macOS, use Python with Tk 8.6 or newer. With Homebrew:

```sh
brew install python-tk@3.14
python3.14 client/nxhid.py 192.168.1.50 live
```

## Build

Install devkitPro's Switch toolchain (`devkitA64`, `libnx`, and Switch tools).
The default location is `/opt/devkitpro`; override `DEVKITPRO` if needed.

```sh
make -j4
make test
make package
```

The bundle is `dist/nxhid-kvm-0.4.0.zip`. Host tests require a C compiler and
local TCP socket access, but do not need the Switch SDK. On Windows,
`bash tools/wsl-build.sh [targets]` builds or tests inside WSL from a path
without spaces (set `DEVKITPRO` if it is not in `~/devkitpro-root/opt/devkitpro`).

## License

Licensed under the [MIT License](LICENSE).
