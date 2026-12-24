"""Builds the plugin and runs every automatic check, then prints a pass/fail list. Run it before a pull request.

    python tools/check_all.py                      (first time: add -D for what CMake needs, such as VISE_ROOT)
    python tools/check_all.py --log radio.log      also checks a log from a play session

It can't see the real game: the wheel, fonts, HUD size, VISE versions and crashes still need a short play session
(the list it prints at the end). CI also checks the pause menu against two VISE versions and the installer.
"""
import argparse, concurrent.futures as cf, os, pathlib, shutil, subprocess, sys, tempfile, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
PLAY = """Still to check in the game (about 10 minutes):
  1. Car: switch between Custom, your stations and a game station. Right song, sound and card each time.
  2. Car: next, previous, seek, volume and pause on Custom and on one of your stations.
  3. A group: the source button changes its source, and only its.
  4. On foot at a speaker (and with headphones) on one of your stations: the same buttons.
  5. The wheel: logos, names, fonts and sizes look right.
  6. Custom Radio Settings opens from the pause menu and keeps a change.
  7. Load a save, then load a second one. Take a phone call with the radio on.
  8. Afterwards: python tools/check_log.py <plugins>/gta6-custom-radio/radio.log --last"""


def cmake():
    beside = pathlib.Path(sys.executable).parent / ("cmake.exe" if os.name == "nt" else "cmake")
    found = shutil.which("cmake") or (str(beside) if beside.exists() else None)
    if not found:
        sys.exit("CMake not found: install it, or run this with a Python that has it (pip install cmake)")
    return found


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--mod-build", default=str(ROOT / "build/check-mod"), help="build folder of the plugin")
    a.add_argument("--tests-build", default=str(ROOT / "build/check-tests"), help="build folder of the small tests")
    a.add_argument("-D", action="append", default=[], metavar="NAME=VALUE", help="passed to CMake for the plugin")
    a.add_argument("--sessions", default="20000", help="made-up play sessions to simulate")
    a.add_argument("--no-rust", action="store_true", help="skip the Rust settings tests")
    a.add_argument("--log", help="a radio.log to check too")
    o = a.parse_args()
    sys.stdout.reconfigure(errors="replace")
    cm, mod, small = cmake(), pathlib.Path(o.mod_build).resolve(), pathlib.Path(o.tests_build).resolve()
    out = pathlib.Path(tempfile.mkdtemp(prefix="gta6cr-check-"))   # each test's own new folder, and the outputs
    results = []

    def step(name, *cmd):
        start = time.time()
        log = out / (name.replace(" ", "-").replace(":", "") + ".txt")
        try:
            with open(log, "wb") as f:
                code = subprocess.run([str(c) for c in cmd], cwd=ROOT, stdout=f, stderr=subprocess.STDOUT,
                                      stdin=subprocess.DEVNULL, timeout=1800).returncode
        except (OSError, subprocess.TimeoutExpired) as e:
            with open(log, "a", encoding="utf-8") as f:
                f.write(f"\n{e}\n")
            code = -1
        results.append((name, code == 0))
        print(f"  {'pass' if code == 0 else 'FAIL'}  {name}  ({time.time() - start:.0f} s)", flush=True)
        if code:
            tail = log.read_text(encoding="utf-8", errors="replace").splitlines()
            errors = [l for l in tail if "error" in l.lower()]
            for l in (errors[:8] or tail[-12:]):
                print("        " + l.strip()[:220])
        return code == 0

    def lane(steps):
        for s in steps:
            step(*s)

    half = str(max(1, (os.cpu_count() or 2) // 2))

    def build_mod():
        return ((mod / "CMakeCache.txt").exists() and not o.D or
                step("set up: plugin", cm, "-S", ".", "-B", mod, *["-D" + d for d in o.D])) and \
            step("build: plugin and its tests", cm, "--build", mod, "--config", "Release", "--parallel", half, "--target",
                 "gta6-custom-radio", "gta6cr_vise_abi", "gta6cr_menu_integration", "gta6cr_playback_tests")

    def build_small():
        return step("set up: small tests", cm, "-S", "tests", "-B", small) and \
            step("build: small tests", cm, "--build", small, "--config", "Release", "--parallel", half)

    print("Building")
    with cf.ThreadPoolExecutor() as pool:
        built = [f.result() for f in [pool.submit(build_mod), pool.submit(build_small)]]
    m, t = mod / "Release", small / "Release"
    menu = m / "gta6cr_menu_integration.exe"
    lanes = []
    if built[0]:
        # One after another: they watch the clock, open windows and play (silent) sound.
        lanes.append([("plugin loads in VISE", m / "gta6cr_vise_abi.exe", mod / "modules/Release/gta6-custom-radio.asi"),
                      ("menu: settings and sources", menu, out / "menu"),
                      ("menu: volume", menu, "--check-volume", out / "volume"),
                      ("menu: logo", menu, "--check-logo", "src/custom-default.png"),
                      ("menu: native rows", menu, "--check-native"),
                      ("menu: stations page", menu, "--check-stations"),
                      ("menu: blockers", menu, "--check-blockers", out / "blockers"),
                      ("menu: focus", menu, "--check-focus"),
                      ("playback", m / "gta6cr_playback_tests.exe", out / "playback")])
    if built[1]:
        lanes.append([("station controls: simulated play", t / "gta6cr_station_controls.exe", o.sessions),
                      ("beat finder", t / "gta6cr_beat_track.exe"),
                      ("audio files", t / "gta6cr_tests.exe", "tests/data"),
                      ("music servers", t / "gta6cr_subsonic_tests.exe", out / "subsonic"),
                      ("settings file", t / "gta6cr_menu_tests.exe", "package/plugins/gta6-custom-radio/radio.ini"),
                      ("switch drawing", t / "gta6cr_switch_raster.exe"),
                      ("settings saving", t / "gta6cr_menu_persistence.exe"),
                      ("log checker", sys.executable, "tools/check_log.py", "--self-test")])
    print("Testing")
    with cf.ThreadPoolExecutor() as pool:
        for f in [pool.submit(lane, l) for l in lanes]:
            f.result()
    if not o.no_rust:
        step("settings pane (Rust)", "cargo", "test", "--locked", "--release", "--target-dir", "build/rust-tests",
             "--manifest-path", "third_party/radio-native/Cargo.toml")
    if o.log:
        print("Play session log")
        subprocess.run([sys.executable, str(ROOT / "tools/check_log.py"), o.log, "--last"])
    failed = [n for n, ok in results if not ok]
    print(f"\n{'FAILED: ' + ', '.join(failed) if failed else f'ALL {len(results)} STEPS PASSED'}   (details: {out})\n\n{PLAY}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
