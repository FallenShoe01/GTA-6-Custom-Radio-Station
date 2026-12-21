"""Reads a radio.log after you played and lists what looks wrong.

    python tools/check_log.py path/to/radio.log     (all its sessions; --last for the newest only)

Exit code: 0 = nothing wrong found, 1 = problems, 2 = no log.
"""
import argparse, collections, re, sys

LINE = re.compile(r"\[(\d\d):(\d\d):(\d\d)\] (.*)")
SKIP = re.compile(r"custom-radio: (next|previous) track(?: \((.*)\))?$")
CAR = re.compile(r"custom-radio: game radio station ([0-9A-F]{8})(?: = (?:your station )?(.*?))? \(wheel current")
RADIO = re.compile(r"radios: radio object \w+: on.*\(station ([0-9A-F]{8})\)")
SONG = re.compile(r"custom-radio: \[")
CARD = re.compile(r"card: \[(.*?)\] (.*) \((.*?)\)$")
ERROR = re.compile(r"crash|exception|\bfailed\b|could not|couldn't|is gone for good|\bstall", re.I)
LATE = re.compile(r"sound came (\d+) ms late")
ANSWER_S = 6          # how long a skip's song may take


class Session:
    def __init__(self, start):
        self.start = self.end = start
        self.days = 0
        self.lines = []       # (seconds, text)

    def add(self, t, text):
        t += self.days * 86400
        if self.lines and t < self.lines[-1][0] - 43200:   # past midnight
            self.days += 1
            t += 86400
        self.lines.append((t, text))


def clock(t):
    t %= 86400
    return f"{t // 3600:02}:{t // 60 % 60:02}:{t % 60:02}"


def read(text):
    sessions = []
    for raw in text.splitlines():
        m = LINE.match(raw)
        if not m:
            continue
        t = int(m[1]) * 3600 + int(m[2]) * 60 + int(m[3])
        if not sessions or m[4] == "custom-radio: session started":
            sessions.append(Session(t))
        sessions[-1].add(t, m[4])
    return sessions


def check(s):
    """(problems, notes) of a session."""
    names = {}                # station hash -> name
    for _, x in s.lines:
        if (m := CAR.match(x)) and m[2]:
            names[m[1]] = re.sub(r" \(no songs: plays as Custom\)$", "", m[2])
    wrong, silent, late, errors = [], [], [], collections.Counter()
    where = None              # what the radio you use is on: car or speaker
    foot = False
    skips = cards = switches = 0
    card_format = any(CARD.match(x) for _, x in s.lines) or any(
        (m := SKIP.match(x)) and m[2] and m[2] != "your station" for _, x in s.lines)
    missing = []
    for i, (t, x) in enumerate(s.lines):
        if x.startswith("radio HUD: speaker enter"):
            foot = True
        elif x.startswith("radio HUD: car enter"):
            foot = False
        if m := CAR.match(x):
            if m[1] != "00000000":
                where = names.get(m[1], "a game station")
                if m[2]:
                    switches += 1
                    soon = [y for u, y in s.lines[i + 1:] if u - t <= 20]
                    moved = next((k for k, y in enumerate(soon) if CAR.match(y) or "car radio off" in y), None)
                    if card_format and moved is None and not any(
                            (c := CARD.match(y)) and c[1] == where for y in soon) and s.lines[-1][0] - t > 20:
                        missing.append((t, where))
        elif (m := RADIO.match(x)) and m[1] != "00000000":
            if foot:
                where = names.get(m[1], "a game station")
        elif m := SKIP.match(x):
            skips += 1
            if m[2] is None or m[2] == "Custom":
                target = "Custom"
            elif m[2] == "your station":          # older logs: no name
                target = None
            else:
                target = m[2].removeprefix("your station ")
            if target == "Custom" and where not in (None, "Custom", "a game station"):
                wrong.append((t, where, target))
            elif target and target != "Custom" and where not in (None, "a game station", target):
                wrong.append((t, where, target))
            answered = any(SONG.match(y) for u, y in s.lines[i + 1:] if u - t <= ANSWER_S)
            if not answered and s.lines[-1][0] - t > ANSWER_S:
                silent.append((t, where))
        elif CARD.match(x):
            cards += 1
        elif m := LATE.search(x):
            late.append((t, int(m[1])))
        elif ERROR.search(x) and not SONG.match(x) and not x.startswith(("media:", "cover:", "level:", "lyrics:")):
            errors[re.sub(r"\b[0-9A-Fa-f]{6,}\b|\d+", "#", x)[:150]] += 1
    problems, notes = [], []

    def times(rows):
        shown = ", ".join(clock(r[0]) for r in rows[:6])
        return shown + (f" and {len(rows) - 6} more" if len(rows) > 6 else "")

    if wrong:
        pairs = collections.Counter((w, g) for _, w, g in wrong)
        for (w, g), n in pairs.most_common():
            problems.append(f"{n} skip(s) went to {g} while the radio was on {w}: "
                            f"{times([r for r in wrong if r[1:] == (w, g)])}")
    if silent:
        problems.append(f"{len(silent)} skip(s) changed no song within {ANSWER_S} s: {times(silent)}")
    if missing:
        problems.append(f"{len(missing)} station switch(es) with no Now Playing card: {times(missing)}")
    for text, n in errors.most_common(8):
        problems.append(f"{n}x {text}")
    if late:
        (problems if max(ms for _, ms in late) >= 1000 else notes).append(
            f"sound came late {len(late)} time(s), at most {max(ms for _, ms in late)} ms: {times(late)}")
    if not card_format:
        notes.append("this build did not log the Now Playing card, so it was not checked")
    notes.insert(0, f"{skips} skips, {switches} switches to your stations or Custom, {cards} cards")
    return problems, notes


def report(sessions):
    bad = 0
    for s in sessions:
        problems, notes = check(s)
        print(f"Session {clock(s.lines[0][0])} to {clock(s.lines[-1][0])}: "
              + (f"{len(problems)} problem(s)" if problems else "nothing wrong found"))
        for p in problems:
            print("  PROBLEM  " + p)
        for n in notes:
            print("  note     " + n)
        bad += len(problems)
    return bad


def self_test():
    head = """[23:59:50] custom-radio: session started
[23:59:51] custom-radio: game radio station AAAAAAAA = your station Spotify (wheel current=clone: 0)
[23:59:52] card: [Spotify] One - A (station)
"""
    good = head + """[00:00:10] custom-radio: next track (your station Spotify)
[00:00:11] custom-radio: [Spotify] A - Two
[00:00:11] card: [Spotify] Two - A (skip)
[00:00:40] custom-radio: music stops
"""
    cases = {
        "a good session": (good, None),
        "a skip that went to Custom": (good + """[00:01:00] radio HUD: speaker enter, quick-select shown
[00:01:01] radios: radio object 000200036B25E613: on (station AAAAAAAA)
[00:01:02] custom-radio: next track (Custom)
[00:01:03] custom-radio: [Local Music] B - Three
""", "went to Custom while the radio was on Spotify"),
        "the same in an older log": (good + "[00:01:02] custom-radio: next track\n[00:01:03] custom-radio: [Local Music] B\n",
                                     "went to Custom while the radio was on Spotify"),
        "a skip that did nothing": (good + "[00:01:00] custom-radio: next track (your station Spotify)\n[00:01:30] bar: hidden\n",
                                    "changed no song"),
        "a switch without a card": (good + "[00:01:00] custom-radio: game radio station F60CF1EA = Custom (wheel current=clone: 1)\n"
                                    "[00:01:40] bar: hidden\n", "no Now Playing card"),
        "very late sound": (good + "[00:01:00] custom-radio: the song's sound came 2500 ms late (its download)\n", "sound came late"),
    }
    failed = 0
    for name, (text, want) in cases.items():
        sessions = read(text)
        found = check(sessions[0])[0]
        ok = len(sessions) == 1 and (any(want in p for p in found) if want else not found)
        if not ok:
            print(f"FAIL: {name}: found {found}, wanted {want}")
        failed += not ok
    print("FAIL log checker" if failed else f"PASS log checker: {len(cases)} cases")
    return failed


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("log", nargs="?")
    a.add_argument("--last", action="store_true", help="only the newest session")
    a.add_argument("--self-test", action="store_true")
    o = a.parse_args()
    sys.stdout.reconfigure(errors="replace")
    if o.self_test:
        return 1 if self_test() else 0
    if not o.log:
        a.error("which radio.log?")
    try:
        with open(o.log, encoding="utf-8", errors="replace") as f:
            sessions = read(f.read())
    except OSError as e:
        print(e)
        return 2
    if not sessions:
        print("no session in this log")
        return 2
    return 1 if report(sessions[-1:] if o.last else sessions) else 0


if __name__ == "__main__":
    sys.exit(main())
