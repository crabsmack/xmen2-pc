"""Two builds' pictures compared frame by frame (docs/NOTES.md "Two builds' pictures").

    uv run tools/picturediff.py OUT --old v1.11.0.zip [--new EXE] [--runs tas,boot,scene1,...] [--modes 16:9,0]
        [--shots 4]
    uv run tools/picturediff.py OUT --control SCENE

docs/presentation_ref.json says that a run's pictures changed and in which thousand rows; once a change is meant,
`phase.py accept-presentation` takes the whole new reference, so a second, unmeant difference goes in with it. This
says which frames differ, on which screen and where in the picture. Run it before accept-presentation (its last lines
go in the --reason) and before a release that changes the picture, with the previous release as --old. Only the
screens the change meant to touch may be in the list.

--old, --new: a program, a folder or a release zip with one (--new: this checkout's build). Both play, for each value
of widescreen in --modes and with high_fps off, the TAS and the stage inputs (game/mp_inputs, four players, as phase
7's M4 plays them), and every frame's picture is hashed. For each run, mode and screen with a difference: how many
frames, which, and --shots of them (where the first stretches begin, the middles of the longest) in OUT/diff as
old | new | what changed, with the box of the changed pixels.
A frame's hash is checked against its dump, so what is shown is what was compared.
Not compared: high_fps's pictures in between (tas-144hz), and the sound.

--control SCENE: --new against itself with XMEN2_PICTURE_FAULT=SCENE (16 pixels of the wide view's margin off by one
on that screen; main.cpp logs each frame it does so). The frames that differ must be exactly the frames it logged.
Scene 2 is the first stage's (scene1's): --control 2 --modes 16:9.

OUT/picturediff.json. Exit 0: every picture equal (--control: caught exactly); 1: some differ; 2: not compared."""
from __future__ import annotations

import argparse
import csv
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capacity  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402
import screenshotcheck  # noqa: E402
import xmen2check  # noqa: E402

INPUTS = common.GAME / "mp_inputs"
PROGRAMS = ("XMen2Native.exe", "XMen2.exe") if sys.platform == "win32" else ("XMen2Native", "XMen2")
MP = re.compile(r"^\[mp\] frame (\d+) scene (-?\d+) ", re.M)
WS = re.compile(r"^\[ws\] frame \d+ screen (-?\d+) (.+?)\s*$", re.M)
FAULT = re.compile(r"^\[picture-fault\] frame (\d+)", re.M)
SELECT = "CerebroScreen PlayerSelect"   # also shown under a stage's own scene number, after a death
MARK = "picturediff.json"


class NotCompared(Exception):
    pass


def program(given: str, out: Path) -> Path:
    """The program at GIVEN (a file, a folder or a zip), as the runner of a build folder of its own: OUT/Release/..."""
    src = Path(given).resolve()
    if src.suffix.lower() == ".zip" and src.is_file():
        with zipfile.ZipFile(src) as z:
            z.extractall(out / "zip")
        src = out / "zip"
    if src.is_dir():
        found = [p for n in PROGRAMS for p in sorted(src.rglob(n))]
        if not found:
            raise NotCompared(f"no {' or '.join(PROGRAMS)} in {given}")
        src = found[0]
    if not src.is_file():
        raise NotCompared(f"no program at {given}")
    dst = out / "Release" if sys.platform == "win32" else out
    dst.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst / xmen2check.NATIVE_EXE)
    for f in src.parent.iterdir():
        if f.suffix.lower() in (".dll", ".so"):
            shutil.copy2(f, dst / f.name)
    return dst / xmen2check.NATIVE_EXE


def version(exe: str) -> str:
    """what build.txt beside a program (or in its zip) says, else its name"""
    p = Path(exe)
    try:
        if p.suffix.lower() == ".zip":
            with zipfile.ZipFile(p) as z:
                n = next(n for n in z.namelist() if n.rsplit("/", 1)[-1] == "build.txt")
                return z.read(n).decode().split()[0]
        return ((p if p.is_dir() else p.parent) / "build.txt").read_text().split()[0]
    except (OSError, StopIteration, IndexError):
        return p.name


def built() -> str:
    """this checkout's build, by its commit"""
    r = subprocess.run(["git", "-C", str(common.ROOT), "describe", "--tags", "--always", "--dirty"], capture_output=True, text=True)
    return r.stdout.strip() or "this checkout"


def spans(frames: list[int]) -> list[tuple[int, int]]:
    out: list[list[int]] = []
    for f in frames:
        if out and f == out[-1][1] + 1:
            out[-1][1] = f
        else:
            out.append([f, f])
    return [(a, b) for a, b in out]


def said(sp: list[tuple[int, int]], most: int = 6) -> str:
    s = ", ".join(f"{a:,}" if a == b else f"{a:,}-{b:,}" for a, b in sp[:most])
    return s + (f" and {len(sp) - most} more" if len(sp) > most else "")


def bmp(p: Path) -> tuple[int, int, bytes]:
    """an SDL screenshot: width, height, RGB rows from the top"""
    b = p.read_bytes()
    at, w, h, bits = struct.unpack_from("<I", b, 10)[0], *struct.unpack_from("<ii", b, 18), struct.unpack_from("<H", b, 28)[0]
    if b[:2] != b"BM" or bits not in (24, 32):
        raise NotCompared(f"{p}: not a 24- or 32-bit BMP")
    n, row, rgb = bits // 8, (w * bits // 8 + 3) & ~3, bytearray()
    for y in range(abs(h)):
        o = at + row * (abs(h) - 1 - y if h > 0 else y)
        line, px = b[o:o + w * n], bytearray(w * 3)
        px[0::3], px[1::3], px[2::3] = line[2::n], line[1::n], line[0::n]
        rgb += px
    return w, abs(h), bytes(rgb)


def side_by_side(old: tuple[int, int, bytes], new: tuple[int, int, bytes], p: Path) -> str:
    """old | new | the changed pixels white on the new picture dimmed, as a PNG; the box of what changed"""
    if old[:2] != new[:2]:
        parts, box = [old, new], f"{old[0]}x{old[1]} is now {new[0]}x{new[1]}"
    else:
        w, h, a = old
        b = new[2]
        dim, xs, ys, n = bytearray(v // 3 for v in b), [], [], 0
        for i in range(0, len(a), 3):
            if a[i:i + 3] != b[i:i + 3]:
                dim[i:i + 3] = b"\xff\xff\xff"
                xs.append(i // 3 % w)
                ys.append(i // 3 // w)
                n += 1
        parts = [old, new, (w, h, bytes(dim))]
        box = f"{n:,} pixels, x {min(xs)}-{max(xs)}, y {min(ys)}-{max(ys)} of {w}x{h}" if n else "no pixel"
    high = max(q[1] for q in parts)
    gap = b"\xff\x00\xff" * 4
    rows = b"".join(b"\0" + gap.join(q[2][y * q[0] * 3:(y + 1) * q[0] * 3] if y < q[1] else bytes(q[0] * 3) for q in parts)
                    for y in range(high))
    wide = sum(q[0] for q in parts) + 4 * (len(parts) - 1)
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))  # noqa: E731
    p.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", wide, high, 8, 2, 0, 0, 0))
                  + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))
    return box


class Side:
    """one build, played through xmen2check.py from a build folder of its own"""

    def __init__(self, name: str, exe: Path, out: Path, refs: Path, extra: str, env: dict):
        self.name, self.exe, self.out, self.refs, self.extra = name, exe, out, refs, extra
        build = exe.parent.parent if sys.platform == "win32" else exe.parent
        self.env = {k: v for k, v in os.environ.items() if k not in ("XMEN2_SHOTS", "XMEN2_CAPTURE", "XMEN2_PICTURE_FAULT")}
        self.env.update({"XMEN2_BUILD": str(build), "XMEN2_NO_MESSAGEBOX": "1", "XMEN2_RECORD": "0", "XMEN2_MP_LOG": "1",
                         "XMEN2_WS_DEBUG": "1", **env})

    def options(self, mode: str, run: str) -> str:
        return f"widescreen={mode},high_fps=0" + ("" if run == "tas" else ",players=4") + (f",{self.extra}" if self.extra else "")

    def dir(self, mode: str, run: str) -> Path:
        return self.out / self.name / mode.replace(":", "x") / run

    def check(self, args: list[str], env: dict | None = None) -> None:
        p = subprocess.run(harness.check_cmd(*args, "--json"), env={**self.env, **(env or {})}, capture_output=True,
                           text=True, errors="replace")
        if p.returncode:
            res = harness.last_json(p.stdout) or {}
            why = "; ".join(str(v.get("error")) for v in (res.get("per_run") or {}).values()) or p.stderr.strip()[-600:]
            raise NotCompared(f"{self.name}: {why}")

    def trace_args(self, mode: str, run: str, d: Path) -> list[str]:
        a = ["trace", "--mode", "native", "--run", run, "--out", str(d), "--options", self.options(mode, run)]
        if run == "tas":
            return [*a, "--input", str(self.refs / "tas.input"), "--replay", str(self.refs / "tas-recomp-sync")]
        return [*a, "--input", str(INPUTS / f"{run}.input"), "--session", "1",
                *(["--scene", run[5:]] if run != "boot" else [])]

    def play(self, mode: str, run: str, jobs: int) -> None:
        """every frame's picture hashed: the long TAS in segments side by side, a stage input as one process"""
        d = self.dir(mode, run)
        d.mkdir(parents=True)
        if run != "tas":
            return self.check([*self.trace_args(mode, run, d), "--fb"])
        spec = d.parent / "tas.json"
        spec.write_text(json.dumps([{"run": "tas", "input": str(self.refs / "tas.input"),
                                     "replay": str(self.refs / "tas-recomp-sync"), "out": str(d)}]), encoding="utf-8")
        self.check(["trace-group", "--runs", str(spec), "--jobs", str(jobs), "--fb", "--options", self.options(mode, run)])

    def rows(self, mode: str, run: str) -> tuple[list[str], list[str]]:
        """per frame, from 1: the picture's hash, the game's RAM"""
        with open(self.dir(mode, run) / "sync.csv", newline="", buffering=common.READ_BUF) as f:
            got = [(r["fb_fnv1a64"].upper(), r["ram_crc32"].lower()) for r in csv.DictReader(f)]
        if not got:
            raise NotCompared(f"{self.name}: {run} in {mode}: no frame was hashed")
        if len({p for p, _ in got}) < 2:
            raise NotCompared(f"{self.name}: {run} in {mode}: every picture has the same hash")
        return [p for p, _ in got], [r for _, r in got]

    def log(self, mode: str, run: str) -> str:
        return (self.dir(mode, run) / "runner.log").read_text(errors="replace")

    def shots(self, mode: str, run: str, frames: list[int]) -> Path:
        """the pictures of those frames, from power-on"""
        d = self.out / "shots" / self.name / mode.replace(":", "x") / run
        d.mkdir(parents=True)
        self.check([*self.trace_args(mode, run, d), "--frames", str(max(frames))],
                   {"XMEN2_SHOTS": ",".join(map(str, frames)), "XMEN2_DUMP_DIR": str(d)})
        return d


def scenes_of(log: str, n: int) -> list[int]:
    """The scene each picture shows (index 0 = frame 1). A frame's picture is drawn as it begins, from the game as the
    frame before left it; the log's line has the scene at a frame's end."""
    at = {int(f) + 1: int(s) for f, s in MP.findall(log)}
    out, cur = [], -1
    for f in range(1, n + 1):
        cur = at.get(f, cur)
        out.append(cur)
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    ap.add_argument("--old", default="", help="the previous release: its zip, folder or program")
    ap.add_argument("--new", default="", help="default: this checkout's build")
    ap.add_argument("--runs", default="", help="of tas, boot, scene<N> (default: all)")
    ap.add_argument("--modes", default="16:9,0", help="values of widescreen")
    ap.add_argument("--options", default="", help="more options for both, K=V,...")
    ap.add_argument("--shots", type=int, default=4, help="frames shown per run, mode and screen")
    ap.add_argument("--control", type=int, default=None, metavar="SCENE")
    ap.add_argument("--refs", default="", help="the TAS's input (default $XMEN2_REFS)")
    ap.add_argument("--jobs", type=int, default=capacity.jobs()[0])
    a = ap.parse_args()
    if bool(a.old) == (a.control is not None):
        ap.error("give --old, or --control")
    t0 = time.time()
    have = ["tas", "boot", *sorted((p.stem for p in INPUTS.glob("scene*.input")), key=lambda s: int(s[5:]))]
    runs = a.runs.split(",") if a.runs else have
    if bad := [r for r in runs if r not in have]:
        ap.error(f"no run {bad[0]}: {', '.join(have)}")
    modes = a.modes.split(",")
    out = a.out.resolve()
    if out.exists() and any(out.iterdir()):
        if not (out / MARK).is_file():
            ap.error(f"{out} is not empty and not this tool's: give another folder")
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    (out / MARK).write_text("{}\n")
    refs = harness.refs_dir(a.refs).resolve() if "tas" in runs else Path()
    common.ensure_rom()   # once, before the traces all want it
    try:
        new = a.new or str(xmen2check.exe_path(xmen2check.NATIVE_EXE))
        old = a.old or new
        exes = {"old": program(old, out / "bin" / "old"), "new": program(new, out / "bin" / "new")}
        fault = {} if a.control is None else {"XMEN2_PICTURE_FAULT": str(a.control)}
        sides = [Side(k, exes[k], out, refs, a.options, fault if k == "new" else {}) for k in exes]
        return compare(a, out, sides, runs, modes, [version(e) if e else built() for e in (a.old or a.new, a.new)], t0)
    except NotCompared as e:
        print(f"NOT COMPARED: {e}")
        (out / MARK).write_text(json.dumps({"error": str(e)}, indent=1) + "\n")
        return 2


def compare(a, out: Path, sides: list[Side], runs: list[str], modes: list[str], names: list[str], t0: float) -> int:
    gate = common.MemGate(capacity.need("trace-native")[0])

    def gated(f, *args):
        with gate:
            return f(*args)

    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        for w in [pool.submit(gated, s.play, m, r, 1) for m in modes for r in runs if r != "tas" for s in sides]:
            w.result()
    if "tas" in runs:   # each a pool of its own (trace-group), so one after another
        for m in modes:
            for s in sides:
                s.play(m, "tas", a.jobs)
    scene_names: dict[int, str] = {}
    results, total, control_bad, planted_all = [], 0, [], 0
    for m in modes:
        for r in runs:
            (po, ro), (pn, rn) = (s.rows(m, r) for s in sides)
            if len(po) != len(pn):
                raise NotCompared(f"{r} in {m}: {len(po)} frames in the old build, {len(pn)} in the new")
            logs = [s.log(m, r) for s in sides]
            for n, name in (x for t in logs for x in WS.findall(t)):
                if name != SELECT or int(n) not in scene_names:
                    scene_names[int(n)] = name
            sc = scenes_of(logs[1], len(pn))
            if sc[-1] < 0:
                raise NotCompared(f"{r} in {m}: the log names no scene")
            diff = [i + 1 for i, (x, y) in enumerate(zip(po, pn)) if x != y]
            game = next((i + 1 for i, (x, y) in enumerate(zip(ro, rn)) if x != y), None)
            by: dict[int, list[int]] = {}
            for f in diff:
                by.setdefault(sc[f - 1], []).append(f)
            total += len(pn)
            results.append({"run": r, "mode": m, "frames": len(pn), "differ": len(diff), "game_differs_from": game,
                            "hashes": [po, pn],
                            "screens": [{"scene": k, "frames": sc.count(k), "differ": len(v), "spans": spans(v)}
                                        for k, v in sorted(by.items())]})
            if a.control is not None:
                planted = sorted({int(f) for f in FAULT.findall(logs[1])})
                planted_all += len(planted)
                if diff != planted or [k for k in by if k != a.control]:
                    control_bad.append(f"{r} in {m}: {len(planted)} frames changed, {len(diff)} found")
    want = {}
    for x in results:
        for s in x["screens"]:
            s["shown"] = first_few(s["spans"], a.shots)
            want.setdefault((x["mode"], x["run"]), []).extend(s["shown"])
    want = {k: sorted(v) for k, v in want.items() if v}
    (out / "diff").mkdir()
    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        got = {(k, i): pool.submit(gated, s.shots, *k, v) for k, v in want.items() for i, s in enumerate(sides)}
        folders = {k: w.result() for k, w in got.items()}
    for x in results:
        hashes = x.pop("hashes")
        for s in x["screens"]:
            s["name"] = scene_names.get(s["scene"], "")
            s["shots"] = []
            for f in s["shown"]:
                pics = [bmp(folders[(x["mode"], x["run"]), i] / f"f{f:06}.bmp") for i in (0, 1)]
                for i, p in enumerate(pics):
                    if f"{screenshotcheck.fb_hash(p[2]):016X}" != hashes[i][f - 1]:
                        raise NotCompared(f"{x['run']} in {x['mode']}, frame {f}: the {sides[i].name} build's dump is not the "
                                          f"picture that was hashed")
                png = out / "diff" / f"{x['run']}-{x['mode'].replace(':', 'x')}-scene{s['scene']}-{f:06}.png"
                s["shots"].append({"frame": f, "png": png.name, "changed": side_by_side(*pics, png)})
            del s["shown"]
    shutil.rmtree(out / "shots", ignore_errors=True)
    n = sum(x["differ"] for x in results)
    for x in results:
        if x["differ"] or x["game_differs_from"]:
            print(f"{x['run']} in {x['mode']}: {x['differ']:,} of {x['frames']:,} frames differ"
                  + (f"; the game's own RAM differs from frame {x['game_differs_from']:,}" if x["game_differs_from"] else ""))
        for s in x["screens"]:
            print(f"  scene {s['scene']} {s['name']}: {s['differ']:,} of {s['frames']:,}, frames {said(s['spans'])}")
            for h in s["shots"]:
                print(f"    {h['frame']:,}: {h['changed']}; diff/{h['png']}")
    where = sorted({(s["scene"], s["name"]) for x in results for s in x["screens"]})
    res = {"old": names[0], "new": names[1], "modes": modes, "options": a.options, "frames": total, "differ": n, "runs": results,
           "exe_sha1": [common.sha1(s.exe) for s in sides]}
    line = f"{len(runs)} runs in widescreen {' and '.join(modes)}, {total:,} frames, {names[0]} against {names[1]}: " + (
        f"{n:,} differ, on " + ", ".join(f"scene {k} {name}".strip() for k, name in where) if n else "0 frames differ")
    code = 1 if n else 0
    if a.control is not None:
        if not planted_all:
            control_bad.append(f"scene {a.control} is never wide in these runs: nothing was changed")
        res["control"] = {"scene": a.control, "changed": planted_all, "failures": control_bad}
        line += ("; CONTROL FAILED: " + "; ".join(control_bad)) if control_bad else \
            f"; control: exactly the {planted_all:,} frames changed on scene {a.control}"
        code = 2 if control_bad else 0
    (out / MARK).write_text(json.dumps(res, indent=1) + "\n")
    print(f"picturediff: {line} ({time.time() - t0:.0f} s)")
    return code


def first_few(sp: list[tuple[int, int]], most: int) -> list[int]:
    """In turn: where the first stretches begin, and the middles of the longest (a screen's first frames are often a
    black fade); then the ends."""
    mids = [(b + e) // 2 for b, e in sorted(sp, key=lambda x: x[0] - x[1])]
    got = [f for pair in zip((b for b, _ in sp), mids) for f in pair] + [e for _, e in sp]
    return sorted(list(dict.fromkeys(got))[:most])


if __name__ == "__main__":
    raise SystemExit(main())
