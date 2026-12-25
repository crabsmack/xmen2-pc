"""The option unlimited_sprites, over the corpus in 4:3 (docs/NOTES.md "unlimited_sprites"):

    uv run tools/spritecheck.py OUT [--runs tas,scenario-two-player] [--against REFS] [--jobs N]

Plays every run twice with XMen2Native, unlimited_sprites=0 and =1 (`xmen2check.py trace-group --fb`,
XMEN2_SPRITE_CHECK=1: platform/native/sprite_check.cpp compares the sprites each row shows with the row
worked out from the sprite table without a limit), and wants:

  control   with it off, sprites are lost to the limits on some rows (else this shows nothing)
  on        with it on, none is lost on any row, and the table puts as many rows over the limits as off
  reading   no row of either shows a sprite pixel the check's own reading of the table lacks
  game      every sync row's four CRCs (RAM, VRAM, CRAM, VSRAM) equal, on and off
  pictures  every frame with a different picture is one that lost sprites with it off
  --against DIR   the rows with it off, pictures too, equal DIR/<run>-native-fb/sync.csv (an earlier
                  runner's: phase.py's build/phase_traces), for the runs DIR has

Also says how often the game's own 80-sprite stop left pieces out (mp.sprites_dropped): the option doesn't
change that. A fuzz run counts from where it leaves the TAS, so no frame counts twice. OUT/spritecheck.json.
Exit 1 on any failure."""
from __future__ import annotations

import argparse
import csv
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capacity  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402

KEYS = ("over", "lost", "pieces", "pixels", "stray", "masked")
FRAME = re.compile(r"^\[sprites\] frame (\d+) " + " ".join(rf"{k} (\d+)" for k in KEYS), re.M)
TOTAL = re.compile(r"^\[sprites\] total frames (\d+) rows (\d+) " + " ".join(rf"{k} (\d+)" for k in KEYS), re.M)
OPTS = "widescreen=0,high_fps=0,unlimited_sprites="


def rows(p: Path) -> list[tuple]:
    with open(p, newline="", buffering=common.READ_BUF) as f:
        return [(r["sync"], *(r[c].lower() for c in harness.COMPARED), r["fb_fnv1a64"].lower()) for r in csv.DictReader(f)]


def play(refs: Path, runs: list[str], out: Path, on: int, jobs: int) -> dict:
    d = out / ("on" if on else "off")
    d.mkdir(parents=True, exist_ok=True)
    spec = d / "runs.json"
    spec.write_text(json.dumps([{"run": r, "input": str(refs / f"{r}.input"), "replay": str(refs / f"{r}-recomp-sync"),
                                 "out": str(d / r)} for r in runs]), encoding="utf-8")
    p = subprocess.run(harness.check_cmd("trace-group", "--runs", str(spec), "--jobs", str(jobs), "--fb", "--options",
                                         f"{OPTS}{on}", "--tas-input", str(refs / "tas.input"), "--tas-replay",
                                         str(refs / "tas-recomp-sync"), "--json"),
                       env={**os.environ, "XMEN2_SPRITE_CHECK": "1"}, capture_output=True, text=True, errors="replace")
    res = harness.last_json(p.stdout)
    if not res or res.get("failed"):
        sys.exit(f"the traces with unlimited_sprites={on} failed: {(res or {}).get('failed') or p.stderr[-1500:]}")
    return res["per_run"]


def read(log: Path) -> tuple[dict[int, dict], dict]:
    text = log.read_text(errors="replace")
    frames = {int(m[1]): dict(zip(KEYS, map(int, m.groups()[1:]))) for m in FRAME.finditer(text)}
    totals = [list(map(int, m.groups())) for m in TOTAL.finditer(text)]
    t = dict(zip(("frames", "rows", *KEYS), map(sum, zip(*totals)))) if totals else {"frames": 0}
    return frames, t


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    ap.add_argument("--runs", default="", help="only these (comma-separated; default: the whole corpus)")
    ap.add_argument("--refs", default="", help="corpus inputs (default $XMEN2_REFS)")
    ap.add_argument("--against", type=Path)
    ap.add_argument("--jobs", type=int, default=capacity.jobs()[0])
    a = ap.parse_args()
    refs, out = harness.refs_dir(a.refs).resolve(), a.out.resolve()
    runs = [r for r in harness.corpus_runs(refs) if not a.runs or r in a.runs.split(",")]
    if not runs:
        sys.exit("no such runs")
    per = {on: play(refs, runs, out, on, a.jobs) for on in (0, 1)}
    bad, total, detail, compared = [], {0: {}, 1: {}}, {}, 0
    for r in runs:
        got = {on: read(out / ("on" if on else "off") / r / "runner.log") for on in (0, 1)}
        off, on = (rows(out / x / r / "sync.csv") for x in ("off", "on"))
        for k in (0, 1):
            for key, n in got[k][1].items():
                total[k][key] = total[k].get(key, 0) + n
            if not got[k][1]["frames"]:
                bad.append(f"{r}: nothing was checked with unlimited_sprites={k}")
        if len(off) != len(on):
            bad.append(f"{r}: {len(off)} rows off, {len(on)} on")
        game = [x[0] for x, y in zip(off, on) if x[:5] != y[:5]]
        if game:
            bad.append(f"{r}: the game's state differs from sync {game[0]} ({len(game)} rows)")
        pics = {int(x[0]) for x, y in zip(off, on) if x[5] != y[5]}
        lost = {n for n, c in got[0][0].items() if c["lost"]}
        if pics - lost:
            bad.append(f"{r}: {len(pics - lost)} pictures differ where no sprite was lost, first row {min(pics - lost)}")
        if got[0][1].get("over") != got[1][1].get("over"):
            bad.append(f"{r}: rows over the limits: {got[0][1].get('over')} off, {got[1][1].get('over')} on")
        if a.against and (p := a.against / f"{r}-native-fb" / "sync.csv").is_file():
            was = rows(p)
            compared += 1
            if was != off:
                bad.append(f"{r}: with it off, {sum(x != y for x, y in zip(was, off))} rows differ from {p} "
                           f"({len(was)} and {len(off)} rows)")
        detail[r] = {"off": got[0][1], "on": got[1][1], "lost_frames": len(lost), "pictures_changed": len(pics), "syncs": len(off),
                     "game_stop_pieces": (per[0][r].get("mp") or {}).get("sprites_dropped"),
                     "game_stop_pieces_on": (per[1][r].get("mp") or {}).get("sprites_dropped")}
    if not total[0].get("lost"):
        bad.append("control: with unlimited_sprites=0 no sprite was lost, so these runs show nothing")
    if total[1].get("lost"):
        bad.append(f"with unlimited_sprites=1 sprites are lost on {total[1]['lost']} rows")
    for k in (0, 1):
        if total[k].get("stray"):
            bad.append(f"unlimited_sprites={k}: {total[k]['stray']} sprite pixels the check's reading of the table lacks")
    if a.against and not compared:
        bad.append(f"--against {a.against}: none of these runs is there")
    summary = {"runs": len(runs), "off": total[0], "on": total[1],
               "frames_that_lost_sprites": sum(d["lost_frames"] for d in detail.values()),
               "runs_that_lost_sprites": sum(d["lost_frames"] > 0 for d in detail.values()),
               "pictures_changed": sum(d["pictures_changed"] for d in detail.values()),
               "sync_rows": sum(d["syncs"] for d in detail.values()),
               "runs_the_games_stop_cut": {r: d["game_stop_pieces"] for r, d in detail.items() if d["game_stop_pieces"]},
               "runs_against": compared, "failures": bad}
    (out / "spritecheck.json").write_text(json.dumps({**summary, "per_run": detail}, indent=1), encoding="utf-8")
    print(json.dumps(summary, indent=1))
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
