"""Every level played with two players, at random, against the original's code (docs/NOTES.md "Two players in every level").

    uv run tools/coopcheck.py OUT [--only boot,1,42] [--seeds 1,2] [--play 3600] [--no-control] [--exe EXE] [--fresh]

The corpus has two players alive in one run and one level only. Each case here starts a new game at a stage (the starts
of tools/ws_warp.py --all, and power-on), brings both players in through the select, then plays both pads at random for
--play frames (at two players the game makes 30 a second: 3,600 are two minutes). Two runners play it:
  the port       XMen2Native, every option off, --scene N
  the reference  XMen2SteppedGen: the recompiled 68000 code, none of the C, XMEN2_FIRST_SCENE=N (game/xmen2_spec.c)
A case passes when neither stops, to the end, and every sync row (RAM, VRAM, CRAM, VSRAM) is equal until the last of the two
is dead: from there the original reads what was left in a register or on its stack (Boulder_SpawnerTick's x with nobody
alive), which the C can't have. XMEN2_STACK_FRAMES gives a scene's objects on the stack the original's addresses. The
reference may interpret instructions (its count is said): jump table entries of the cartridge the disassembly's labels
lack, run as the 68000 runs them; a dispatch miss fails. A stage passes when its cases do
and together have MIN_BOTH frames in play with both players alive: a dead player stays out until the stage ends, so
one unlucky case may be short. The line of each stage says the levels and the frames with two alive.
The inputs are made here each time from the seed: a probe finds which presses bring both players in (as
tools/mp_inputs.py does), so a changed select or briefing needs nothing new. The seed also picks the characters.
Reference rows are kept in .git/xmen2-cache/coop by the runner's hash and the input (--fresh makes them again).
Controls (on the first stage asked for): with pad 2 unplugged the stage must fail for want of two players; the port
stopped on purpose (XMEN2_STOP_FRAME) while both are alive must fail as a stop; and player 2's pad let go for a second in the
port's run alone must fail on the rows, and not before that second.
Exit 1 on any failure."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import re
import shutil
import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capacity  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402
import mp_inputs  # noqa: E402
import ws_warp  # noqa: E402
import xmen2check  # noqa: E402

PROBE_FRAMES = 6000
MIN_BOTH = 600           # frames in play with both alive a stage needs over its cases: 20 seconds
STACK_FRAMES = "44"      # Game_Main's and Game_SceneLoop's (game/runtime/native_rt.cpp)
TRIES = 4                # ways to join a case tries, the first that brings both in
START, LEFT, RIGHT = 0x80, 0x4, 0x8
# random play: (pad, weight) of a direction held a while, and of what is pressed meanwhile
MOVES = [(0x8, 9), (0x4, 4), (0x0, 3), (0x2, 1), (0x1, 1), (0x9, 2), (0xA, 1), (0x5, 1), (0x6, 1)]
PRESSES = [(0x0, 5), (0x10, 6), (0x20, 5), (0x40, 2), (0x30, 1)]


def stages() -> dict[str, int | None]:
    return {"boot": None, **{str(n): n for n in sorted([*ws_warp.WORLDS.values(), *ws_warp.LATER.values()])}}


def names() -> dict[str, str]:
    return {"boot": "siberia", **{str(n): k for k, n in {**ws_warp.WORLDS, **ws_warp.LATER}.items()}}


def joining(until: int, seed: str) -> list[list[int]]:
    """Frames 1..until: each pad's Start in turn, and before each a few steps of its cursor in the select (the
    characters: which steps, by the seed)."""
    rng = random.Random(f"join {seed}")
    f = [[0, 0] for _ in range(until)]
    for base in range(mp_inputs.FIRST_PRESS, until - 100, 100):
        for p in (0, 1):
            for k in range(rng.randrange(4)):
                step = rng.choice((LEFT, RIGHT))
                for i in range(4):
                    f[base + 8 * k + i - 1][p] = step
            for i in range(4):   # 25 frames apart, as mp_inputs.py: the select ends ~35 after the last who joined
                f[base + 30 + 25 * p + i - 1][p] = START
    return f


def at_random(n: int, seed: str) -> list[int]:
    """n frames of one pad: a direction held 8-60 frames, buttons tapped on the way. No Start: it would pause."""
    rng, out = random.Random(seed), []
    while len(out) < n:
        move = rng.choices(*zip(*MOVES))[0]
        left = rng.randrange(8, 61)
        while left > 0:
            hold, rest = rng.randrange(2, 7), rng.randrange(2, 11)
            out += [move | rng.choices(*zip(*PRESSES))[0]] * hold + [move] * rest
            left -= hold + rest
    return out[:n]


def in_play(log: str, frames: int) -> tuple[list[tuple[int, int, int, int]], Counter]:
    """XMEN2_MP_LOG's changes (frame, scene, level loop, who is alive), and per scene the frames with both alive"""
    ev = [(int(f), int(s), int(lp), int(a, 16)) for f, s, lp, a in mp_inputs.LOG.findall(log)]
    both: Counter = Counter()
    for (f, s, lp, a), nxt in zip(ev, [*[e[0] for e in ev[1:]], frames + 1]):
        if lp and a == 3:
            both[s] += nxt - f
    return ev, both


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--only", default="", help="boot and/or scene numbers, comma-separated")
    ap.add_argument("--seeds", default="1,2")
    ap.add_argument("--play", type=int, default=3600)
    ap.add_argument("--exe", default="", help="another XMen2Native")
    ap.add_argument("--no-control", action="store_true")
    ap.add_argument("--fresh", action="store_true")
    ap.add_argument("--jobs", type=int, default=capacity.jobs()[0])
    a = ap.parse_args()
    every, name = stages(), names()
    only = a.only.split(",") if a.only else list(every)
    if bad := [n for n in only if n not in every]:
        sys.exit(f"no stage start {bad[0]}: {', '.join(every)}")
    seeds = [int(s) for s in a.seeds.split(",")]
    port = Path(a.exe).resolve() if a.exe else xmen2check.exe_path(xmen2check.NATIVE_EXE)
    ref = xmen2check.exe_path(xmen2check.STEPPED_GEN_EXE)
    for e in (port, ref):
        if not e.is_file():
            sys.exit(f"no runner at {e}: run `xmen2check.py build`")
    out = Path(a.out).resolve()
    if out.exists():
        if not (out / "coopcheck.json").is_file() and any(out.iterdir()):
            sys.exit(f"{out} is not empty and not this check's: give another folder")
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / "coopcheck.json").write_text("{}\n")
    rom, ref_sha = str(common.ensure_rom()), harness.file_sha1(ref)
    cache = harness.cache_root() / "coop"
    gate = common.MemGate()

    def play(d: Path, exe: Path, script: Path, scene: int | None, frames: int, env: dict | None = None) -> tuple[int, str]:
        """a run in a folder of its own, its rows in D/sync.csv -> (exit code, its log)"""
        run_dir = d / "runner"
        run_dir.mkdir(parents=True)
        xmen2check.copy_runner(exe, run_dir)
        e = {**os.environ, "GENESIS_NO_LAUNCHER": "1", "SDL_AUDIODRIVER": "dummy",
             "XMEN2_NO_MESSAGEBOX": "1", "XMEN2_RECORD": "0", "LOCALAPPDATA": str(d), "XDG_STATE_HOME": str(d),
             "XMEN2_CRASH_REPORTS": str(d / "crash-reports"), "XMEN2_SYNC_CSV": str(d / "sync.csv")}
        for k in ("GENESIS_REPLAY_IN", "XMEN2_STOP_FRAME", "XMEN2_STACK_FRAMES", "XMEN2_MP_LOG", "XMEN2_FIRST_SCENE", "XMEN2_DEBUG_SCENE"):
            e.pop(k, None)
        cmd = [str(run_dir / exe.name), rom, "--benchmark", str(frames), "--input-script", str(script),
               "--fresh-evidence", "--no-render"]
        if exe == port:
            e.update(XMEN2_MP_LOG="1", XMEN2_STACK_FRAMES=STACK_FRAMES)
            cmd += [] if scene is None else ["--scene", str(scene)]
        elif scene is not None:
            e["XMEN2_FIRST_SCENE"] = str(scene)
        with gate:
            r = subprocess.run(cmd, env={**e, **(env or {})}, cwd=run_dir, capture_output=True, text=True,
                               errors="replace", timeout=900)
        (d / "runner.log").write_text(r.stderr, encoding="utf-8")
        shutil.rmtree(run_dir, ignore_errors=True)
        return r.returncode, r.stderr

    def stopped(who: str, rc: int, log: str, d: Path, frames: int) -> str | None:
        rows = xmen2check.csv_rows(d / "sync.csv")
        if rc:
            said = [ln for ln in log.splitlines() if ln.strip() and not ln.startswith(("[mp]", "[diag]"))]
            why = next((ln for ln in said if re.search(r"fatal|refus|stopp|crash|exception", ln, re.I)), (said or ["no message"])[-1])
            return f"{who} stopped after {rows} frames (exit {rc}): {why.strip()[:200]}"
        return None if rows >= frames else f"{who} wrote {rows} rows of {frames}"

    def reference(d: Path, script: Path, scene: int | None, frames: int) -> tuple[Path, str | None]:
        """the reference's rows for this input, played once per runner and input"""
        key = hashlib.sha1(f"{ref_sha}|{harness.file_sha1(script)}|{scene}|{frames}".encode()).hexdigest()[:20]
        kept = cache / f"{key}.csv"
        if kept.is_file() and not a.fresh:
            return kept, None
        rc, log = play(d, ref, script, scene, frames)
        if bad := stopped("the reference", rc, log, d, frames):
            return d / "sync.csv", bad
        c = re.search(r"\[xmen2\] counters (\{.*\})", log)
        c = json.loads(c.group(1)) if c else {}
        if c.get("dispatch_misses") != 0:
            return d / "sync.csv", f"the reference's dispatch misses: {c.get('dispatch_misses')}"
        if c.get("interp_instructions"):
            print(f"  (stage {d.parent.name}: the reference interpreted {c['interp_instructions']} instructions)", flush=True)
        cache.mkdir(parents=True, exist_ok=True)
        tmp = cache / f"{key}.{os.getpid()}.{d.parent.name}.tmp"
        shutil.copyfile(d / "sync.csv", tmp)
        os.replace(tmp, kept)
        return kept, None

    def differs(ref_csv: Path, got_csv: Path, end: int) -> str | None:
        """the first of the first `end` rows that is not the reference's"""
        want, got = harness.sync_rows(ref_csv), harness.sync_rows(got_csv)
        for s in range(1, end + 1):
            if s not in want or s not in got:
                return f"sync {s} missing"
            if want[s] != got[s]:
                return f"first divergence sync {s}: " + ", ".join(c for c, x, y in zip(harness.COMPARED, got[s], want[s]) if x != y)
        return None

    def make(d: Path, scene: int | None, seed: int) -> tuple[list[list[int]], int, str | None]:
        """the case's pads: the presses that bring both in, then random play -> (pads, the frame both are in, what failed)"""
        d.mkdir(parents=True)
        for k in range(TRIES):
            pads = joining(PROBE_FRAMES, f"{seed}.{k}")
            script, at = d / f"probe{k}.input", d / f"probe{k}"
            mp_inputs.write_input(script, pads)
            rc, log = play(at, port, script, scene, PROBE_FRAMES)
            if bad := stopped("the port", rc, log, at, PROBE_FRAMES):
                return pads, 0, f"joining: {bad}"
            ev, _ = in_play(log, PROBE_FRAMES)
            both = next((f for f, _s, lp, al in ev if lp and al == 3), 0)
            if both:
                break
        if not both:
            return pads, 0, f"the two players never came in (last: {ev[-1] if ev else None})"
        # the presses that count end with the select, the last time a loop ended before both were in (mp_inputs.make);
        # at power-on player 2 joins in play: its press whole
        ends = [f for (f, _s, lp, _a), (_f0, _s0, lp0, _a0) in zip(ev[1:], ev) if lp == 0 and lp0 == 1 and f <= both]
        cut = both + 4 if scene is None or not ends else ends[-1]
        rnd = [at_random(a.play, f"play {scene} {seed} {p}") for p in (0, 1)]
        return pads[:cut] + [[0, 0]] * max(0, both - cut) + [list(x) for x in zip(*rnd)], both, None

    def case(d: Path, stage: str, seed: int, control: str = "") -> dict:
        """-> {bad: what is wrong ("" if nothing), rows compared, both: {scene: frames}, in: the frame both are in}"""
        scene = every[stage]
        pads, both_in, bad = make(d, scene, seed)
        res = {"bad": bad or "", "rows": 0, "both": {}, "in": both_in, "at": 0}
        if bad:
            return res
        if control == "one pad":
            pads = [[p[0], 0] for p in pads]
        script, port_script, env = d / "case.input", d / "case.input", {}
        mp_inputs.write_input(script, pads)
        res["at"] = at = both_in + 200
        if control == "stop":
            env["XMEN2_STOP_FRAME"] = str(at)
        elif control == "pad let go":
            port_script = d / "port.input"
            mp_inputs.write_input(port_script, [[p[0], 0] if at <= i <= at + 60 else p for i, p in enumerate(pads, 1)])
        rc, log = play(d / "port", port, port_script, scene, len(pads), env)
        ev, both = in_play(log, len(pads))
        # the last death: nobody alive in a level's loop after both were in
        end = next((f for f, _s, lp, al in ev if f > both_in and lp and not al), len(pads) + 1) - 1
        res["both"] = dict(both)
        if bad := stopped("the port", rc, log, d / "port", len(pads)):
            res["bad"] = bad
            return res
        rows, bad = reference(d / "ref", script, scene, len(pads))
        res["bad"] = bad or differs(rows, d / "port" / "sync.csv", end) or ""
        if not res["bad"]:
            res["rows"] = end
            shutil.rmtree(d, ignore_errors=True)
        return res

    t0, fails, res = time.time(), [], {}
    controls = {} if a.no_control else {c: only[0] for c in ("one pad", "stop", "pad let go")}
    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        jobs = {(s, seed): pool.submit(case, out / f"{s}-{seed}", s, seed) for s in only for seed in seeds}
        ctl = {c: pool.submit(case, out / f"control-{c.replace(' ', '-')}", s, seeds[0], c) for c, s in controls.items()}
        for s in only:
            got = {seed: jobs[s, seed].result() for seed in seeds}
            both = sum((Counter(g["both"]) for g in got.values()), Counter())
            bad = [f"seed {seed}: {g['bad']}" for seed, g in got.items() if g["bad"]]
            if not bad and sum(both.values()) < MIN_BOTH:
                bad.append(f"two players alive in {sum(both.values())} frames of play, {MIN_BOTH} needed")
            said = (f"{sum(g['rows'] for g in got.values())} rows equal, two alive in "
                    + (", ".join(f"scene {k}: {v}" for k, v in sorted(both.items())) or "none"))
            res[s] = {"stage": name[s], "bad": bad, "both": both, "cases": got}
            print(f"{'FAIL' if bad else 'PASS'}  {s} {name[s]}: {'; '.join(bad) + ' (' + said + ')' if bad else said}", flush=True)
            fails += [s] if bad else []
        for c, f in ctl.items():
            g = f.result()
            m = re.search(r"first divergence sync (\d+)", g["bad"])
            caught = {"one pad": bool(g["rows"]) and not g["bad"] and sum(g["both"].values()) < MIN_BOTH,
                      "stop": g["bad"].startswith("the port stopped"),
                      "pad let go": bool(m) and int(m.group(1)) >= g["at"]}[c]
            said = g["bad"] or f"two alive in {sum(g['both'].values())} frames"
            res[f"control {c}"] = {"caught": caught, **g}
            print(f"{'PASS' if caught else 'FAIL'}  control, {c}: {'caught' if caught else 'NOT caught'} ({said})", flush=True)
            fails += [] if caught else [f"control {c}"]
    (out / "coopcheck.json").write_text(json.dumps(res, indent=1) + "\n")
    print(f"coopcheck: {len(res) - len(fails)} of {len(res)} pass, {len(only)} stages x {len(seeds)} seeds, "
          f"{sum(r['rows'] for s in only for r in res[s]['cases'].values())} rows, "
          f"{sum(sum(res[s]['both'].values()) for s in only)} with two alive, {time.time() - t0:.0f} s"
          + (f"; FAILED: {', '.join(fails)}" if fails else ""))
    return 1 if fails else 0


if __name__ == "__main__":
    raise SystemExit(main())
