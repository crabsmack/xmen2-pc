"""Does the Linux ARM64 build play the same game? Both Linux builds of this tree in WSL, the ARM64 one under qemu-aarch64,
play the same recorded inputs headless and are compared (docs/NOTES.md "Linux on ARM64").

    uv run tools/arm64_replay.py OUT [--only tas,scene8,...] [--jobs N]     the builds are made first if need be
    (`xmen2check.py package --platform linux-arm64` runs all of it on the packaged program)

  tas        the whole TAS: every sync row (RAM, VRAM, CRAM, VSRAM and Z80 CRCs)
  corpus     recorded runs of the harness: sync rows, the picture every 30 frames, the sound
  boot, sceneN   every stage start with four players (game/mp_inputs), at 16:9 with no sprite limits and frames in
             between: the same, and every picture shown (present.csv)
  control    the ARM64 side plays one stage with pad 1 let go for its last 600 frames: every comparison must say so
Emulated, it shows the game, the pictures and the sound the program makes; never a sound device, a graphics driver, a
controller or the speed. An empty comparison is no pass. Exit 1 unless every run is equal and the control is caught.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capacity  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402
import xmen2check  # noqa: E402

CORPUS = ["scenario-two-player", "scenario-options-menu", "scenario-pause-cheats", "scenario-char-beast", "fuzz-01800-s1"]
STAGE_OPTIONS = "players=4,widescreen=16:9,unlimited_sprites=1,high_fps=120"
CONTROL = "scene40"   # the shortest
MP_INPUTS = common.ROOT / "game" / "mp_inputs"


def stages() -> list[str]:
    return sorted((p.stem for p in MP_INPUTS.glob("*.input")), key=lambda s: int(re.sub(r"\D", "", s) or 0))


def names() -> list[str]:
    return ["tas", *stages(), *CORPUS, "control"]   # the longest first


def planted(text: str) -> str:
    """The control's input: pad 1 let go for the last 600 frames."""
    pads: list[str] = []
    cur = "0 0 0 0"
    for ln in text.splitlines():
        w = ln.split()
        if w and w[0] == "PADS":
            cur = " ".join(w[1:])
        elif w and w[0] == "WAIT":
            pads += [cur] * int(w[1])
    for i in range(len(pads) - 600, len(pads)):
        pads[i] = " ".join(["0", *pads[i].split()[1:]])
    return "".join(f"PADS {p}\nWAIT 1\n" for p in pads)


def facts(d: Path, err: str) -> dict[str, list[str]]:
    """What two builds' runs are compared by."""
    def rows(name: str) -> list[str]:
        return (d / name).read_text().splitlines()[1:] if (d / name).is_file() else []
    m = re.search(r'"pcm_fnv1a64": "([0-9A-Fa-f]+)", "pcm_samples": (\d+)', err)
    return {"game": rows("sync.csv"), "picture": re.findall(r"^\[FBHASH\] (.*)$", err, re.M), "shown": rows("present.csv"),
            "sound": list(m.groups()) if m and int(m.group(2)) else []}


def differs(a: dict, b: dict, kinds: tuple[str, ...]) -> list[str]:
    """What differs, each named with its first difference; nothing to compare is a fault too."""
    out = []
    for k in kinds:
        x, y = a[k], b[k]
        if not x or not y:
            out.append(f"{k}: nothing to compare ({len(x)} and {len(y)})")
        elif x != y:
            i = next((i for i, (p, q) in enumerate(zip(x, y)) if p != q), min(len(x), len(y)))
            out.append(f"{k}: differs from row {i} ({len(x)} and {len(y)} rows)")
    return out


def compare(x86: str, arm: str, out: Path, only: list[str] | None = None, jobs: int = 0) -> dict:
    """x86, arm: each side's program as a WSL command. -> {"ok", "detail", "runs": {name: {...}}}"""
    refs, w, rom = harness.refs_dir(), xmen2check.wsl_path, common.ensure_rom()
    gate = common.MemGate(capacity.need("trace-native")[0])
    out = out / "replays"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    def one(name: str) -> tuple[str, dict]:
        d, t0 = out / name, time.time()
        d.mkdir()
        script, flags, kinds = d / "x86.input", "--hash-frames 30 --audio-hash", ("game", "picture", "sound")
        run = CONTROL if name == "control" else name
        if run in stages():
            src = MP_INPUTS / f"{run}.input"
            script.write_text("".join(ln for ln in src.read_text().splitlines(True) if not ln.startswith("EXIT")), newline="\n")
            n = xmen2check.script_frames(src)
            flags += f" --options '{STAGE_OPTIONS}' --present-log present.csv"
            flags += f" --scene {run[5:]}" if run != "boot" else ""
            kinds = (*kinds, "shown")
        else:
            n = xmen2check.stepped_script(refs / f"{run}.input", refs / f"{run}-recomp-sync", script)
            if name == "tas":
                flags, kinds = "--no-render", ("game",)
        arm_script = script
        if name == "control":
            arm_script = d / "arm.input"
            arm_script.write_text(planted(script.read_text()), newline="\n")
        got = []
        for side, exe, inp in (("x86", x86, script), ("arm", arm, arm_script)):
            sd = d / side
            sd.mkdir()
            with gate:
                r = xmen2check.wsl_run(f"cd '{w(sd)}' && XMEN2_SYNC_CSV=sync.csv XMEN2_RECORD=0 GENESIS_NO_LAUNCHER=1 "
                                       f"SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy {exe} '{w(rom)}' --benchmark {n} "
                                       f"--input-script '{w(inp)}' --fresh-evidence {flags}", timeout=7200)
            (sd / "runner.log").write_text(r.stdout + r.stderr, encoding="utf-8")
            if r.returncode:
                return name, {"ok": False, "why": [f"{side}: exit {r.returncode}, {r.stderr.strip()[-200:]}"]}
            got.append(facts(sd, r.stderr))
        why = differs(*got, kinds)
        if len(got[0]["game"]) < n:
            why.append(f"game: {len(got[0]['game'])} rows of {n}")
        caught = len(why) == len(kinds) and all("differs from" in y for y in why)
        return name, {"ok": caught if name == "control" else not why, "why": why, "rows": {k: len(got[0][k]) for k in kinds},
                      "seconds": round(time.time() - t0)}

    todo = only or names()
    with ThreadPoolExecutor(jobs or min(8, capacity.jobs()[0])) as ex:   # one core each, nearly all of it the emulated side
        runs = {}
        for f in [ex.submit(one, n) for n in todo]:
            name, res = f.result()
            runs[name] = res
            print(f"  {'ok  ' if res['ok'] else 'FAIL'} {name}: {res.get('rows', '')} {'; '.join(res['why'])} "
                  f"({res.get('seconds', '?')} s)", file=sys.stderr, flush=True)
    played = {k: v for k, v in runs.items() if k != "control"}
    good = [k for k, v in played.items() if v["ok"]]
    detail = f"ARM64 against x86-64: {len(good)} of {len(played)} runs equal"
    if "control" in runs:
        detail += f"; the control {'was caught by every comparison' if runs['control']['ok'] else 'was NOT caught by all'}"
    return {"ok": bool(played or runs) and all(v["ok"] for v in runs.values()), "detail": detail, "runs": runs}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--only", default="")
    ap.add_argument("--jobs", type=int, default=0)
    a = ap.parse_args()
    only = a.only.split(",") if a.only else None
    if bad := [n for n in only or [] if n not in names() and not (harness.refs_dir() / f"{n}-recomp-sync").is_dir()]:
        sys.exit(f"no run {bad[0]}: {', '.join(names())}, or a corpus run")
    x86, arm = (f'"{xmen2check.linux_native_build(arch)}/XMen2Native"' for arch in ("x86_64", "arm64"))
    res = compare(x86, xmen2check.LINUX_ARCHES["arm64"]["run"] + arm, Path(a.out).resolve(), only, a.jobs)
    print(json.dumps(res))
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
