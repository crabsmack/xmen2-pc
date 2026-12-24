"""Does the ARM64 build play the same game? Replays recorded inputs headless on a phone (adb) and here, and compares.

    uv run tools/android_replay.py RUN... [--options K=V,...] [--no-audio]

RUN is a recorded input's name (tools/android_game.py) or a path. Both builds play it
with --benchmark; compared: every sync row (RAM, VRAM, CRAM, VSRAM and Z80 CRCs), the picture's hash every
60 frames, and the sound output's hash. Builds: tools/android_build.py and
this machine's own, from the same tree. Exit 0 when all runs are equal; the first
difference is named otherwise. The game file stays in /data/local/tmp/xmen2 on the phone (--clean removes it).
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import android_game
from android_build import OUT, background

ROOT = Path(__file__).resolve().parent.parent
EXE = android_game.desktop_exe()
ARM = OUT / "cli/XMen2Native"
DEV = "/data/local/tmp/xmen2"


def adb(*a: str, timeout: int = 1800) -> subprocess.CompletedProcess:
    return subprocess.run(["adb", *a], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)


def rom_path() -> str:
    return str(android_game.rom())


def input_path(run: str) -> Path:
    if Path(run).exists():
        return Path(run)
    p = android_game.recorded_input(run)
    if not p.exists():
        sys.exit(f"no {p}")
    return p


def frames(p: Path) -> int:
    n = 0
    for ln in p.read_text(encoding="utf-8").splitlines():
        if ln.startswith("WAIT "):
            n += int(ln.split()[1])
    return n


def parse(err: str, out: str) -> dict:
    d: dict = {"fb": re.findall(r"\[FBHASH\] (.*)", err)}
    m = re.search(r"\[xmen2\] counters (\{.*\})", err)
    au = (json.loads(m.group(1)).get("audio") or {}) if m else {}
    d["audio"] = {k: au[k] for k in ("pcm_fnv1a64", "pcm_samples") if au.get(k)}
    m = re.search(r"GENESISRECOMP_BENCHMARK (\{.*\})", out)
    d["fps"] = json.loads(m.group(1))["fps"] if m else None
    d["tail"] = err[-1500:]
    return d


def first_diff(a: list[str], b: list[str]) -> str | None:
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return f"#{i}: {x} | {y}"
    return None if len(a) == len(b) else f"{len(a)} rows here, {len(b)} on the phone"


def one(run: str, opts: str, audio: bool, tmp: Path) -> dict:
    p = input_path(run)
    n = frames(p) - 1
    args = ["--benchmark", str(n), "--hash-frames", "60"] + (["--audio-hash"] if audio else [])
    if opts:
        args += ["--options", opts]
    name = p.stem
    script = tmp / f"{name}.input"   # without the harness's EXIT line, which --input-script refuses
    script.write_text("".join(ln + "\n" for ln in p.read_text(encoding="utf-8").splitlines() if not ln.startswith("EXIT")),
                      encoding="utf-8", newline="\n")
    here = tmp / f"{name}.here.csv"
    r = subprocess.run([str(EXE), rom_path(), *args, "--input-script", str(script)], capture_output=True, text=True,
                       encoding="utf-8", errors="replace",
                       env={**os.environ, "XMEN2_SYNC_CSV": str(here), "GENESIS_NO_LAUNCHER": "1"},
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    a = parse(r.stderr, r.stdout)
    adb("push", str(script), f"{DEV}/{name}.input")
    q = adb("shell", f"cd {DEV} && XMEN2_SYNC_CSV={name}.csv GENESIS_NO_LAUNCHER=1 ./XMen2Native rom.bin "
                     f"{' '.join(args)} --input-script {name}.input 2>{name}.err; echo rc=$?")
    adb("pull", f"{DEV}/{name}.csv", str(tmp / f"{name}.arm.csv"))
    b = parse(adb("shell", f"cat {DEV}/{name}.err").stdout, q.stdout)
    adb("shell", f"rm -f {DEV}/{name}.*")
    res = {"run": name, "frames": n, "rc": [r.returncode, q.stdout.strip().splitlines()[-1] if q.stdout.strip() else "?"],
           "fps": [a["fps"], b["fps"]], "pictures": len(a["fb"])}
    arm = tmp / f"{name}.arm.csv"
    if not here.exists() or not arm.exists():
        return {**res, "ok": False, "why": "no sync rows", "here": a["tail"], "phone": b["tail"]}
    x, y = here.read_text().splitlines(), arm.read_text().splitlines()
    res["syncs"] = len(x) - 1
    res["game"] = first_diff(x, y) or "equal"
    res["picture"] = first_diff(a["fb"], b["fb"]) or "equal"
    if audio:
        res["sound"] = "equal" if a["audio"] == b["audio"] else [a["audio"], b["audio"]]
    # an empty comparison is no pass
    res["ok"] = (len(x) > 1 and len(a["fb"]) > 0 and res["game"] == res["picture"] == "equal"
                 and (not audio or (bool(a["audio"]) and res["sound"] == "equal")) and a["fps"] is not None)
    return res


def main() -> int:
    background()
    ap = argparse.ArgumentParser()
    ap.add_argument("runs", nargs="*")
    ap.add_argument("--options", default="")
    ap.add_argument("--no-audio", action="store_true")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--clean", action="store_true", help="remove everything of this tool's from the phone and exit")
    a = ap.parse_args()
    if a.clean:
        print(adb("shell", f"rm -rf {DEV}").stdout)
        return 0
    adb("shell", f"mkdir -p {DEV}")
    for src, dst in ((ARM, "XMen2Native"), (rom_path(), "rom.bin")):
        r = adb("push", str(src), f"{DEV}/{dst}")
        if r.returncode:
            sys.exit(r.stderr or r.stdout)
    adb("shell", f"chmod 755 {DEV}/XMen2Native")
    bad = 0
    with tempfile.TemporaryDirectory() as t, ThreadPoolExecutor(a.jobs) as ex:
        for res in ex.map(lambda r: one(r, a.options, not a.no_audio, Path(t)), a.runs):
            print(json.dumps(res), flush=True)
            bad += not res["ok"]
    print(f"{len(a.runs) - bad} of {len(a.runs)} runs equal")
    return 1 if bad or not a.runs else 0


if __name__ == "__main__":
    sys.exit(main())
