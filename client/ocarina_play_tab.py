#!/usr/bin/env python3
"""Play 久遠 (Eternity - Memory of Lightwaves, FFX-2) on the Ocarina of Time (Switch 2) ocarina via NXHID KVM.

The melody here is transcribed from the John Oeth guitar tab (capo 1, written in A = sounding Bb),
not from the piano score. Put this file next to nxhid.py, then:
    py ocarina_play_tab.py 192.168.83.165 --dry-run                  # print the plan, no connection
    py ocarina_play_tab.py 192.168.83.165 --scale                    # calibration: the 17 playable notes
    py ocarina_play_tab.py 192.168.83.165 --from-bar 17 --to-bar 32  # the 16-bar main theme only
    py ocarina_play_tab.py 192.168.83.165                            # whole song (85 bars, about 2 min)

To play WITHOUT the computer (no Wi-Fi timing at all), export the song to a file the Switch plays itself:
    py ocarina_play_tab.py x --export kuon.nxs                       # whole song -> kuon.nxs
    py ocarina_play_tab.py x --export kuon_theme.nxs --from-bar 17 --to-bar 32
Copy the .nxs files to sdmc:/switch/nxhid-kvm/songs/ on the Switch SD card, start NXHID KVM, pick the
song with Up/Down and press A (or: py nxhid.py <ip> play kuon). The host argument is ignored when exporting.

In the game: take the ocarina out (D-pad Left) so you are in free play, close the NXHID
web page (or press B on the Lite to drop other senders), and keep the mode on Controller only.

Bar numbers for --from-bar / --to-bar are PLAY-ORDER bars (the repeats are unrolled).
A "--dry-run" prints which tab bar each play bar comes from.
"""

import argparse
from pathlib import Path
import re
import sys
import time
from fractions import Fraction

from nxhid import Client, PAD_BUTTONS, PORT, pad_line

HEARTBEAT = 0.4  # seconds of silence before a PING (nxhid.py uses 0.5)

# Semitones above L (D5) -> (note button, modifier).
# Modifier: None, ("dpad", "up"/"down") = +/-1 semitone, ("stick", +1/-1) = +/-2 semitones.
FINGERING = {
    -2: ("l", ("stick", -1)),     # C5
    -1: ("l", ("dpad", "down")),  # C#5
    0: ("l", None),               # D5
    1: ("l", ("dpad", "up")),     # Eb5
    2: ("l", ("stick", +1)),      # E5
    3: ("r", None),               # F5
    4: ("r", ("dpad", "up")),     # F#5
    5: ("a", ("stick", -1)),      # G5
    6: ("a", ("dpad", "down")),   # G#5
    7: ("a", None),               # A5
    8: ("a", ("dpad", "up")),     # Bb5
    9: ("y", None),               # B5
    10: ("y", ("dpad", "up")),    # C6
    11: ("x", ("dpad", "down")),  # C#6
    12: ("x", None),              # D6
    13: ("x", ("dpad", "up")),    # Eb6
    14: ("x", ("stick", +1)),     # E6
}
NAMES = ["C5", "C#5", "D5", "Eb5", "E5", "F5", "F#5", "G5", "G#5", "A5", "Bb5",
         "B5", "C6", "C#6", "D6", "Eb6", "E6"]
LOW, HIGH = min(FINGERING), max(FINGERING)

# ---------------------------------------------------------------------------
# The score: numbered notation, 1=Bb, 6/8 written as 3 "beats" per bar (1 beat = 2 eighth notes,
# quarter-equivalent = 120 per minute, which is the tab's dotted quarter = 80).
# Token = note:beats.  ' = octave up, , = octave down, # = sharp, 0 = rest.
# A trailing ~ on the beats means "tied to the next note" (same pitch, merged into one long note).
# Beats may be written as .5, 1.5, .25 or 1/3.
# The numbers are the tab's WRITTEN octave (middle 1 = A4 written = Bb4 sounding), the same
# convention as piano numbered notation, so they line up with the old script's MID1_TO_L.
# Only the top line of the guitar arrangement is kept (the ocarina can only play one note).
# ---------------------------------------------------------------------------
DEGREE = [0, 2, 4, 5, 7, 9, 11]   # semitones above the middle-octave 1 (Bb4)
MID1_TO_L = -4                    # L (D5) is 4 semitones above Bb4

BARS = {  # keys are the bar numbers printed in the guitar tab
    # --- intro: tied long notes + the E-E-B pickup figure -------------------------------------
    1: "5:2 5:.5 2:.5~", 2: "2:2 5:.5 3:.5~", 3: "3:2 5:.5 2:.5~", 4: "2:2 5:.5 1:.5~",
    5: "1:2 5:.5 2:.5~", 6: "2:2 5:.5 3:.5~", 7: "3:2 5:.5 2:.5~", 8: "2:2 5:.5 1:.5~",
    # --- main theme ---------------------------------------------------------------------------
    9: "1':1 7:.5 5:1.5", 10: "1':1 7:.5 5:1 4:.5", 11: "3:1 7:.5 7:1.5~", 12: "7:3",
    13: "1':1 7:.5 5:1.5", 14: "1':1 7:.5 5:1 4:.5", 15: "3:1 2':.5 2':1.5", 16: "2':1 3':.5 1':1.5",
    17: "1':1 7:.5 5:1.5", 18: "1':1 7:.5 5:1 4:.5", 19: "3:1 7:.5 7:1 6:.5", 20: "7:3",
    21: "1':1 7:.5 5:1.5", 22: "1':1 7:.5 5:1 4':.5", 23: "3':1 4':.5 5':1 3':.5", 24: "2':1 3':.5 1':1.5",
    # --- intro figure again (bar 32 ends the "To Coda" section) ----------------------------------
    25: "0:2 5:.5 2:.5~", 26: "2:2 5:.5 3:.5~", 27: "3:2 5:.5 2:.5~", 28: "2:2 5:.5 1:.5~",
    29: "1:2 5:.5 2:.5~", 30: "2:2 5:.5 3:.5~", 31: "3:2 5:.5 2:.5~", 32: "2:2 5:.5 1:.5",
    # --- bridge -------------------------------------------------------------------------------
    33: "5:1 5:1.5 6:.5", 34: "5:3", 35: "0:2.5 3:.25 4:.25", 36: "5:1.5 4:1 3:.5",
    37: "2:1 3:.5 3:1.5", 38: "2:.5 7,:.5 1:.5 6,:.5 7,:.5 5,:.5", 39: "2:1 5:.5 3:1.5",
    40: "2:1.5 1:.5 2:.5 1:.5",
    # --- arpeggio part (the guitar plays broken chords; the top note of each is kept) ---------
    41: "2:1 3:2", 42: "3,:.5 4,:.5 7,:.5 3,:.5 4,:.5 6,:.5",
    43: "3,,:.5 7,,:.5 3,:.5 #4,:.5 5,:.5 5:.5", 44: "#4,:.5 5,:.5 1:.5 #4,:.5 5,:.5 5:.5",
    45: "5:1 6:2", 46: "1,:.5 4,:.5 1:.5 4,:.5 1:.5 2:.5", 47: "6:1 7:.5 7:1 7:.5",
    48: "7:1 1':.5 2':1 5:.5~",
    # --- rising run (D.S. al Coda after bar 50); the 24th-fret harmonic is played as E6 -------
    49: "5:3", 50: "2:1/3 5:1/3 2':1/3 5:1/3 2':1/3 5':1/3 5':1",
    # --- Coda (harmonics in the tab; the last triplet group and the final chord become E6) ----
    51: "6,,:.5 3,:.5 6,:.5 7,:.5 1:.5 2:.5", 52: "5:1 1':1/3 7:1/3 2':1/3 5':1", 53: "5':3",
}
assert sorted(BARS) == list(range(1, 54))

OCTAVE_COST = 0.2  # small penalty (in semitones) per octave a note is moved away from the tab's octave


def build_order(intro_repeats):
    """Tab bars in the order they are played: 1-4, 5-8 x3, 9-50, D.S. back to 9-32, then Coda 51-53."""
    return ([1, 2, 3, 4] + [5, 6, 7, 8] * intro_repeats + list(range(9, 51))
            + list(range(9, 33)) + [51, 52, 53])


def parse_pitch(token):
    """'#2'' -> semitones above the middle-octave 1 (Bb4)."""
    shift = 0
    if token[0] == "#":
        shift, token = 1, token[1:]
    elif token[0] == "b":
        shift, token = -1, token[1:]
    degree = int(token[0])
    if not 1 <= degree <= 7:
        raise ValueError(f"bad note {token!r}")
    octave = token[1:].count("'") - token[1:].count(",")
    return DEGREE[degree - 1] + shift + 12 * octave


def place_octaves(raw_pitches, weights):
    """Choose the octave of every note so the line stays inside C5..E6 and keeps the tab's contour.

    Each note may sit in any octave that fits the ocarina. The search (Viterbi) minimises how much
    every interval between neighbouring notes differs from the interval written in the tab, plus a
    tiny OCTAVE_COST for leaving the tab's own octave. A whole phrase moved by an octave costs
    almost nothing, a single note folded out of place costs a lot. An interval that is crossed by a
    rest of a beat or more counts only a quarter as much (weights), because it is heard less as a leap.
    """
    options = []
    for p in raw_pitches:
        options.append([p + 12 * k for k in range(-8, 9) if LOW <= p + 12 * k <= HIGH])
    node = [{c: OCTAVE_COST * abs(c - p) / 12 for c in opts} for p, opts in zip(raw_pitches, options)]
    total, back = [dict(node[0])], [{}]
    for i in range(1, len(raw_pitches)):
        want = raw_pitches[i] - raw_pitches[i - 1]
        w = weights[i]
        total.append({})
        back.append({})
        for c in options[i]:
            prev = min(total[i - 1], key=lambda q: total[i - 1][q] + w * abs((c - q) - want))
            total[i][c] = total[i - 1][prev] + w * abs((c - prev) - want) + node[i][c]
            back[i][c] = prev
    path = [min(total[-1], key=total[-1].get)]
    for i in range(len(raw_pitches) - 1, 0, -1):
        path.append(back[i][path[-1]])
    return path[::-1]


def parse_song(transpose, intro_repeats):
    """Return notes as (pitch, start_beat, beats, token, moved, play_bar), bar problems and the order."""
    order = build_order(intro_repeats)
    raw, problems = [], []
    for number, tab_bar in enumerate(order, 1):
        start = Fraction(3 * (number - 1))
        offset = Fraction(0)
        for item in BARS[tab_bar].split():
            token, length = item.split(":")
            tie = length.endswith("~")
            length = Fraction(length.rstrip("~"))
            if token != "0":
                raw.append({"semi": parse_pitch(token), "start": start + offset, "len": length,
                            "token": token, "tie": tie, "bar": number})
            offset += length
        if offset != 3:
            problems.append((tab_bar, offset))
    merged = []
    for n in raw:  # a tied note (same pitch, starts right where the last one ends) becomes one long note
        last = merged[-1] if merged else None
        if last and last["tie"] and last["semi"] == n["semi"] and last["start"] + last["len"] == n["start"]:
            last["len"] += n["len"]
            last["tie"] = n["tie"]
        else:
            merged.append(n)
    base = [n["semi"] + MID1_TO_L + transpose for n in merged]
    weights = [1.0] + [0.25 if b["start"] - (a["start"] + a["len"]) >= 1 else 1.0
                       for a, b in zip(merged, merged[1:])]
    placed = place_octaves(base, weights)
    notes = [(p, n["start"], n["len"], n["token"], p != b, n["bar"])
             for n, b, p in zip(merged, base, placed)]
    return notes, problems, order


def scale_notes():
    return [(p, Fraction(i), Fraction(3, 5), NAMES[p - LOW], False, 0) for i, p in enumerate(range(LOW, HIGH + 1))]


def pad_state(button, modifier):
    """Return (button mask, left stick) for a note and its modifier."""
    mask, stick = (PAD_BUTTONS[button] if button else 0), (0.0, 0.0)
    if modifier:
        kind, value = modifier
        if kind == "dpad":
            mask |= PAD_BUTTONS[value]
        else:
            stick = (0.0, float(value))
    return mask, stick


def build_events(notes, bpm, lead, gap):
    """Timeline of (seconds, pad line, label). Modifier first, then note, then release."""
    beat = 60.0 / bpm
    events = []
    for pitch, start, beats, token, _, _ in notes:
        button, modifier = FINGERING[pitch]
        t_on = float(start) * beat
        length = float(beats) * beat
        gap_here = min(gap, 0.4 * length)          # short notes get a shorter release gap
        lead_here = min(lead, gap_here / 2)
        t_off = max(t_on + length - gap_here, t_on + 0.03)
        mod_mask, stick = pad_state(None, modifier)
        note_mask, _ = pad_state(button, modifier)
        label = f"{token:>8} {NAMES[pitch - LOW]:>4}"
        if modifier:
            events.append((t_on - lead_here, pad_line(mod_mask, left=stick), label + " mod"))
        events.append((t_on, pad_line(note_mask, left=stick), label + " on"))
        events.append((t_off, pad_line(), label + " off"))
    return sorted(events, key=lambda e: e[0])


SONG_MAX_EVENTS = 4096  # SONG_MAX_EVENTS in the Switch app


def export_song(events, path):
    """Write the timeline as an .nxs song for the Switch to play on its own.

    One line per event: '<ms> <buttons> <lx> <ly> <rx> <ry>' (the fields of a PAD line), times counted from
    the first event. Returns the song length in seconds.
    """
    path = Path(path)
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,31}\.nxs", path.name):
        raise ValueError(f"{path.name!r}: the Switch only lists names of letters, digits, _ and -, "
                         "at most 31 characters, ending in .nxs")
    events = list(events)
    if events[-1][1] != pad_line():  # The song must end with everything released.
        events.append((events[-1][0] + 0.05, pad_line(), "final release"))
    if len(events) > SONG_MAX_EVENTS:
        raise ValueError(f"{len(events)} events; the Switch plays at most {SONG_MAX_EVENTS} per song "
                         "(export fewer bars with --from-bar/--to-bar)")
    origin = events[0][0]
    out = ["# NXHID KVM song: <ms> <buttons> <lx> <ly> <rx> <ry>, played by the Switch itself"]
    out += [f"{round((t - origin) * 1000)} {line[4:]}  # {label.strip()}" for t, line, label in events]
    path.write_text("\n".join(out) + "\n", encoding="utf-8")
    return (events[-1][0] - origin)


def describe(notes, per_note, order=None):
    """Print one line per bar (or per note for the short calibration list)."""
    if per_note:
        for pitch, start, beats, token, _, _ in notes:
            button, modifier = FINGERING[pitch]
            mod = ""
            if modifier:
                kind, value = modifier
                if kind == "stick":
                    value = "up" if value > 0 else "down"
                mod = f" + {kind} {value}"
            print(f"beat {float(start):5.2f}  {token:>4} -> {NAMES[pitch - LOW]:>4}  {button.upper()}{mod}")
        return
    bars = {}
    for pitch, _, _, token, moved, number in notes:
        bars.setdefault(number, []).append(NAMES[pitch - LOW] + ("*" if moved else ""))
    for number, names in bars.items():
        tab = f" (tab {order[number - 1]})" if order else ""
        print(f"bar {number:3d}{tab}: " + " ".join(names))
    print("* = played in a different octave than the tab, to fit C5..E6")


def play(client, events, countdown):
    stats_rtt, stats_late = [], []
    last = [time.monotonic()]

    def request(line):
        t0 = time.monotonic()
        client.request(line)
        last[0] = time.monotonic()
        return last[0] - t0

    for n in range(int(countdown), 0, -1):
        print(f"starting in {n}...", flush=True)
        end = time.monotonic() + 1.0
        while time.monotonic() < end:  # keep the session alive while counting down
            request("PING")
            time.sleep(min(0.2, max(0.0, end - time.monotonic())))
    origin = time.monotonic() + 0.5 + max(0.0, -events[0][0])
    try:
        for t, line, label in events:
            target = origin + t
            while True:
                now = time.monotonic()
                left = target - now
                if left <= 0:
                    break
                idle = now - last[0]
                if idle >= HEARTBEAT and left > 0.1:
                    stats_rtt.append(request("PING"))
                    continue
                time.sleep(max(0.0, min(left - 0.002, HEARTBEAT - idle)))
            stats_late.append(time.monotonic() - target)
            stats_rtt.append(request(line))
    finally:
        try:
            request(pad_line())
        except (OSError, ConnectionError, AttributeError):
            pass  # session already closed; nothing left to release
    return stats_rtt, stats_late


def report(rtt, late):
    ms = lambda v: v * 1000
    print("\n--- timing (measured on this PC) ---")
    print(f"requests: {len(rtt)}  round trip avg {ms(sum(rtt) / len(rtt)):.1f} ms, max {ms(max(rtt)):.1f} ms")
    print(f"send lateness avg {ms(sum(late) / len(late)):.1f} ms, max {ms(max(late)):.1f} ms, "
          f">30 ms: {sum(1 for v in late if v > 0.03)}/{len(late)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="Switch IP shown by NXHID KVM")
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--bpm", type=float, default=120, help="beats per minute, 1 beat = 2 eighths (tab: 120)")
    ap.add_argument("--transpose", type=int, default=-1,
                    help="semitones to shift the score (default -1: plays the tab's written A major, best fit)")
    ap.add_argument("--intro-repeats", type=int, default=3,
                    help="how many times tab bars 5-8 are played (the tab says x3)")
    ap.add_argument("--from-bar", type=int, default=1, help="first play-order bar to play")
    ap.add_argument("--to-bar", type=int, default=0, help="last play-order bar to play (default: the end)")
    ap.add_argument("--lead", type=float, default=0.03, help="seconds the modifier is held before the note")
    ap.add_argument("--gap", type=float, default=0.05, help="seconds of silence at the end of each note")
    ap.add_argument("--export", metavar="FILE.nxs",
                    help="write the song as a file for the Switch to play by itself, instead of sending it over Wi-Fi")
    ap.add_argument("--scale", action="store_true", help="play the 17 playable notes upward instead")
    ap.add_argument("--dry-run", action="store_true", help="print the plan, do not connect")
    ap.add_argument("--countdown", type=int, default=3)
    args = ap.parse_args()
    if not 0 < args.lead < args.gap:
        ap.error("need 0 < lead < gap")
    if args.intro_repeats < 1:
        ap.error("need --intro-repeats >= 1")

    order = None
    if args.scale:
        notes = scale_notes()
    else:
        notes, problems, order = parse_song(args.transpose, args.intro_repeats)
        if problems:
            print("score check: bars with the wrong length:", [(b, float(n)) for b, n in problems])
            return 1
        last_bar = len(order)
        to_bar = args.to_bar or last_bar
        if not 1 <= args.from_bar <= to_bar <= last_bar:
            ap.error(f"need 1 <= from-bar <= to-bar <= {last_bar}")
        first = Fraction(3 * (args.from_bar - 1))
        notes = [(p, s - first, d, t, m, b) for p, s, d, t, m, b in notes if args.from_bar <= b <= to_bar]
        if not notes:
            print("no notes in that bar range")
            return 1
        moved = sum(1 for n in notes if n[4])
        print(f"{len(order)} bars in play order, {len(notes)} notes selected, "
              f"{moved} in a different octave than the tab")
    describe(notes, per_note=args.scale, order=order)
    events = build_events(notes, args.bpm, args.lead, args.gap)
    if args.export:
        try:
            seconds = export_song(events, args.export)
        except ValueError as exc:
            print(f"export: {exc}", file=sys.stderr)
            return 1
        print(f"wrote {args.export}: {len(events)} events, {seconds:.1f} s. "
              "Copy it to sdmc:/switch/nxhid-kvm/songs/ on the Switch.")
        return 0
    if args.dry_run:
        return 0
    try:
        with Client(args.host, args.port) as client:
            rtt, late = play(client, events, args.countdown)
    except (OSError, ConnectionError) as exc:
        print(f"connection problem: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
    report(rtt, late)
    return 0


if __name__ == "__main__":
    sys.exit(main())
