"""What a player's report comes with: the recording a playtest build makes, the log's place, and settings
written by older versions (docs/NOTES.md "Playtest recordings").

    uv run tools/recordcheck.py OUT [--exe EXE] [--frames 9000]

Headless and silent (SDL's dummy video and sound). Each recording is replayed by tools/capture.py check, which
compares the game with the rows the recording carries:
  tas        the TAS's first frames, recorded (--record-inputs) as they play
  rewind     the same with a quick save, a load and rewinds in it: the file is the timeline that was kept
  f10        the wide game with F10 pressed twice in it: the replay presses it too
  online     two seats over a bad link (rollbacks): both write the same recording, and it replays
  control    tas's recording with one frame's pads changed: must differ
  control-f10  f10's recording without its F10 lines: must differ
  dev        a played run of a build with no build.txt records by itself; its replay is the same game
  release    the same run with build.txt beside it: nothing recorded
  playtest   ... and playtest.txt too (package --playtest): recorded
  off        a playtest build with XMEN2_RECORD=0: nothing recorded
  log        a log that can't be written where it belongs goes to the user's app-data folder
  settings   xmen2.ini and --options with the old widescreen_gameplay keep their meaning
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capture  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--exe", default="")
    ap.add_argument("--frames", type=int, default=9000)
    a = ap.parse_args()
    src = Path(a.exe).resolve() if a.exe else capture.native_exe()
    out = Path(a.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    rom = str(common.ensure_rom())
    tas = harness.refs_dir() / "tas.input"
    fails: list[str] = []

    def report(name: str, ok: bool, why: str) -> None:
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {why}", flush=True)
        if not ok:
            fails.append(name)

    def program(name: str) -> Path:
        """A folder of its own with the program in it."""
        d = out / name
        d.mkdir()
        for f in [src, *src.parent.glob("*.dll"), *src.parent.glob("librashader.so")]:
            shutil.copy2(f, d / f.name)
        return d / src.name

    def run(exe: Path, *args: str, env: dict | None = None) -> subprocess.CompletedProcess:
        e = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_NO_MESSAGEBOX": "1",
             "LOCALAPPDATA": str(out / "appdata"), "XDG_STATE_HOME": str(out / "appdata")}
        for k in ("XMEN2_RECORD", "XMEN2_LOG"):
            e.pop(k, None)
        return subprocess.run([str(exe), *args], env={**e, **(env or {})}, cwd=exe.parent, capture_output=True, text=True,
                              errors="replace", timeout=1800)

    def replay(take: Path) -> tuple[int, str]:
        r = subprocess.run([sys.executable, str(common.ROOT / "tools" / "capture.py"), "check", str(take), "--exe", str(src)],
                           capture_output=True, text=True)
        return r.returncode, (r.stdout + r.stderr).strip()[-300:]

    (out / "appdata").mkdir()
    exe = program("headless")

    # recordings made headless, with a real run's inputs
    plain = out / "tas-script.input"   # the export ends with EXIT, which only the recomp runners take
    plain.write_text(script_of(frames_of(tas.read_text())[:a.frames]), newline="\n")
    takes = {"tas": ([], {}), "rewind": ([], {"XMEN2_HOTKEYS": HOTKEYS}),
             "f10": (["--options", "widescreen=16:9-gameplay"], {})}
    for name, (args, env) in takes.items():
        take, script = out / f"{name}.input", plain
        if name == "f10":   # the script presses it (capture.cpp's own directive), as a player's key would be recorded
            script = out / "f10-script.input"
            # the two-player run: its next screen after the first press is at about 3,050 (the view changes there)
            pads = frames_of((harness.refs_dir() / "scenario-options-menu.input").read_text())[:a.frames]
            script.write_text(script_of(pads, (300, 5000)), newline="\n")
        r = run(exe, rom, "--benchmark", str(len(frames_of(script.read_text()))), "--input-script", str(script), "--session", "1", "--record-inputs", str(take),
                *args, env=env)
        if r.returncode or not take.is_file():
            report(name, False, f"exit {r.returncode}: {r.stderr[-400:]}")
            continue
        text = take.read_text()
        code, said = replay(take)
        extra = {"tas": True, "rewind": "[rewind]" in r.stderr, "f10": text.count("\nF10\n") == 2}[name]
        report(name, code == 0 and extra, said + ("" if extra else f"; the case itself didn't happen: {r.stderr[-400:]}"))

    # online: two seats, their inputs from the two-player run, wrong guesses corrected
    two = harness.refs_dir() / "scenario-options-menu.input"
    script = out / "online-script.input"
    script.write_text(script_of(frames_of(two.read_text())[:4000]), newline="\n")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a1, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a2:
        a1.bind(("127.0.0.1", 0))
        a2.bind(("127.0.0.1", 0))
        ports = [s.getsockname()[1] for s in (a1, a2)]
    with ThreadPoolExecutor(2) as ex:
        def seat(i: int) -> subprocess.CompletedProcess:
            return run(program(f"seat{i}"), rom, "--netplay", "lan", "--seat", str(i), "--seats", "2", "--bind",
                       f"127.0.0.1:{ports[i]}", *(["--peer", f"127.0.0.1:{ports[0]}"] if i else ["--session", "1"]),
                       "--benchmark", "3000", "--input-script", str(script), "--record-inputs", str(out / f"online{i}.input"),
                       env={"RNET_SIM_LATENCY_MS": "120", "RNET_SIM_JITTER_MS": "40", "RNET_SIM_LOSS_PCT": "10",
                            "RNET_SIM_SEED": str(7 + i)})
        rs = list(ex.map(seat, (0, 1)))
    ts = [out / f"online{i}.input" for i in (0, 1)]
    if any(r.returncode for r in rs) or not all(t.is_file() for t in ts):
        report("online", False, f"exits {[r.returncode for r in rs]}: {rs[0].stderr[-300:]} | {rs[1].stderr[-300:]}")
    else:
        same = ts[0].read_bytes() == ts[1].read_bytes()
        code, said = replay(ts[0])
        n_rb = sum(int(m) for r in rs for m in re.findall(r"(\d+) replays", r.stderr))
        report("online", n_rb > 0 and same and code == 0, f"{n_rb} rollbacks; both seats' files equal: {same}; {said}")

    # the control: a pad changed for 8 frames early in the TAS's play
    take = out / "tas.input"
    if take.is_file():
        bad = out / "control.input"
        bad.write_text(with_flip(take.read_text(), 2000), newline="\n")
        code, said = replay(bad)
        report("control", code == 1 and "DIFFERS" in said, said)
    take = out / "f10.input"
    if take.is_file():
        bad = out / "control-f10.input"
        bad.write_text(take.read_text().replace("\nF10\n", "\n"), newline="\n")
        code, said = replay(bad)
        report("control-f10", code == 1 and "DIFFERS" in said, said)

    # played runs: what records by itself
    for name, marks, env, want in (("dev", (), {}, True), ("release", ("build.txt",), {}, False),
                                   ("playtest", ("build.txt", "playtest.txt"), {}, True),
                                   ("off", ("build.txt", "playtest.txt"), {"XMEN2_RECORD": "0"}, False)):
        exe = program(name)
        for m in marks:
            (exe.parent / m).write_text("v0 test\n")
        r = run(exe, rom, "--no-launcher", "--quit-after", "1500", env=env)
        got = sorted((exe.parent / "recordings").glob("*.input"))
        ok, why = r.returncode == 0 and len(got) == int(want), f"exit {r.returncode}, {len(got)} recordings"
        if ok and want:
            code, said = replay(got[0])
            ok, why = code == 0, said
        report(name, ok, why + ("" if ok else f"\n{r.stderr[-600:]}"))

    # the log: a place that can't be written -> the user's folder
    r = run(out / "release" / src.name, rom, "--no-launcher", "--quit-after", "60",
            env={"XMEN2_LOG": str(out / "no such folder" / "xmen2.log")})
    log = out / "appdata" / "xmen2-pc" / "xmen2.log"
    text = log.read_text(errors="replace") if log.is_file() else ""
    report("log", r.returncode == 0 and "[diag] build v0 test" in text and "app-data folder" in text,
           f"{log.name} in the app-data folder: {len(text.splitlines())} lines" if text else f"no log there\n{r.stderr[-300:]}")

    # old settings: (xmen2.ini, --options, the display) -> widescreen as the run has it
    exe = program("settings")
    bad = []
    wide, square = "1920,1080,60", "1024,768,60"
    for ini, opt, disp, want in (
            ("widescreen=16:9\nwidescreen_gameplay=1", "", "", "16:9-gameplay"),
            ("widescreen_gameplay=1\nwidescreen=16:9", "", "", "16:9-gameplay"),
            ("widescreen_gameplay=1", "widescreen=16:9", "", "16:9-gameplay"),
            ("widescreen=16:9-gameplay", "widescreen_gameplay=0", "", "16:9"),
            ("widescreen=0\nwidescreen_gameplay=1", "", "", "0"),
            ("widescreen=16:9", "", "", "16:9"),
            ("widescreen_gameplay=1", "", wide, "16:9-gameplay"),
            ("widescreen_gameplay=1", "", square, "0"),
            ("", "", wide, "16:9"),
            ("", "", "1280,800,60", "16:10"), ("", "", "2340,1080,60", "19.5:9"), ("", "", "2400,1080,60", "20:9"),
            ("", "", "3440,1440,60", "20:9"),   # wider than 20:9: the widest view
            ("widescreen_gameplay=1", "", "2400,1080,60", "20:9-gameplay"),
            ("widescreen=19.5:9", "widescreen_gameplay=1", "", "19.5:9-gameplay"),
            ("widescreen=1280:800-gameplay", "", "", "1280:800-gameplay")):
        (exe.parent / "xmen2.ini").write_text(f"[options]\n{ini}\n")
        opts = ["--options", opt] if opt else []
        if disp:   # auto: a window decides it
            r = run(exe, rom, "--no-launcher", "--quit-after", "5", *opts, env={"XMEN2_DISPLAY_TEST": disp, "XMEN2_RECORD": "0"})
            line = next((l for l in r.stderr.splitlines() if l.startswith("[diag] options ")), "[diag] options {}")
            got = json.loads(line.split("options ", 1)[1]).get("widescreen")
        else:
            r = run(exe, *opts, "--options", "--json")
            got = json.loads(r.stdout)["effective"].get("widescreen") if r.returncode == 0 else r.stderr[-200:]
        if got != want:
            bad.append(f"{ini!r} + {opt!r} on {disp or 'no display'}: {got}, want {want}")
    report("settings", not bad, "; ".join(bad) or "16 of 16 combinations")

    print("12/12 pass" if not fails else f"failed: {', '.join(fails)}")
    return 1 if fails else 0


HOTKEYS = "2000:save,3000:load,4500:rewind90,5200:rewind200"


def frames_of(text: str) -> list[str]:
    """The pads of each frame of an input script (frame 1 first)."""
    pads, cur = [], "0"
    for line in text.splitlines():
        w = line.split()
        if w[:1] == ["PADS"]:
            cur = " ".join(w[1:])
        elif w[:1] == ["WAIT"]:
            pads += [cur] * int(w[1], 0)
    return pads


def script_of(pads: list[str], keys: tuple[int, ...] = ()) -> str:
    out, i = [], 0
    while i < len(pads):
        if i + 1 in keys:
            out.append("F10")
        j = i + 1
        while j < len(pads) and pads[j] == pads[i] and j + 1 not in keys:
            j += 1
        out.append(f"PADS {pads[i]}\nWAIT {j - i}")
        i = j
    return "\n".join(out) + "\n"


def with_flip(text: str, at: int) -> str:
    """text's recording with player 1's Start held or let go for 8 frames from `at`."""
    pads = frames_of(text)
    for i in range(at, min(at + 8, len(pads))):
        w = pads[i].split()
        w[0] = f"{int(w[0], 16) ^ 0x80:X}"
        pads[i] = " ".join(w)
    head = "\n".join(l for l in text.splitlines() if l.startswith("#"))
    return head + "\n" + script_of(pads)


if __name__ == "__main__":
    raise SystemExit(main())
