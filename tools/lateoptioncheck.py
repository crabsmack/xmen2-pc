"""The picture options switched on while the game runs, by F9, F10 or auto (docs/NOTES.md "Options switched mid-run").

    uv run tools/lateoptioncheck.py OUT [--exe EXE] [--only f10,f9,...] [--no-control]

Every other check gives widescreen and high_fps on the command line, on from power-on; a player gets them by a key or
from auto. Each case's pictures must be, frame for frame, those of a run that had the option as it is then all along:
  f10        the wide view off, F10 in a level: 16:9 from the next screen on
  f10-again  20:9 from the start, F10 off, F10 on again: 20:9, then 4:3, then 20:9, each from a new screen
  f9         high_fps off, F9 in a level: 144 pictures a second, the ones in between included
  f9-again   144 from the start, F9 off, F9 on again
  both       both off, F10 in a level and F9 before the next screen comes
  auto       a played run (no window or sound, at the game's speed) whose two options are auto, on a 2560x1440 display
             at 144 Hz (XMEN2_DISPLAY_TEST): the same pictures as with both given
F10 changes the view as the old screen begins to fade out: until that fade is black (FADE frames at most) its pictures
may differ (its HUD was placed for the other width), and how many did is said.
The game itself (--game-rows) is the same in every run. A frame whose picture is the same with the option on and off
shows nothing, so a case also needs MIN_SHOWN frames after the switch whose pictures differ between the two.
Controls (XMEN2_LATE_FAULT=1: what each option sets up as the game runs follows its value at power-on): f10 and f9 must
fail, on pictures. The wide game (16:9-gameplay) can't be compared so: it plays differently from the first screen on.
Exit 1 on any failure."""
from __future__ import annotations

import argparse
import csv
import json
import os
import re
import shutil
import subprocess
import sys
import time
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402
import harness  # noqa: E402
import recordcheck  # noqa: E402
import screenshotcheck  # noqa: E402
import xmen2check  # noqa: E402

RUN, FRAMES = "scenario-options-menu", 4200   # new screens at frames 1,203 and 3,058
SETTLE = 3               # frames after F9 that may lack pictures in between (it starts with a whole one)
FADE = 40                # an old screen's fade-out: 28 frames at 1,203
MIN_SHOWN = 300          # frames after a switch whose pictures tell on from off
AUTO_FRAMES = 2100       # scene 1 at the game's speed: the stage begins at 1433
REFS = {"off": "widescreen=0,high_fps=0", "ws": "widescreen=16:9,high_fps=0", "far": "widescreen=20:9,high_fps=0",
        "hf": "widescreen=0,high_fps=144", "both": "widescreen=16:9,high_fps=144"}
WIDTH = {"off": 320, "hf": 320, "ws": 400, "both": 400, "far": 496}
# case: (the reference it starts as, then in the order they show: the frame a key is pressed before, the key, the reference)
CASES = {"f10": ("off", [(2500, "F10", "ws")]),
         "f10-again": ("far", [(300, "F10", "off"), (2500, "F10", "far")]),
         "f9": ("off", [(1800, "F9", "hf")]),
         "f9-again": ("hf", [(1800, "F9", "off"), (3500, "F9", "hf")]),
         "both": ("off", [(2500, "F9", "hf"), (1800, "F10", "both")])}
CONTROLS = ("f10", "f9")


def script_of(pads: list[str], keys: dict[int, str]) -> str:
    """an input script of each frame's pads, with each key pressed before its frame"""
    out, i = [], 0
    while i < len(pads):
        if i + 1 in keys:
            out.append(keys[i + 1])
        j = i + 1
        while j < len(pads) and pads[j] == pads[i] and j + 1 not in keys:
            j += 1
        out.append(f"PADS {pads[i]}\nWAIT {j - i}")
        i = j
    return "\n".join(out) + "\n"


def black(w: int) -> str:
    """the hash of a black picture, as --hash-frames writes it"""
    return f"{screenshotcheck.fb_hash(bytes(w * 224 * 3)):016X}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--exe", default="")
    ap.add_argument("--only", default="")
    ap.add_argument("--no-control", action="store_true")
    a = ap.parse_args()
    names = a.only.split(",") if a.only else [*CASES, "auto"]
    if bad := [n for n in names if n not in CASES and n != "auto"]:
        sys.exit(f"no case {bad[0]}: {', '.join([*CASES, 'auto'])}")
    src = Path(a.exe).resolve() if a.exe else xmen2check.exe_path(xmen2check.NATIVE_EXE)
    if not src.is_file():
        sys.exit(f"no runner at {src}: run `xmen2check.py native-build`")
    out = Path(a.out).resolve()
    if out.exists():
        if not (out / "lateoptioncheck.json").is_file() and any(out.iterdir()):
            sys.exit(f"{out} is not empty and not this check's: give another folder")
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / "lateoptioncheck.json").write_text("{}\n")
    rom = str(common.ensure_rom())
    pads = recordcheck.frames_of((harness.refs_dir() / f"{RUN}.input").read_text())[:FRAMES]
    scene = ["--session", "1", "--scene", "1", "--input-script", str(common.GAME / "mp_inputs" / "scene1.input")]
    gate = common.MemGate()

    def run(name: str, args: list[str], env: dict | None = None) -> dict:
        """a run in a folder of its own: {w, whole, between, rows, counters, bad}"""
        d = out / name
        d.mkdir()
        for f in [src, *src.parent.glob("*.dll"), *src.parent.glob("librashader.so")]:
            shutil.copy2(f, d / f.name)
        e = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_NO_MESSAGEBOX": "1",
             "XMEN2_RECORD": "0", "LOCALAPPDATA": str(d), "XDG_STATE_HOME": str(d)}
        for k in ("XMEN2_LOG", "XMEN2_LATE_FAULT", "XMEN2_DISPLAY_TEST", "XMEN2_KEY_TEST"):
            e.pop(k, None)
        with gate:
            r = subprocess.run([str(d / src.name), rom, "--no-launcher", "--hash-frames", "1", "--hash-out",
                                str(d / "fbhash.log"), "--present-log", str(d / "present.csv"), "--game-rows",
                                str(d / "game.csv"), *args], env={**e, **(env or {})}, cwd=d, capture_output=True, text=True,
                               errors="replace", timeout=600)
        (d / "runner.log").write_text(r.stderr, encoding="utf-8")
        got = {"w": {}, "whole": {}, "between": defaultdict(list), "rows": [], "counters": {},
               "bad": [f"exit {r.returncode}: {r.stderr[-300:]}"] if r.returncode else []}
        if got["bad"]:
            return got
        for f, w, h in re.findall(r"frame=(\d+) w=(\d+) .*hash=0x(\w+)", (d / "fbhash.log").read_text()):
            got["w"][int(f)], got["whole"][int(f)] = int(w), h
        with open(d / "present.csv", newline="", buffering=common.READ_BUF) as f:
            for p in csv.DictReader(f):
                if p["whole"] == "0":
                    got["between"][int(p["sync"])].append(p["fb_fnv1a64"])
        got["rows"] = (d / "game.csv").read_text().splitlines()[1:]
        c = re.search(r"\[xmen2\] counters (\{.*\})", r.stderr)
        got["counters"] = json.loads(c.group(1)) if c else {}
        en = got["counters"].get("enhance") or {}
        ws = en.get("ws") or {}
        got["ws"] = {k: ws.get(k, 0) for k in ("terrain_errors", "sprites_lost", "hud_misplaced")}
        if en.get("sat_cache_mismatch") != 0:
            got["bad"].append(f"sat_cache_mismatch {en.get('sat_cache_mismatch')}")
        for f in d.glob("*.dll"):
            f.unlink()
        (d / src.name).unlink()
        return got

    def headless(name: str, start: str, switches: list[tuple[int, str, str]], env: dict | None = None) -> dict:
        script = out / f"{name}.input"
        script.write_text(script_of(pads, {k: key for k, key, _ in switches}), newline="\n")
        return run(name, ["--benchmark", str(FRAMES), "--input-script", str(script), "--options", REFS[start]], env)

    def compare(got: dict, refs: dict[str, dict], start: str, switches: list[tuple[int, str, str]]) -> tuple[list[str], str]:
        """what is wrong with a case's pictures, and what they are"""
        names = [start, *(n for _, _, n in switches)]
        bad = list(got["bad"]) + [f"reference {n}: {b}" for n in names for b in refs[n]["bad"]]
        if bad:
            return bad, ""
        # where each switch shows: F9's at its own frame, F10's by the picture's width, at a new screen
        starts, fade = [1], {}
        for i, (k, key, n) in enumerate(switches, 1):
            at = k
            if key == "F10":
                at = next((f for f in range(max(k, starts[-1]), FRAMES + 1) if got["w"].get(f) == WIDTH[n]), 0)
                if not at:
                    return [f"F10 before frame {k}: never {WIDTH[n]} wide"], ""
                if at == k:
                    bad.append(f"F10 before frame {k} changed the view at once, not at the next screen")
                fade[i] = next((f for f in range(at, at + FADE) if refs[n]["whole"].get(f) == blacks[WIDTH[n]]), at)
            starts.append(at)
        said = []
        for i, name in enumerate(names):
            r, a0, a1 = refs[name], starts[i], starts[i + 1] - 1 if i + 1 < len(starts) else FRAMES
            frames = range(a0, a1 + 1)
            clean = fade.get(i, a0)
            whole = [f for f in frames if got["whole"].get(f) != r["whole"].get(f) or got["w"].get(f) != r["w"].get(f)]
            inside = [f for f in frames if got["between"].get(f, []) != r["between"].get(f, [])]
            fading = {f for f in (*whole, *inside) if f < clean}
            whole = [f for f in whole if f >= clean]
            inside = [f for f in inside if f >= max(clean, a0 + (SETTLE if i and switches[i - 1][1] == "F9" else 0))]
            if whole:
                bad.append(f"{len(whole)} of {len(frames)} pictures from frame {a0} are not {name}'s, first {whole[0]}")
            if inside:
                bad.append(f"the pictures in between of {len(inside)} of {len(frames)} frames from {a0} are not {name}'s, "
                           f"first {inside[0]}, last {inside[-1]}")
            said.append(f"{name} {a0}-{a1}")
            if i:   # does the stretch tell on from off?
                p = refs[names[i - 1]]
                shown = sum(r["whole"].get(f) != p["whole"].get(f) or r["between"].get(f, []) != p["between"].get(f, [])
                            for f in frames if f >= clean)
                said[-1] += (f" ({shown} frames tell it from {names[i - 1]}"
                             + (f"; {len(fading)} of the old screen's fade-out differ" if fading else "") + ")")
                if shown < MIN_SHOWN:
                    bad.append(f"only {shown} frames from {a0} tell {name} from {names[i - 1]}")
        # 20:9's own terrain errors are there from the start too (a background map narrower than the view)
        more = {k: v for k, v in got["ws"].items() if v > max(refs[n]["ws"][k] for n in names)}
        if more:
            bad.append(f"counters {more}, more than any reference's")
        if not got["rows"] or got["rows"] != refs[start]["rows"]:
            bad.append("the game's rows differ")
        return bad, ", ".join(said)

    fails: list[str] = []
    blacks = {w: black(w) for w in set(WIDTH.values())}
    t0 = time.time()
    with ThreadPoolExecutor(max(1, (os.cpu_count() or 4) // 2)) as pool:
        need = sorted({r for n in names if n != "auto" for r in (CASES[n][0], *(w[2] for w in CASES[n][1]))})
        ref = {n: pool.submit(headless, f"ref-{n}", n, []) for n in need}
        jobs = {n: pool.submit(headless, n, *CASES[n]) for n in names if n != "auto"}
        ctl = {} if a.no_control else {n: pool.submit(headless, f"control-{n}", *CASES[n], {"XMEN2_LATE_FAULT": "1"})
                                       for n in CONTROLS if n in names}
        auto = {}
        if "auto" in names:
            # given, so the runs differ only in auto (full_rate_2p=0 played shows two periods a step: more pictures in between)
            fixed = "unlimited_sprites=0,full_rate_2p=1,pacing=timer,players=2"
            auto = {"auto": pool.submit(run, "auto", ["--quit-after", str(AUTO_FRAMES), *scene, "--options",
                                                      f"widescreen=auto,high_fps=auto,{fixed}"],
                                        {"XMEN2_DISPLAY_TEST": "2560,1440,144",
                                         "XMEN2_SOFTWARE_TEST": "0"})}   # as with a graphics card: without one auto is 60 Hz
            for n in ("both", "off"):
                auto[n] = pool.submit(run, f"auto-ref-{n}", ["--benchmark", str(AUTO_FRAMES), *scene, "--options",
                                                             f"{REFS[n]},{fixed}"])
        res = {}
        for n in [*jobs, *(f"control-{n}" for n in ctl)]:
            case = n.removeprefix("control-")
            got = (jobs[n] if n in jobs else ctl[case]).result()
            bad, said = compare(got, {r: f.result() for r, f in ref.items()}, *CASES[case])
            if n not in jobs:   # caught on a measurement of the pictures, not on a run that broke
                caught = [b for b in bad if "are not" in b]
                bad, said = ([] if caught and not got["bad"] else [f"not caught: {bad or said}"]), "caught: " + "; ".join(caught)
            res[n] = {"bad": bad, "said": said}
        if auto:
            got, on, off = (auto[n].result() for n in ("auto", "both", "off"))
            bad = got["bad"] + on["bad"] + off["bad"]
            said = ""
            if not bad:
                frames = [f for f in on["whole"] if f in got["whole"]]
                diff = [f for f in frames if (got["w"][f], got["whole"][f]) != (on["w"][f], on["whole"][f])
                        or got["between"].get(f, []) != on["between"].get(f, [])]
                shown = sum(on["whole"][f] != off["whole"].get(f) for f in frames if on["between"].get(f))
                if diff:
                    bad.append(f"{len(diff)} of {len(frames)} frames' pictures are not those of the options given, first {diff[0]}")
                if len(frames) < AUTO_FRAMES - 5 or shown < MIN_SHOWN:
                    bad.append(f"{len(frames)} frames compared, {shown} tell on from off")
                said = f"{len(frames)} frames as with the options given ({shown} tell on from off)"
            res["auto"] = {"bad": bad, "said": said}
    for n, r in res.items():
        print(f"{'FAIL' if r['bad'] else 'PASS'}  {n}: {'; '.join(r['bad']) or r['said']}", flush=True)
        fails += [n] if r["bad"] else []
    (out / "lateoptioncheck.json").write_text(json.dumps(res, indent=1) + "\n")
    print(f"lateoptioncheck: {len(res) - len(fails)} of {len(res)} pass, {time.time() - t0:.0f} s"
          + (f"; FAILED: {', '.join(fails)}" if fails else ""))
    return 1 if fails else 0


if __name__ == "__main__":
    raise SystemExit(main())
