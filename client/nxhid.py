#!/usr/bin/env python3
"""Send US-layout keyboard reports and Pro Controller input to NXHID KVM over Wi-Fi."""

import argparse
import codecs
import os
from pathlib import Path
import queue
import select
import socket
import sys
import threading
import time

PORT = 24872
RELEASE = bytes(8)
HEARTBEAT_INTERVAL = 0.5
SEQUENCE_HOLD = 0.05
MODIFIERS = {
    "ctrl": 1, "control": 1, "ctrl_l": 1, "control_l": 1,
    "shift": 2, "shift_l": 2, "alt": 4, "alt_l": 4,
    "gui": 8, "win": 8, "win_l": 8, "cmd": 8, "meta_l": 8, "super_l": 8,
    "ctrl_r": 16, "control_r": 16, "shift_r": 32, "alt_r": 64,
    "meta_r": 128, "super_r": 128, "win_r": 128,
}
KEYS = {
    "enter": 40, "return": 40, "esc": 41, "escape": 41, "backspace": 42,
    "tab": 43, "space": 44, "minus": 45, "equal": 46, "bracketleft": 47,
    "bracketright": 48, "backslash": 49, "semicolon": 51, "apostrophe": 52,
    "quoteleft": 53, "comma": 54, "period": 55, "slash": 56,
    "capslock": 57, "caps_lock": 57, "printscreen": 70, "print": 70,
    "scrolllock": 71, "scroll_lock": 71, "pause": 72, "insert": 73,
    "home": 74, "pageup": 75, "prior": 75, "delete": 76,
    "end": 77, "pagedown": 78, "next": 78, "right": 79,
    "left": 80, "down": 81, "up": 82, "numlock": 83, "num_lock": 83,
    "kp_divide": 84, "kp_multiply": 85, "kp_subtract": 86, "kp_add": 87,
    "kp_enter": 88, "kp_0": 98, "kp_decimal": 99, "menu": 101, "app": 101,
    "kp_equal": 103, "iso_left_tab": 43,
}
KEYS.update({f"f{i}": 57+i for i in range(1, 13)})
KEYS.update({f"f{i}": 104+i-13 for i in range(13, 25)})
KEYS.update({f"kp_{i}": 88+i for i in range(1, 10)})
# Tk changes keypad keysyms with local Num Lock. Forward the same physical usage
# so the target's lock state decides whether it acts as a digit or navigation key.
KEYS.update({
    "kp_insert": 98, "kp_end": 89, "kp_down": 90, "kp_next": 91,
    "kp_left": 92, "kp_begin": 93, "kp_right": 94, "kp_home": 95,
    "kp_up": 96, "kp_prior": 97, "kp_delete": 99,
    "kp_page_up": 97, "kp_page_down": 91,
})
# Pro Controller button bits, as in the Switch app's include/pad.h.
PAD_BUTTONS = {
    "y": 1 << 0, "x": 1 << 1, "b": 1 << 2, "a": 1 << 3, "r": 1 << 6, "zr": 1 << 7,
    "minus": 1 << 8, "plus": 1 << 9, "rstick": 1 << 10, "r3": 1 << 10,
    "lstick": 1 << 11, "l3": 1 << 11, "home": 1 << 12, "capture": 1 << 13,
    "down": 1 << 16, "up": 1 << 17, "right": 1 << 18, "left": 1 << 19, "l": 1 << 22, "zl": 1 << 23,
}
STICK_CENTER, STICK_RANGE = 0x800, 0x700
PUNCTUATION = {
    " ": (0, 44), "-": (0, 45), "=": (0, 46), "[": (0, 47), "]": (0, 48),
    "\\": (0, 49), ";": (0, 51), "'": (0, 52), "`": (0, 53),
    ",": (0, 54), ".": (0, 55), "/": (0, 56),
    "\n": (0, 40), "\r": (0, 40), "\t": (0, 43), "\b": (0, 42),
}
# Shifted Tk keysyms still identify the physical key when Ctrl makes event.char
# a control character (for example, Ctrl+Shift+2 has keysym "at").
TK_SYMBOLS = {
    "exclam": "!", "quotedbl": '"', "numbersign": "#", "dollar": "$",
    "percent": "%", "ampersand": "&", "parenleft": "(", "parenright": ")",
    "asterisk": "*", "plus": "+", "colon": ":", "less": "<",
    "greater": ">", "question": "?", "at": "@", "asciicircum": "^",
    "underscore": "_", "braceleft": "{", "bar": "|", "braceright": "}",
    "asciitilde": "~", "grave": "`",
}
for unshifted, shifted in zip("1234567890-=[]\\;'`,./", '!@#$%^&*()_+{}|:"~<>?'):
    usage = 39 if unshifted == "0" else (29 + int(unshifted) if unshifted.isdigit() else PUNCTUATION[unshifted][1])
    PUNCTUATION[shifted] = (2, usage)


def character_key(char):
    if len(char) != 1:
        raise ValueError("Expected one character")
    if "a" <= char <= "z":
        return 0, ord(char) - ord("a") + 4
    if "A" <= char <= "Z":
        return 2, ord(char) - ord("A") + 4
    if char in "1234567890":
        return 0, 39 if char == "0" else 29 + int(char)
    if char in PUNCTUATION:
        return PUNCTUATION[char]
    raise ValueError(f"Unsupported character {char!r}; text mode supports US-layout ASCII")


def make_report(modifiers=0, keys=()):
    keys = sorted(set(keys))
    if not 0 <= modifiers <= 255 or any(not 4 <= key <= 0x73 for key in keys):
        raise ValueError("Invalid HID key or modifier")
    if len(keys) > 6:
        raise ValueError("A boot keyboard supports at most six non-modifier keys")
    return bytes([modifiers, 0] + keys + [0] * (6 - len(keys)))


def chord_report(chord):
    modifiers, keys = 0, []
    for part in chord.split("+"):
        name = part.strip().lower()
        if name in MODIFIERS:
            modifiers |= MODIFIERS[name]
        elif name in KEYS:
            keys.append(KEYS[name])
        else:
            extra, key = character_key(name)
            modifiers |= extra
            keys.append(key)
    return make_report(modifiers, keys)


def parse_sequence(value):
    reports = []
    for chord in value.split(","):
        try:
            reports.append(chord_report(chord))
        except ValueError as exc:
            raise argparse.ArgumentTypeError(f"Invalid sequence item {chord!r}: {exc}") from exc
    return tuple(reports)


def live_key(keysym, char):
    """Map a Tk event to physical modifiers and usage, ignoring local Caps Lock."""
    name = keysym.lower()
    if name in MODIFIERS:
        return MODIFIERS[name], 0
    if name in KEYS:
        return 0, KEYS[name]
    symbol = TK_SYMBOLS.get(name, keysym if len(keysym) == 1 else char)
    _, usage = character_key(symbol)
    return 0, usage


class Client:
    def __init__(self, host, port=PORT, timeout=2.0):
        self.host, self.port, self.timeout = host, port, timeout
        self.sock = self.reader = None

    def __enter__(self):
        try:
            self.sock = socket.create_connection((self.host, self.port), self.timeout)
            self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.reader = self.sock.makefile("rb")
            self.request("PING")
            return self
        except BaseException:
            self.close()
            raise

    def exchange(self, line):
        try:
            self.sock.sendall((line + "\n").encode("ascii"))
            response = self.reader.readline(128)
            if not response.endswith(b"\n"):
                raise ConnectionError("Switch closed the session or sent an incomplete response")
            return response
        except OSError:
            # A timed-out buffered reader cannot be reused. Closing the socket
            # also lets the server release keys instead of waiting for its watchdog.
            self.close()
            raise

    def request(self, line):
        response = self.exchange(line)
        if response != b"OK\n":
            raise ConnectionError("Switch closed/rejected the session. Check USB status, focus, and whether another sender is connected.")

    def leds(self):
        response = self.exchange("LEDS")
        if (len(response) != 8 or not response.startswith(b"LEDS ") or
                response[-1:] != b"\n" or
                any(c not in b"0123456789abcdefABCDEF" for c in response[5:7])):
            raise ConnectionError("Cannot read target keyboard LEDs; update the Switch app and check USB status.")
        value = int(response[5:7], 16)
        if value > 0x1f:
            raise ConnectionError("Invalid keyboard LED state from Switch")
        return value

    def songs(self):
        """Names of the songs on the Switch's SD card; the first is song 1."""
        response = self.exchange("SONGS")
        if not response.startswith(b"SONGS ") or not response[6:-1].isdigit():
            raise ConnectionError("Cannot read the song list; update the Switch app.")
        names = []
        for number in range(1, int(response[6:-1]) + 1):
            head = b"SONG %d " % number
            response = self.exchange("SONG %d" % number)
            if not response.startswith(head):
                raise ConnectionError("The song list changed while it was being read; try again.")
            names.append(response[len(head):-1].decode("ascii", "replace"))
        return names

    def play(self, number):
        """Starts song `number` (1-based) on the Switch itself; it keeps playing if this session ends."""
        response = self.exchange("PLAY %d" % number)
        if response == b"NONE\n":
            raise ValueError(f"There is no song {number}; 'songs' lists them")
        if response == b"FAIL\n":
            raise RuntimeError("The Switch could not start the song. Check that USB is connected, that the mode "
                               "has the controller and that the .nxs file is valid; its screen says which.")
        if response != b"OK\n":
            raise ConnectionError("Switch closed the session or sent an unexpected reply")

    def stop(self):
        self.request("STOP")

    def playing(self):
        """(song number, elapsed ms, total ms); song number 0 when nothing plays."""
        response = self.exchange("PLAYING").split()
        if len(response) != 4 or response[0] != b"PLAYING" or not all(part.isdigit() for part in response[1:]):
            raise ConnectionError("Cannot read the player state; update the Switch app.")
        return int(response[1]), int(response[2]), int(response[3])

    def report(self, report):
        if len(report) != 8:
            raise ValueError("A keyboard report must be eight bytes")
        self.request("REPORT " + report.hex())

    def close(self):
        reader, sock = self.reader, self.sock
        self.reader = self.sock = None
        try:
            if reader:
                reader.close()
        finally:
            if sock:
                sock.close()

    def __exit__(self, exc_type, _exc, _traceback):
        try:
            if self.sock:
                self.request("RELEASE")
        except (OSError, ValueError):
            if exc_type is None:
                raise
        finally:
            self.close()


def pad_buttons(spec):
    """Buttons joined by +, such as zl+zr, or none."""
    if spec.lower() == "none":
        return 0
    mask = 0
    for name in spec.lower().split("+"):
        if name not in PAD_BUTTONS:
            raise ValueError(f"Unknown controller button {name!r}; use none or {', '.join(sorted(PAD_BUTTONS))}")
        mask |= PAD_BUTTONS[name]
    return mask


def stick_position(value):
    """X,Y with each axis from -1 to 1; positive Y is up."""
    try:
        x, y = (float(part) for part in value.split(","))
    except ValueError:
        raise argparse.ArgumentTypeError("stick position must be X,Y, each between -1 and 1") from None
    if not (-1 <= x <= 1 and -1 <= y <= 1):
        raise argparse.ArgumentTypeError("stick axes must be between -1 and 1")
    return x, y


def pad_line(buttons=0, left=(0.0, 0.0), right=(0.0, 0.0)):
    def axis(value):
        return round(STICK_CENTER + value * STICK_RANGE)
    return "PAD %06x %03x %03x %03x %03x" % (buttons, axis(left[0]), axis(left[1]), axis(right[0]), axis(right[1]))


def song_number(client, value):
    """A song given as its number or as its name."""
    if value.isdigit():
        return int(value)
    names = client.songs()
    if value not in names:
        raise ValueError(f"No song named {value!r} on the Switch; it has: {', '.join(names) or 'none'}")
    return names.index(value) + 1


def clock(ms):
    return "%d:%02d" % divmod(ms // 1000, 60)


def wait_for_song(client, out=None):
    """Follows the song until it ends; Ctrl+C stops it. Polling doubles as the session heartbeat."""
    out = out or sys.stdout
    try:
        while True:
            number, elapsed, total = client.playing()
            if not number:
                break
            print(f"\rplaying {number}: {clock(elapsed)} / {clock(total)}", end="", file=out, flush=True)
            time.sleep(HEARTBEAT_INTERVAL)
    except KeyboardInterrupt:
        client.stop()
        raise
    finally:
        print(file=out)


def wait_with_heartbeat(client, seconds):
    deadline = time.monotonic() + seconds
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            return
        time.sleep(min(left, HEARTBEAT_INTERVAL))
        if time.monotonic() < deadline:
            client.request("PING")


def send_text(client, text, delay=0.02, newline_sequence=None):
    # Validate everything first, so unsupported Unicode never sends a partial string.
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    keys = [character_key(char) for char in text]
    for mod, key in keys:
        if key == 40 and newline_sequence is not None:
            for report in newline_sequence:
                client.report(report)
                wait_with_heartbeat(client, SEQUENCE_HOLD)
                client.report(RELEASE)
                wait_with_heartbeat(client, delay)
            continue
        # Caps Lock reverses Shift's effect on US-layout letters only. Query
        # before each letter so a long-running stdin stream follows host changes.
        if 4 <= key <= 29 and client.leds() & 0x02:
            mod ^= 0x02
        client.report(make_report(mod, [key]))
        client.report(RELEASE)
        wait_with_heartbeat(client, delay)


TYPE_CHUNK = 45     # Characters per TYPE line, the Switch's line limit.
TYPE_HOLD_MS = 20   # How long the Switch holds each typed key.
# CivSwitch's PicoSwitch: each key held 32 ms, replacing the last with no release
# in between ("hardware-tested values; do not lower without a timing test").
PICO_PACE = "PACE 32 0"


def type_text(client, text, delay=0.02, newline_sequence=None, pico=False):
    """Let the Switch type `text` itself, paced on the device rather than per network round trip."""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    for char in text:
        character_key(char)  # Validate everything first, so nothing partial is typed.
    client.request(PICO_PACE if pico else f"PACE {TYPE_HOLD_MS} {min(max(round(delay * 1000), 1), 1000)}")
    pieces = text.split("\n") if newline_sequence is not None else [text]
    for index, piece in enumerate(pieces):
        if index:
            # Queued behind the text on the Switch, so the sequence lands in order.
            for report in newline_sequence:
                client.report(report)
                wait_with_heartbeat(client, SEQUENCE_HOLD)
                client.report(RELEASE)
        for start in range(0, len(piece), TYPE_CHUNK):
            line = "TYPE " + piece[start:start + TYPE_CHUNK].encode("ascii").hex()
            response = client.exchange(line)
            while response == b"FULL\n":
                wait_with_heartbeat(client, 0.1)
                response = client.exchange(line)
            if response != b"OK\n":
                raise ConnectionError("Switch refused the text; check USB status and that it runs NXHID KVM 0.3+")
    # Exiting sends RELEASE, which would cancel whatever is still queued.
    while True:
        response = client.exchange("QUEUE")
        if response == b"QUEUE 0\n":
            return
        if not response.startswith(b"QUEUE "):
            raise ConnectionError("Switch stopped typing; check USB status")
        time.sleep(0.05)


def stream_text(client, stream, delay=0.02, newline_sequence=None):
    """Read available stdin bytes without blocking the sender's heartbeat loop."""
    incoming = queue.Queue(maxsize=256)
    stopped = threading.Event()
    fd = stream.fileno()
    decoder = codecs.getincrementaldecoder(stream.encoding or "utf-8")("strict")

    def publish(item):
        while not stopped.is_set():
            try:
                incoming.put(item, timeout=0.1)
                return True
            except queue.Full:
                pass
        return False

    def read_input():
        previous_cr = False

        def publish_text(text):
            nonlocal previous_cr
            for char in text:
                # Emit CR immediately, then swallow a following LF, even if the
                # pair arrives in separate pipe writes. Never wait for EOF here.
                if char == "\n" and previous_cr:
                    previous_cr = False
                    continue
                previous_cr = char == "\r"
                if not publish("\n" if previous_cr else char):
                    return False
            return True

        try:
            while not stopped.is_set():
                if os.name == "posix" and not select.select([fd], [], [], 0.1)[0]:
                    continue
                # A pipe read returns available bytes without waiting for a newline
                # or a full buffer. Avoid taking sys.stdin's buffered-reader lock:
                # this daemon may still be blocked when the process exits.
                data = os.read(fd, 4096)
                # Decode incrementally so a malformed byte cannot discard the
                # valid text that preceded it in the same read.
                for byte in data:
                    if not publish_text(decoder.decode(bytes((byte,)))):
                        return
                if not data:
                    if publish_text(decoder.decode(b"", final=True)):
                        publish(None)
                    return
        except (OSError, ValueError) as exc:
            publish(exc)

    thread = threading.Thread(target=read_input, daemon=True)
    thread.start()
    try:
        while True:
            try:
                item = incoming.get(timeout=HEARTBEAT_INTERVAL)
            except queue.Empty:
                client.request("PING")
                continue
            if item is None:
                return
            if isinstance(item, Exception):
                raise item
            send_text(client, item, delay, newline_sequence)
    finally:
        stopped.set()
        # POSIX readers can leave select promptly. Windows pipe reads may stay
        # blocked, so shutdown never waits indefinitely for the producer.
        thread.join(timeout=0.2)


def live(host, port):
    """Focused Tk window, with socket work kept off the GUI thread."""
    tk_help = ("Install python-tk@3.14 with Homebrew and run the client with python3.14."
               if sys.platform == "darwin" else
               "Install Python's Tk support (usually the python3-tk package).")
    try:
        import tkinter as tk
    except ImportError as exc:
        raise RuntimeError(f"Live mode needs Tkinter. {tk_help}") from exc

    # Apple's legacy Tk can create a window without drawing any of its widgets.
    # Check before creating the root so an unsupported runtime never opens it.
    if sys.platform == "darwin" and tk.TkVersion < 8.6:
        raise RuntimeError(f"Live mode needs Tk 8.6 or newer on macOS; this Python uses "
                           f"Tk {tk.TkVersion:g}, which can display an empty window. {tk_help}")

    try:
        root = tk.Tk()
    except tk.TclError as exc:
        raise RuntimeError(f"Cannot open the live keyboard window: {exc}") from exc
    root.title("NXHID — live keyboard")
    root.geometry("650x300")
    status = tk.StringVar(value="Connecting…")
    tk.Label(root, text="Wi-Fi → Switch → USB keyboard", font=("TkDefaultFont", 20)).pack(pady=24)
    tk.Label(root, text="Type while this window is focused. Escape stops the sender.\n"
                       "Switching windows releases all keys. US keyboard layout.", justify="center").pack(pady=10)
    tk.Label(root, textvariable=status, wraplength=600).pack(pady=20)
    outgoing, updates = queue.Queue(maxsize=256), queue.Queue()
    stop, connected = threading.Event(), threading.Event()
    held, pending_releases = {}, {}
    closing = False

    def worker():
        try:
            with Client(host, port) as client:
                connected.set()
                updates.put("Connected. Click here and type; Escape stops.")
                while not stop.is_set():
                    try:
                        report = outgoing.get(timeout=HEARTBEAT_INTERVAL)
                    except queue.Empty:
                        client.request("PING")
                    else:
                        if not stop.is_set():
                            client.report(report)
        except (OSError, ValueError) as exc:
            updates.put(f"Disconnected: {exc}")
        finally:
            connected.clear()
            stop.set()

    thread = threading.Thread(target=worker, daemon=True)
    thread.start()

    def enqueue(report):
        if not connected.is_set() or stop.is_set():
            return
        try:
            outgoing.put_nowait(report)
        except queue.Full:
            status.set("Sender fell behind; disconnecting and releasing keys.")
            stop.set()

    def current_report():
        modifiers, keys = 0, []
        for mod, usage in held.values():
            modifiers |= mod
            if usage:
                keys.append(usage)
        return make_report(modifiers, keys)

    def clear_keys(_event=None):
        for job in pending_releases.values():
            root.after_cancel(job)
        pending_releases.clear()
        held.clear()
        # Discard unsent keystrokes on focus loss; the next report releases everything.
        while True:
            try:
                outgoing.get_nowait()
            except queue.Empty:
                break
        enqueue(RELEASE)

    def close():
        nonlocal closing
        closing = True
        clear_keys()
        stop.set()
        status.set("Releasing keys and disconnecting…")

    def press(event):
        if event.keysym == "Escape":
            close()
            return "break"
        if not connected.is_set() or stop.is_set():
            return "break"
        if event.keycode in pending_releases:
            root.after_cancel(pending_releases.pop(event.keycode))
        if event.keycode in held:
            return "break"  # USB host generates repeat; don't duplicate local repeat events.
        try:
            item = live_key(event.keysym, event.char)
        except ValueError:
            return "break"
        held[event.keycode] = item
        try:
            enqueue(current_report())
        except ValueError as exc:
            held.pop(event.keycode, None)
            status.set(str(exc))
        return "break"

    def release(event):
        # X11 auto-repeat sends release/press pairs. Defer releases to the idle queue.
        def finish():
            pending_releases.pop(event.keycode, None)
            held.pop(event.keycode, None)
            enqueue(current_report())
        previous = pending_releases.pop(event.keycode, None)
        if previous:
            root.after_cancel(previous)
        pending_releases[event.keycode] = root.after_idle(finish)
        return "break"

    def refresh():
        while True:
            try:
                status.set(updates.get_nowait())
            except queue.Empty:
                break
        if closing and not thread.is_alive():
            root.destroy()
            return
        root.after(50, refresh)

    root.bind("<KeyPress>", press)
    root.bind("<KeyRelease>", release)
    root.bind("<FocusOut>", clear_keys)
    root.protocol("WM_DELETE_WINDOW", close)
    root.after(50, refresh)
    root.focus_set()
    try:
        root.mainloop()
    finally:
        stop.set()
        thread.join(timeout=5)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", help="Switch Wi-Fi IPv4 address shown in NXHID KVM")
    parser.add_argument("--port", type=int, default=PORT)
    commands = parser.add_subparsers(dest="command", required=True)
    text = commands.add_parser("text", help="Type US-layout ASCII text")
    text.add_argument("value", nargs="?", help="Text to send; streams stdin as it arrives when omitted without --file")
    text.add_argument("--file", type=Path, help="Read UTF-8 text file, or - for stdin (characters must be supported ASCII)")
    text.add_argument("--delay", type=float, default=0.02, help="Seconds after each character or newline sequence step (default 0.02)")
    text.add_argument("--newline-sequence", type=parse_sequence, metavar="CHORDS",
                      help='Replace each newline with a comma-separated key sequence, e.g. "ENTER,HOME,CTRL+DELETE"')
    text.add_argument("--pico", action="store_true",
                      help="Type like CivSwitch's Pico: 32 ms per key, no release between different keys "
                           "(overrides --delay; needs a value or --file)")
    press = commands.add_parser("press", help="Press a chord, such as ctrl+alt+delete")
    press.add_argument("chord")
    press.add_argument("--hold", type=float, default=SEQUENCE_HOLD, help="Seconds to hold the chord (default 0.05)")
    pad = commands.add_parser("pad", help="Press Pro Controller buttons and hold sticks, such as zl+zr")
    pad.add_argument("buttons", help="Buttons joined by +, or none: " + ", ".join(sorted(PAD_BUTTONS)))
    pad.add_argument("--left", type=stick_position, default=(0.0, 0.0), metavar="X,Y",
                     help="Left stick, each axis -1..1, positive Y up; write --left=-1,0 for negative X")
    pad.add_argument("--right", type=stick_position, default=(0.0, 0.0), metavar="X,Y", help="Right stick, as --left")
    pad.add_argument("--hold", type=float, default=0.1, help="Seconds to hold (default 0.1)")
    commands.add_parser("songs", help="List the songs stored on the Switch's SD card")
    play = commands.add_parser("play", help="Play a stored song on the Switch itself (no Wi-Fi timing involved)")
    play.add_argument("song", help="Song number or name, as listed by 'songs'")
    play.add_argument("--wait", action="store_true", help="Stay connected and show progress until it ends; Ctrl+C stops it")
    commands.add_parser("stop", help="Stop the song that is playing")
    commands.add_parser("playing", help="Show which song plays and how far it is")
    commands.add_parser("live", help="Forward keys typed into a focused desktop window (requires Tk)")
    commands.add_parser("release", help="Release all keys, buttons and sticks")
    args = parser.parse_args(argv)
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    try:
        if args.command == "text":
            value = None
            if args.value is not None and args.file is not None:
                parser.error("text accepts either a value or --file, not both")
            if not 0 <= args.delay <= 60:
                parser.error("delay must be between 0 and 60 seconds")
            if args.file is not None and args.file != Path("-"):
                value = args.file.read_text(encoding="utf-8")
            elif args.value is not None:
                value = args.value
            if args.pico and value is None:
                parser.error("--pico needs the text as a value or --file, not streamed stdin")
            if value is not None:
                for char in value:
                    character_key(char)
        if args.command == "press":
            report = chord_report(args.chord)
            if not 0 <= args.hold <= 60:
                parser.error("hold must be between 0 and 60 seconds")
        if args.command == "pad":
            buttons = pad_buttons(args.buttons)
            if not 0 <= args.hold <= 60:
                parser.error("hold must be between 0 and 60 seconds")
        if args.command == "live":
            live(args.host, args.port)
        else:
            with Client(args.host, args.port) as client:
                if args.command == "text":
                    if value is None:
                        stream_text(client, sys.stdin, args.delay, args.newline_sequence)
                    else:
                        type_text(client, value, args.delay, args.newline_sequence, args.pico)
                elif args.command == "press":
                    client.report(report)
                    wait_with_heartbeat(client, args.hold)
                    client.report(RELEASE)
                elif args.command == "pad":
                    client.request(pad_line(buttons, args.left, args.right))
                    wait_with_heartbeat(client, args.hold)
                    client.request(pad_line())
                elif args.command == "songs":
                    for number, name in enumerate(client.songs(), 1):
                        print(f"{number:3d}  {name}")
                elif args.command == "play":
                    client.play(song_number(client, args.song))
                    if args.wait:
                        wait_for_song(client)
                elif args.command == "stop":
                    client.stop()
                elif args.command == "playing":
                    number, elapsed, total = client.playing()
                    print("nothing is playing" if not number else f"song {number}: {clock(elapsed)} / {clock(total)}")
                else:
                    client.request("RELEASE")
        return 0
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"nxhid: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
