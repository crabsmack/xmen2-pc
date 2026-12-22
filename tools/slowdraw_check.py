"""A present that blocks must not slow the game (GitHub issue #7; NOTES "Drawing slower than the game").

    uv run tools/slowdraw_check.py OUT [--exe EXE]     ~6 min, no window, no sound

Played runs with SDL's dummy drivers, each picture made to take longer (XMEN2_DRAW_SLOW_TEST). Passes when
the game is back at full speed once late pictures are left out, the same run with that turned off
(XMEN2_NO_PICTURE_SKIP=1, the control) stays under half speed, and a run that draws in time skips nothing.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import common

FRAME_S = 262 * 3420 / 53693175
CASES = [("60hz", "1920,1080,60", 0), ("240hz", "2560,1440,240", 0), ("60hz-40ms", "1920,1080,60", 40),
         ("60hz-150ms", "1920,1080,60", 150), ("240hz-17ms", "2560,1440,240", 17), ("240hz-150ms", "2560,1440,240", 150)]


def play(exe: Path, out: Path, display: str, slow: int, frames: int, control: bool) -> str:
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    for f in [exe, *exe.parent.glob("*.dll")]:
        shutil.copy2(f, out)
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", XMEN2_NO_MESSAGEBOX="1",
               XMEN2_DISPLAY_TEST=display)
    if slow:
        env["XMEN2_DRAW_SLOW_TEST"] = str(slow)
    if control:
        env["XMEN2_NO_PICTURE_SKIP"] = "1"
    r = subprocess.run([str((out / exe.name).resolve()), str(ROM), "--no-launcher", "--scene", "1", "--session", "1",
                        "--input-script", str(common.ROOT / "game/mp_inputs/scene1.input"), "--quit-after", str(frames)],
                       cwd=out, env=env, capture_output=True, text=True, timeout=600)
    txt = r.stdout + r.stderr
    (out / "out.txt").write_text(txt, encoding="utf-8")
    if r.returncode:
        sys.exit(f"{out.name}: exit {r.returncode}, see {out / 'out.txt'}")
    return txt


def host(txt: str) -> dict:
    return json.loads(re.search(r'"host": (\{.*?\]\})', txt).group(1))


ap = argparse.ArgumentParser()
ap.add_argument("out", type=Path)
ap.add_argument("--exe", type=Path, default=common.BUILD / "Release" / "XMen2Native.exe")
a = ap.parse_args()
ROM = common.ensure_rom().resolve()
bad = 0
for name, display, slow in CASES:
    h = host(txt := play(a.exe, a.out / name, display, slow, 600, False))
    if not slow:
        ok, what = h["skipped"] == 0 and h["speed"] > 97, f"speed {h['speed']}%, {h['skipped']} skipped"
    else:
        m = re.search(r"\[event\] ([\d.]+) s, frame (\d+): drawing holds the game back", txt)
        after = 100 * (600 - int(m[2])) * FRAME_S / (h["seconds"] - float(m[1])) if m else 0
        c = host(play(a.exe, a.out / f"{name}-control", display, slow, 200, True))
        ok = after > 93 and h["skipped"] > 0 and c["speed"] < 50 and c["skipped"] == 0
        what = f"speed {after:.0f}% once late pictures are left out ({h['skipped']}); control {c['speed']}%"
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {what}", flush=True)
sys.exit(1 if bad else 0)
