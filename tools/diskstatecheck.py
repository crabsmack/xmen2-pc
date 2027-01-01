"""Quick saves on disk (platform/native/diskstate.cpp; docs/NOTES.md "Quick saves on disk"): a game saved by one run
of the native runner, loaded by another, against the game that went on. Headless.

    uv run tools/diskstatecheck.py [OUT]                # ~1 min: the TAS, two players, four players, the wide game
    uv run tools/diskstatecheck.py --whole              # the whole TAS: 8 saves, each loaded and played to its end
    uv run tools/diskstatecheck.py --levels [N,...]     # every stage (coopcheck.py's two players at random), 2 saves each
    uv run tools/diskstatecheck.py --controls           # each state section left out of the load: must be caught
    uv run tools/diskstatecheck.py --fuzz N             # N damaged files, their checksum put right
    uv run tools/diskstatecheck.py --start              # saves between stages, and another version's files
    uv run tools/diskstatecheck.py --played             # the played loop: paused, Continue's countdown, other options, the
                                                        # loaded session's recording replayed from power-on
    uv run tools/diskstatecheck.py --format [--accept]  # the file's shape against docs/savefile.json
    uv run tools/diskstatecheck.py --other linux|arm64|android   # that build's files and this one's: the same bytes, and
                                                        # each build loads the other's

A case is a script and a runner frame to save at (the writer). A fresh process loads the file at its 30th frame and plays
the same inputs by frame number to the same end (the reader). Every frame after the save is compared: the sync row (work
RAM, VRAM, CRAM, VSRAM, Z80 RAM), the canonical digest, the picture's hash and the hash of its sound (XMEN2_SOUND_ROWS). Programs are copied per run and keep their address layout's randomness, so a host address in a file would show.

--start: a save at the title is refused; a file with no exact place (a briefing's or a player select's, or one cut down
to its `start` chunk) and one of another version (a state chunk's version changed) go on at their stage's opening with the
file's players, set to odd values first.

--fuzz: bytes changed inside chunks, the CRC right again. Refused, loaded, started over, or stopped by the game's own
checks are all fine; a crash is the fault.

--format: one fixed save has the chunks, versions, sizes and bytes of docs/savefile.json. The same version with another
size is a fault: raise that section's version in diskstate.cpp (k_versions), then --accept. The same size with other bytes
is either a changed meaning (raise it too) or only the game or sound playing differently (--accept alone): look which.

Exit 1 on any failure."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capacity  # noqa: E402
import capture  # noqa: E402
import common  # noqa: E402
import coopcheck  # noqa: E402
import harness  # noqa: E402
import mp_inputs  # noqa: E402
import xmen2check  # noqa: E402

LOAD_AT = 30
COUNTDOWN = 3 * 60          # [rewind] countdown's default, in pictures
SECTIONS = ["arena", "players34", "machine", "platform", "sound", "snd2", "snd_music", "snd_parts", "snd_parts34", "p34video"]
FORMAT = common.ROOT / "docs" / "savefile.json"
DEV = "/data/local/tmp/xmen2-saves"
TITLE = [1400, 2400, 3400, 4100, 5600]   # frames of the idle run: the logo, the title, the attract demos
V_SCENE, V_RESUME, V_PLAYERS, V_WHO, V_HEALTH, V_LIVES = 1, 2, 4, 0x10, 0x20, 0x30


def rows(path: Path) -> dict[int, str]:
    """a csv's or the [FBHASH] log's last line of each frame"""
    out = {}
    if path.is_file():
        for ln in path.read_text().splitlines():
            if ln.startswith("[FBHASH]"):
                out[int(re.search(r"frame=(\d+)", ln).group(1))] = ln
            elif ln[:1].isdigit():
                out[int(ln.split(",")[0])] = ln
    return out


def spans(b: bytes) -> list[tuple[str, int, int, int]]:
    """a file's chunks: (name, where its bytes start, how many, version)"""
    out, at = [], 8
    while at < len(b) - 4:
        ver, n = struct.unpack_from("<II", b, at + 16)
        out.append((b[at:at + 16].rstrip(b"\0").decode(), at + 24, n, ver))
        at += 24 + n
    return out


def chunks(path: Path) -> dict[str, bytes]:
    b = path.read_bytes()
    return {nm: b[at:at + n] for nm, at, n, _v in spans(b)}


def place(path: Path) -> tuple[int, int] | None:
    """(scene, runner frame) of a file's exact place"""
    c = chunks(path).get("place")
    return None if c is None else (struct.unpack_from("<i", c)[0], struct.unpack_from("<I", c, 12)[0])


def starts(path: Path) -> dict[int, int]:
    c = chunks(path)["start"]
    return {k: v for k, v in struct.iter_unpack("<Ii", c)}


def sealed(b: bytes) -> bytes:
    return b + struct.pack("<I", zlib.crc32(b))


class Rig:
    def __init__(self, a):
        self.a = a
        self.exe = Path(a.exe).resolve() if a.exe else xmen2check.exe_path(xmen2check.NATIVE_EXE)
        if not self.exe.is_file():
            sys.exit(f"no runner at {self.exe}: run `xmen2check.py native-build`")
        self.rom = common.ensure_rom()
        self.out = Path(a.out).resolve() if a.out else common.BUILD / "diskstate"
        if self.out.exists() and any(self.out.iterdir()) and not (self.out / "diskstatecheck.json").is_file():
            sys.exit(f"{self.out} is not empty and not this check's: give another folder")
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / "diskstatecheck.json").write_text("{}\n")
        self.gate = common.MemGate()
        self.there = ""

    def fresh(self, *p: str) -> Path:
        d = self.out.joinpath(*(re.sub(r"[^\w.]+", "-", x) for x in p))
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)
        return d

    def script(self, name: str) -> Path:
        """a corpus run's inputs without the EXIT line only the recomp runners take"""
        src = Path(name) if name.endswith(".input") else harness.refs_dir() / f"{name}.input"
        dst = self.out / f"{src.stem}.{os.getpid()}.input"
        if not dst.is_file():
            tmp = dst.with_suffix(".tmp")
            tmp.write_text("".join(ln for ln in src.read_text().splitlines(True) if not ln.strip().upper().startswith("EXIT")), newline="\n")
            tmp.replace(dst)
        return dst

    def env(self, saves: str, d: str, keys: str) -> dict:
        return {"XMEN2_SYNC_CSV": f"{d}/sync.csv", "XMEN2_REWIND_SECONDS": "0", "XMEN2_SAVE_DIR": saves, "XMEN2_HOTKEYS": keys,
                "XMEN2_SOUND_ROWS": f"{d}/sound.csv", "XMEN2_NO_MESSAGEBOX": "1", "XMEN2_RECORD": "0", "XMEN2_CRASH_REPORTS": "0",
                "SDL_AUDIODRIVER": "dummy", "SDL_VIDEODRIVER": "dummy", "GENESIS_NO_LAUNCHER": "1"}

    def run(self, d: Path, c: dict, frames: int, saves: Path, keys: str, more: dict | None = None, there: bool = False,
            opts: str | None = None) -> int:
        """one run -> its exit code; D has sync.csv, digest.csv, fb.log, sound.csv, runner.log"""
        d.mkdir(parents=True, exist_ok=True)
        opts = c["opts"] if opts is None else opts

        def args(p) -> list[str]:
            return [p(self.rom), "--benchmark", str(frames), "--input-script", p(c["script"]), "--session", "1", "--digest",
                    p(d / "digest.csv"), "--hash-frames", "1", "--hash-out", p(d / "fb.log"), "--record-inputs", p(d / "played.input"),
                    *(["--scene", str(c["scene"])] if c.get("scene") is not None else []), *(["--options", opts] if opts else [])]
        with self.gate:
            if there:
                return self.run_there(d, args, saves, keys, more or {})
            rd = d / "runner"
            rd.mkdir(exist_ok=True)
            for f in [self.exe, *self.exe.parent.glob("*.dll")]:
                shutil.copy2(f, rd / f.name)
            with open(d / "runner.log", "w", encoding="utf-8", errors="replace") as lf:
                r = subprocess.run([str(rd / self.exe.name), *args(str)], cwd=rd, stdout=lf, stderr=subprocess.STDOUT, timeout=1800,
                                   env={**os.environ, **xmen2check.crash_env(self.exe), **self.env(str(saves), str(d), keys), **(more or {})})
            shutil.rmtree(rd, ignore_errors=True)
            return r.returncode

    # ---- the other builds (--other)
    def other(self, which: str) -> None:
        self.kind = which
        if which == "android":
            if not os.environ.get("ANDROID_SERIAL", "").startswith("emulator-"):
                sys.exit("--other android: set ANDROID_SERIAL to an emulator (never someone's phone)")
            import android_build
            exe = Path(self.a.there) if self.a.there else android_build.OUT / "cli" / "XMen2Native"
            self.adb("shell", f"rm -rf {DEV} && mkdir -p {DEV}")
            self.adb("push", str(exe), f"{DEV}/XMen2Native")
            self.adb("push", str(self.rom), f"{DEV}/rom.bin")
            self.adb("shell", f"chmod 755 {DEV}/XMen2Native")
            return
        if which == "arm64" and not self.a.there:
            sys.exit("--other arm64: --there PROGRAM, a cross-compiled XMen2Native as WSL names it (NOTES \"Quick saves on disk\")")
        self.there = ("qemu-aarch64 -L /usr/aarch64-linux-gnu " if which == "arm64" else "") + (self.a.there or f"{xmen2check.linux_native_dir()}/XMen2Native")

    def adb(self, *a: str) -> str:
        r = subprocess.run(["adb", *a], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=1800,
                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if r.returncode:
            sys.exit(f"adb {a[0]}: {(r.stderr or r.stdout).strip()[-300:]}")
        return r.stdout

    def run_there(self, d: Path, args, saves: Path, keys: str, more: dict) -> int:
        if self.kind != "android":
            w = xmen2check.wsl_path
            e = {**self.env(w(saves), w(d), keys), **more}
            sh = " ".join(f"{k}='{v}'" for k, v in e.items())
            line = " ".join(x if x.startswith("--") else f"'{x}'" for x in args(lambda p: w(Path(p))))
            return xmen2check.wsl_run(f"cd '{w(d)}' && {sh} {self.there} {line} > runner.log 2>&1").returncode
        w = f"{DEV}/{d.parent.name}-{d.name}"
        self.adb("shell", f"rm -rf {w} && mkdir -p {w}/saves")
        for f in saves.glob("*.x2save"):
            self.adb("push", str(f), f"{w}/saves/{f.name}")
        mine = {str(self.rom): "../rom.bin"}

        def p(x) -> str:
            x = Path(x)
            if str(x) in mine:
                return mine[str(x)]
            if x.is_file():
                self.adb("push", str(x), f"{w}/{x.name}")
            return x.name
        e = {**self.env(f"{w}/saves", ".", keys), **more}
        line = " ".join(x if x.startswith("--") else f"'{x}'" for x in args(p))
        out = self.adb("shell", f"cd {w} && " + " ".join(f"{k}='{v}'" for k, v in e.items()) + f" ../XMen2Native {line} > runner.log 2>&1; echo rc=$?")
        for f in ("sync.csv", "digest.csv", "fb.log", "sound.csv", "runner.log"):
            self.adb("pull", f"{w}/{f}", str(d / f))
        for f in self.adb("shell", f"ls {w}/saves").split():
            self.adb("pull", f"{w}/saves/{f}", str(saves / f))
        self.adb("shell", f"rm -rf {w}")
        return int(out.strip().rsplit("rc=", 1)[1])

    # ---- a case
    def writer(self, c: dict, there: bool = False, tag: str = "") -> dict:
        d = self.fresh("runs", c["name"] + tag + ("-there" if there else ""))
        (d / "saves").mkdir()
        rc = self.run(d / "writer", c, c["end"], d / "saves", ",".join(f"{s}:slot{k + 1},{s}:save" for k, s in enumerate(c["at"])), there=there)
        files = [d / "saves" / f"slot{k + 1}.x2save" for k in range(len(c["at"]))]
        w = {**c, "dir": d, "files": files, "bad": ""}
        if rc or not all(f.is_file() for f in files):
            log = (d / "writer" / "runner.log").read_text(errors="replace")
            w["bad"] = f"the writer (exit {rc}): " + "; ".join([ln for ln in log.splitlines() if ln.strip() and "counters" not in ln][-3:])[-400:]
        return w

    def reader(self, w: dict, k: int, more: dict | None = None, tag: str = "", file: Path | None = None, there: bool = False,
               opts: str | None = None, kinds: str = "sync,digest,picture,sound") -> dict:
        d = w["dir"] / f"reader{k + 1}{tag}"
        (d / "saves").mkdir(parents=True)
        shutil.copy(file or w["files"][k], d / "saves" / "slot1.x2save")
        at = place(d / "saves" / "slot1.x2save")
        res = {"case": f"{w['name']}, save at {w['at'][k]}", "bad": {}, "compared": 0, "load": {}, "dir": d}
        if at is None:
            res["bad"]["file"] = "no exact place"
            return res
        rc = self.run(d, w, w["end"], d / "saves", f"{LOAD_AT}:slot1,{LOAD_AT}:load", more, there, opts)
        log = (d / "runner.log").read_text(errors="replace")
        m = re.search(r'"disk": (\{[^}]*\})', log)
        res["load"] = json.loads(m.group(1)) if m else {}
        if "[rewind] LOADED SLOT" not in log or res["load"].get("reads") != 1:
            res["bad"]["load"] = (re.findall(r"\[(?:disk|rewind|native|crash)\] .*", log) or ["no load"])[-1]
            return res
        first = at[1] + 1
        res["compared"] = w["end"] - at[1]
        for kind, f in (("sync", "sync.csv"), ("digest", "digest.csv"), ("picture", "fb.log"), ("sound", "sound.csv")):
            if kind not in kinds:
                continue
            a, b = rows(w["dir"] / "writer" / f), rows(d / f)
            off = next((n for n in range(first, w["end"] + 1) if a.get(n) is None or a.get(n) != b.get(n)), None)
            if off is not None:
                res["bad"][kind] = off
        if rc:
            res["bad"]["exit"] = rc
        if res["compared"] < 120:
            res["bad"]["compared"] = res["compared"]
        for f in ("sound.csv", "sync.csv", "digest.csv"):
            if not res["bad"]:
                (d / f).unlink(missing_ok=True)
        return res

    def level(self, scene: int | None, seed: int, play: int) -> dict:
        """coopcheck.py's start of a stage with two players, then both pads at random"""
        name = f"{'boot' if scene is None else scene}-{seed}"
        d = self.fresh("levels", name)
        pads, both, ev = [], 0, []
        for k in range(coopcheck.TRIES):
            pads = coopcheck.joining(coopcheck.PROBE_FRAMES, f"{seed}.{k}")
            s = d / f"probe{k}.input"
            mp_inputs.write_input(s, pads)
            at = d / f"probe{k}"
            at.mkdir()
            rd = at / "runner"
            rd.mkdir()
            xmen2check.copy_runner(self.exe, rd)
            with self.gate:
                r = subprocess.run([str(rd / self.exe.name), str(self.rom), "--benchmark", str(coopcheck.PROBE_FRAMES), "--input-script", str(s), "--no-render",
                                    *(["--scene", str(scene)] if scene is not None else [])], cwd=rd, capture_output=True, text=True, errors="replace",
                                   env={**os.environ, "SDL_AUDIODRIVER": "dummy", "GENESIS_NO_LAUNCHER": "1", "XMEN2_MP_LOG": "1", "XMEN2_NO_MESSAGEBOX": "1"}, timeout=900)
            shutil.rmtree(rd, ignore_errors=True)
            ev, _ = coopcheck.in_play(r.stderr, coopcheck.PROBE_FRAMES)
            both = next((f for f, _s, lp, al in ev if lp and al == 3), 0)
            if both:
                break
        ends = [f for (f, _s, lp, _a), (_f0, _s0, lp0, _a0) in zip(ev[1:], ev) if lp == 0 and lp0 == 1 and f <= both]
        cut = both + 4 if scene is None or not ends else ends[-1]
        rnd = [coopcheck.at_random(play, f"disk {scene} {seed} {p}") for p in (0, 1)]
        pads = pads[:cut] + [[0, 0]] * max(0, both - cut) + [list(x) for x in zip(*rnd)]
        s = d / "case.input"
        mp_inputs.write_input(s, pads)
        return {"name": f"level-{name}", "script": s, "scene": scene, "opts": "", "end": len(pads), "at": [both + 90, both + play // 2] if both else []}


def cases(rig: Rig) -> list[dict]:
    tas, two = rig.script("tas"), rig.script("scenario-two-player")
    mp = rig.script(str(common.GAME / "mp_inputs" / "scene1.input"))
    return [
        {"name": "tas", "script": tas, "opts": "", "end": 7000, "at": [2500, 3700, 4900, 6300]},
        {"name": "two players", "script": two, "opts": "", "end": 4900, "at": [1500, 3000]},
        {"name": "four players", "script": mp, "scene": 1, "opts": "players=4", "end": 4400, "at": [1900, 2800]},
        {"name": "wide", "script": two, "opts": "widescreen=16:9-gameplay,sample_smooth=1", "end": 4900, "at": [1500, 3000]},
        {"name": "cartridge's sound", "script": tas, "opts": "music_voices=0", "end": 4500, "at": [2500]},
    ]


def diff_chunks(a: dict[str, bytes], b: dict[str, bytes], skip: tuple = ("achievements",)) -> dict:
    return {k: "missing" if k not in b else next((i for i in range(min(len(a[k]), len(b[k]))) if a[k][i] != b[k][i]), "length")
            for k in {**a, **b} if k not in skip and a.get(k, b"") != b.get(k)}


def report(results: list[dict]) -> int:
    bad = 0
    for r in results:
        bad += bool(r["bad"])
        print(f"{'FAIL' if r['bad'] else 'ok  '} {r['case']}: {r['compared']} frames" + (f", first different {r['bad']}" if r["bad"] else "")
              + (f"; loaded in {r['load']['boot_ms']:.0f} ms, {r['load']['boot_frames']} unseen frames" if r["load"] else ""), flush=True)
    return bad


def compare(rig: Rig, todo: list[dict], ex: ThreadPoolExecutor) -> int:
    ws = list(ex.map(rig.writer, todo))
    bad = 0
    for w in ws:
        if w["bad"]:
            bad += 1
            print(f"FAIL {w['name']}: {w['bad']}")
    ws = [w for w in ws if not w["bad"]]
    rs = list(ex.map(lambda t: rig.reader(*t), [(w, k) for w in ws for k in range(len(w["at"]))]))
    bad += report(rs)
    print(f"{len(rs)} loads, {sum(r['compared'] for r in rs)} frames compared, {bad} failed")
    return bad + (not rs)


def whole(rig: Rig) -> list[dict]:
    s = rig.script("tas")
    end = sum(int(x.split()[1]) for x in s.read_text().splitlines() if x.startswith("WAIT ")) - 1
    step = (end - 2500) // 8
    return [{"name": f"the whole TAS {h + 1}", "script": s, "opts": "", "end": end, "at": [2500 + step * (2 * k + h) for k in range(4)]} for h in (0, 1)]


def fuzz(rig: Rig, n: int, ex: ThreadPoolExecutor) -> int:
    ws = list(ex.map(rig.writer, [{**c, "at": c["at"][:1], "end": c["at"][0] + 5} for c in cases(rig)[:4]]))
    rnd, plans = random.Random(rig.a.seed), []
    for i in range(n):
        w = ws[i % len(ws)]
        good = w["files"][0].read_bytes()
        parts = [p for p in spans(good) if p[2]]
        nm, at, ln, _v = parts[(i // len(ws)) % len(parts)]
        if nm == "s.arena":
            ln = 0x10000            # the values: a damaged tag is always refused
        k = rnd.choice([1, 4, 32, 256])
        plans.append((i, w, nm, [(at + rnd.randrange(ln), rnd.choice([0, 0xFF, 0x7F, 0x80, rnd.randrange(256)])) for _ in range(k)]))

    def one(plan) -> tuple[str, str]:
        i, w, nm, edits = plan
        d = rig.fresh("fuzz", str(i))
        (d / "saves").mkdir()
        b = bytearray(w["files"][0].read_bytes()[:-4])
        for o, v in edits:
            b[o] = v
        (d / "saves" / "slot1.x2save").write_bytes(sealed(bytes(b)))
        rc = rig.run(d, w, w["at"][0] + 240, d / "saves", f"{LOAD_AT}:load")
        log = (d / "runner.log").read_text(errors="replace")
        what = ("refused" if "FILE IS DAMAGED" in log else "stage's start" if "Saved by another version" in log and rc == 0 else
                "played" if rc == 0 else f"crash {rc & 0xFFFFFFFF:#x}" if rc < 0 or rc > 255 or "[crash]" in log else f"stopped ({rc})")
        if not what.startswith("crash"):
            shutil.rmtree(d, ignore_errors=True)
        return nm, what + (f" (run {i})" if what.startswith("crash") else "")
    tally: dict[str, dict[str, int]] = {}
    for nm, what in ex.map(one, plans):
        tally.setdefault(nm, {}).setdefault(what, 0)
        tally[nm][what] += 1
    for nm, t in tally.items():
        print(f"  {nm:14} " + ", ".join(f"{k} {v}" for k, v in sorted(t.items())))
    bad = sum(v for t in tally.values() for k, v in t.items() if k.startswith("crash"))
    print(f"{n} damaged files, {bad} crashes")
    return bad


def controls(rig: Rig, ex: ThreadPoolExecutor) -> int:
    ws = list(ex.map(rig.writer, [{**c, "at": c["at"][-1:]} for c in cases(rig)[:4]]))
    jobs = [(w, s) for w in ws for s in SECTIONS]
    seen: dict[str, list[str]] = {s: [] for s in SECTIONS}
    for (w, s), r in zip(jobs, ex.map(lambda t: rig.reader(t[0], 0, {"XMEN2_DISK_SKIP": t[1]}, "-" + t[1]), jobs)):
        if r["bad"]:
            seen[s].append(f"{w['name']} ({', '.join(f'{k} {v}' for k, v in r['bad'].items())})")
    for s, by in seen.items():
        print(f"{'caught  ' if by else 'NOT SEEN'} without {s}: {'; '.join(by)}")
    return sum(not by for by in seen.values())


def start(rig: Rig, ex: ThreadPoolExecutor) -> int:
    stages = [n for n in coopcheck.stages().values() if n is not None]
    bad = n = 0

    def one(scene: int) -> list[tuple[bool, str]]:
        d = rig.fresh("start", str(scene))
        (d / "saves").mkdir()
        pads = coopcheck.joining(1400, f"start {scene}")
        s = d / "w.input"
        mp_inputs.write_input(s, pads)
        c = {"name": str(scene), "script": s, "scene": scene, "opts": "", "end": 1400}
        rc = rig.run(d / "writer", c, 1400, d / "saves", "40:slot1,40:save,1300:slot2,1300:save")
        f = [d / "saves" / f"slot{k}.x2save" for k in (1, 2)]
        if rc or not all(x.is_file() for x in f):
            return [(False, f"scene {scene}: the writer, exit {rc}")]
        first = starts(f[0])
        res = [(place(f[0]) is None and first[V_SCENE] == scene, f"scene {scene}: saved in scene {first[V_SCENE]}, a start only")]
        idle = d / "idle.input"
        mp_inputs.write_input(idle, [[0, 0]] * 400)
        for name, old in (("no exact place", False), ("another version", True)):
            x = d / name.replace(" ", "-")
            (x / "saves").mkdir(parents=True)
            b = bytearray(f[1].read_bytes()[:-4])
            want = {V_WHO: scene % 6, V_HEALTH: 0x345, V_LIVES: 7, V_WHO + 1: 6, V_HEALTH + 1: 0x600, V_LIVES + 1: 1}
            for nm, at, ln, _v in spans(bytes(b) + b"1234"):
                if nm == "start":
                    for i in range(at, at + ln, 8):
                        k = struct.unpack_from("<I", b, i)[0]
                        if k in want:
                            struct.pack_into("<i", b, i + 4, want[k])
                    if not old:
                        b = b[:at + ln]
                        break
                if nm == "s.machine":
                    struct.pack_into("<I", b, at - 8, 999)
            (x / "saves" / "slot1.x2save").write_bytes(sealed(bytes(b)))
            at = LOAD_AT + 1
            rc = rig.run(x / "reader", {**c, "script": idle, "scene": None}, 400, x / "saves", f"{LOAD_AT}:slot1,{LOAD_AT}:load,{at}:slot2,{at}:save,{at + 200}:slot3,{at + 200}:save")
            log = (x / "reader" / "runner.log").read_text(errors="replace")
            g = x / "saves" / "slot2.x2save"
            if rc or not g.is_file():
                res.append((False, f"scene {scene}, {name}: exit {rc}: " + "; ".join(re.findall(r"\[(?:rewind|disk|native|crash)\] .*", log)[-4:])))
                continue
            got, was = starts(g), starts(x / "saves" / "slot1.x2save")
            wrong = {hex(k): (got.get(k), v) for k, v in want.items() if got.get(k) != v}
            if got[V_SCENE] != was[V_SCENE]:
                wrong["scene"] = (got[V_SCENE], was[V_SCENE])
            said = old and place(f[1]) is not None     # a file that never had an exact place: nothing to say
            if ("Saved by another version of the game," in log) != said:
                wrong["message"] = not said
            later = x / "saves" / "slot3.x2save"
            on = later.is_file() and place(later)
            res.append((not wrong, f"scene {scene}, {name}: scene {was[V_SCENE]} from its opening, 200 frames on {'in play' if on else 'not in play yet'}"
                        + (f": {wrong}" if wrong else "")))
        return res
    for rs in ex.map(one, stages):
        for ok, what in rs:
            n += 1
            bad += not ok
            print(f"{'ok  ' if ok else 'FAIL'} {what}", flush=True)
    # the demos and the title: no game to save, and the slot's older file stays
    d = rig.fresh("start", "title")
    (d / "saves").mkdir()
    (d / "saves" / "slot1.x2save").write_bytes(b"mine")
    rc = rig.run(d / "w", {"script": rig.script("idle"), "opts": "", "name": "title"}, 6000, d / "saves", ",".join(f"{n}:save" for n in TITLE))
    log = (d / "w" / "runner.log").read_text(errors="replace")
    ok = rc == 0 and log.count("YOU CAN ONLY SAVE DURING A GAME") == len(TITLE) and (d / "saves" / "slot1.x2save").read_bytes() == b"mine"
    print(f"{'ok  ' if ok else 'FAIL'} {len(TITLE)} saves at the title and in the attract demos are refused, the slot's file stays")
    print(f"{n + 1} checks, {bad + (not ok)} failed")
    return bad + (not ok)


PLAYED = {   # the save while paused, options of the save, options of the load
    "play": (False, "", ""), "paused": (True, "", ""), "four players saved, two asked": (False, "players=4", ""),
}


def played(rig: Rig, name: str) -> tuple[bool, str]:
    """The played loop at 60 frames a second, no window. One run saves slot 1 and goes on to save slot 2; another loads
    slot 1 and plays the same pads on to the same frame, and saves its slot 2; a third does it through Continue, its
    first picture held for the countdown. All three slot 2 files must hold the same state; the loaded run's recording
    must replay from power-on."""
    paused, o1, o2 = PLAYED[name]
    d = rig.fresh("played", name)
    rng, pads = random.Random(3), [[0, 0] for _ in range(1500)]
    for i in range(330, 1500):
        pads[i][0] = pads[i - 1][0] if i % 9 else rng.choice([8, 8, 0x28, 0x18, 4, 0x20])
    save, end = 800, 1300
    if paused:
        for i in range(700, 1000):
            pads[i] = [0, 0]
        for i in (*range(760, 764), *range(860, 864)):
            pads[i][0] = coopcheck.START
    script = d / "case.input"
    mp_inputs.write_input(script, pads)

    def go(tag: str, keys: str, opts: str, *more: str, seconds: str = "60") -> tuple[int, str]:
        rd = d / tag
        rd.mkdir(exist_ok=True)
        for f in [rig.exe, *rig.exe.parent.glob("*.dll")]:
            shutil.copy2(f, rd / f.name)
        env = {**os.environ, **rig.env(str(rd / "saves"), str(rd), keys), "XMEN2_REWIND_SECONDS": seconds, "LOCALAPPDATA": str(rd), "XDG_STATE_HOME": str(rd)}
        with rig.gate:
            r = subprocess.run([str(rd / rig.exe.name), str(rig.rom), "--no-launcher", "--session", "1", "--input-script", str(script), "--quit-after", "1400",
                                "--record-inputs", str(rd / "played.input"), *(["--options", opts] if opts else []), *more], cwd=rd, env=env,
                               capture_output=True, text=True, errors="replace", timeout=600)
        (rd / "runner.log").write_text(r.stderr, encoding="utf-8")
        return r.returncode, r.stderr
    rc, log = go("save", f"{save}:slot1,{save}:save,{end}:slot2,{end}:save", o1)
    one, two = (d / "save" / "saves" / f"slot{k}.x2save" for k in (1, 2))
    if rc or not one.is_file() or not two.is_file() or place(one) is None:
        return False, f"{name}: the saving run, exit {rc}: " + "; ".join(re.findall(r"\[(?:disk|native|rewind|crash)\] .*", log)[-3:])
    at = place(one)[1]
    for t in ("load", "continue"):
        (d / t / "saves").mkdir(parents=True)
        shutil.copy(one, d / t / "saves")
    t1 = LOAD_AT + end - at
    with ThreadPoolExecutor(2) as ex:
        a = ex.submit(go, "load", f"{LOAD_AT}:slot1,{LOAD_AT}:load,{t1}:slot2,{t1}:save", o2)
        b = ex.submit(go, "continue", f"{end - at + 1}:slot2,{end - at + 1}:save", o2, "--continue", "1", seconds="0")
        (rc1, log1), (rc2, log2) = a.result(), b.result()
    want, diff = chunks(two), {}
    for t, rc, log in (("load", rc1, log1), ("continue", rc2, log2)):
        f = d / t / "saves" / "slot2.x2save"
        if rc or not f.is_file():
            diff[t] = f"exit {rc}: " + "; ".join(re.findall(r"\[(?:disk|native|rewind|crash)\] .*", log)[-3:])
        elif x := diff_chunks(want, chunks(f)):
            diff[t] = x
    held = re.findall(r"countdown: (\d+) pictures held", log2)
    if held != [str(COUNTDOWN)] or "countdown" in log1:
        diff["countdown"] = held
    take = d / "load" / "played.input"
    r = subprocess.run([sys.executable, str(common.ROOT / "tools" / "capture.py"), "check", str(take), "--exe", str(rig.exe)], capture_output=True, text=True)
    said = (r.stdout + r.stderr).strip()[-200:]
    if r.returncode:      # (the number of players is the save's: the recording has it)
        diff["replay"] = said
    return not diff, f"{name}: saved at frame {save} (the file: {at}), {end - at} frames on" + (
        f": different, first byte {diff}" if diff else f": the same state loaded and continued ({held[0]} pictures held); the recording: {said.split(': ', 1)[-1]}")


def pauses(rig: Rig) -> tuple[bool, str]:
    """a save while paused writes the last frame played: the same file straight away, after loading that slot again (still
    paused), and after a rewind from later play back into the pause"""
    d = rig.fresh("pauses")
    pads = [[0, 0] for _ in range(1400)]
    for i in (*range(760, 764), *range(860, 864)):
        pads[i][0] = coopcheck.START
    s = d / "case.input"
    mp_inputs.write_input(s, pads)
    c, files = {"name": "pauses", "script": s, "opts": ""}, {}
    for name, keys in (("at once", "820:save"), ("loaded again", "820:slot2,820:save,825:load,830:slot1,830:save"), ("rewound into", "900:rewind80,1000:save")):
        x = d / name.replace(" ", "-")
        (x / "saves").mkdir(parents=True)
        rig.run(x, c, 1100, x / "saves", keys, {"XMEN2_REWIND_SECONDS": "60"})
        f = x / "saves" / "slot1.x2save"
        files[name] = chunks(f) if f.is_file() else {}
        if name == "rewound into":      # the music filter's memory of each channel is not in the rewind's ring
            files[name]["songs"] = files["at once"].get("songs", b"")
        at = place(f) if files[name] else None
    same = all(x == files["at once"] for x in files.values()) and at is not None and 755 < at[1] < 770
    return same, f"paused, saved at once, after loading it again, after a rewind into the pause: {'the same file' if same else {k: diff_chunks(files['at once'], v) for k, v in files.items()}}, frame {at and at[1]}"


def views(rig: Rig) -> list[tuple[bool, str]]:
    """a save loaded by a run with another view: its own to the end of that screen, then the player's; the game itself
    (the canonical digest) the same throughout"""
    res = []
    for o1, o2, w1, w2 in (("widescreen=16:9", "", 400, 320), ("", "widescreen=16:9", 320, 400), ("widescreen=16:10", "widescreen=20:9", 352, 496)):
        c = {"name": f"view {o1 or '4:3'} to {o2 or '4:3'}", "script": rig.script("scenario-options-menu"), "opts": o1, "end": 3500, "at": [800]}   # the next screens at 1,202 and 3,057
        w = rig.writer(c)
        r = rig.reader(w, 0, opts=o2, kinds="digest") if not w["bad"] else {"bad": w["bad"], "compared": 0, "dir": w["dir"]}
        fb = rows(r["dir"] / "fb.log") if (r["dir"] / "fb.log").is_file() else {}
        size = [int(re.search(r"w=(\d+)", fb[n]).group(1)) for n in sorted(fb) if n > 800]
        seen = [x for i, x in enumerate(size) if not i or x != size[i - 1]]
        ok = not r["bad"] and seen == [w1, w2]
        res.append((ok, f"{c['name']}: {r['compared']} frames of the same game, the picture {' then '.join(map(str, seen))} wide" + (f": {r['bad']}" if r["bad"] else "")))
    return res


def shape(rig: Rig, accept: bool) -> int:
    c = {"name": "format", "script": rig.script("tas"), "opts": "", "end": 2510, "at": [2500]}
    w = rig.writer(c)
    if w["bad"]:
        print(f"FAIL {w['bad']}")
        return 1
    b = w["files"][0].read_bytes()
    got = {nm: {"version": v, "bytes": n, "sha256": hashlib.sha256(b[at:at + n]).hexdigest()} for nm, at, n, v in spans(b) if nm != "achievements"}
    new = {"case": "the TAS, frame 2500", "chunks": got}
    if accept:
        FORMAT.write_text(json.dumps(new, indent=1) + "\n", encoding="utf-8", newline="\n")
        print(f"wrote docs/{FORMAT.name}")
        return 0
    old = json.loads(FORMAT.read_text(encoding="utf-8"))
    for k in sorted(set(got) | set(old["chunks"])):
        x, y = old["chunks"].get(k), got.get(k)
        if x != y:
            print(f"FAIL {k}: " + ("a new chunk" if not x else "gone" if not y else
                  f"version {x['version']} -> {y['version']}: --accept" if x["version"] != y["version"] else
                  f"version {x['version']} still, but {x['bytes']} -> {y['bytes']} bytes: raise its version" if x["bytes"] != y["bytes"] else
                  "the same version and size, other bytes: raise its version unless only the game plays differently"))
    if new == old:
        print(f"ok   {len(got)} chunks as in docs/{FORMAT.name}")
    return int(new != old)


def others(rig: Rig, ex: ThreadPoolExecutor) -> int:
    rig.other(rig.a.other)
    todo = [{**c, "at": c["at"][:1], "end": min(c["end"], c["at"][0] + 1500)} for c in cases(rig)]
    here, bad = list(ex.map(rig.writer, todo)), 0
    with ThreadPoolExecutor(max(1, min(4, rig.a.jobs))) as few:
        there = list(few.map(lambda c: rig.writer(c, True), todo))
        for h, t in zip(here, there):
            diff = h["bad"] or t["bad"] or ({} if h["files"][0].read_bytes() == t["files"][0].read_bytes() else diff_chunks(chunks(h["files"][0]), chunks(t["files"][0]), ()))
            bad += bool(diff)
            print(f"{'FAIL' if diff else 'ok  '} {h['name']}: the file of each build" + (f": different, {diff}" if diff else f": the same {h['files'][0].stat().st_size} bytes"), flush=True)
        pairs = [(h, t) for h, t in zip(here, there) if not h["bad"] and not t["bad"]]
        rs = list(ex.map(lambda p: rig.reader(p[0], 0, tag="-theirs", file=p[1]["files"][0]), pairs))
        rs2 = list(few.map(lambda p: rig.reader(p[1], 0, tag="-ours", file=p[0]["files"][0], there=True), pairs))
    for r in rs:
        r["case"] += ", their file loaded here"
    for r in rs2:
        r["case"] += f", this build's file loaded there ({rig.a.other})"
    return bad + report(rs + rs2) + (not pairs)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", default="")
    ap.add_argument("--exe", default="")
    ap.add_argument("--whole", action="store_true")
    ap.add_argument("--levels", nargs="?", const="all")
    ap.add_argument("--play", type=int, default=2400, help="--levels: frames of random play")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--controls", action="store_true")
    ap.add_argument("--fuzz", type=int, default=0)
    ap.add_argument("--start", action="store_true")
    ap.add_argument("--played", action="store_true")
    ap.add_argument("--format", action="store_true")
    ap.add_argument("--accept", action="store_true")
    ap.add_argument("--other", choices=["linux", "arm64", "android"])
    ap.add_argument("--there", default="", help="--other: that build's program, where it isn't the usual place")
    ap.add_argument("--jobs", type=int, default=capacity.jobs()[0])
    a = ap.parse_args()
    t0, rig, bad = time.time(), Rig(a), 0
    with ThreadPoolExecutor(max(1, a.jobs)) as ex:
        if a.format:
            bad = shape(rig, a.accept)
        elif a.fuzz:
            bad = fuzz(rig, a.fuzz, ex)
        elif a.controls:
            bad = controls(rig, ex)
        elif a.start:
            bad = start(rig, ex)
        elif a.other:
            bad = others(rig, ex)
        elif a.played:
            for ok, what in [*ex.map(lambda k: played(rig, k), PLAYED), pauses(rig), *views(rig)]:
                bad += not ok
                print(f"{'ok  ' if ok else 'FAIL'} {what}", flush=True)
        elif a.levels:
            every = coopcheck.stages()
            only = list(every) if a.levels == "all" else a.levels.split(",")
            todo = list(ex.map(lambda s: rig.level(every[s], a.seed, a.play), only))
            for c in [c for c in todo if not c["at"]]:
                bad += 1
                print(f"FAIL {c['name']}: nobody came into play")
            bad += compare(rig, [c for c in todo if c["at"]], ex)
        else:
            todo = whole(rig) if a.whole else cases(rig)
            bad = compare(rig, todo, ex)
            if not a.whole and not bad:   # no host address in the file: another process writes the same one
                w = rig.writer(todo[0], tag=" again")
                same = [f.read_bytes() for f in w["files"]] == [f.read_bytes() for f in (rig.out / "runs" / "tas" / "saves").glob("*.x2save")]
                bad += not same
                print(f"{'ok  ' if same else 'FAIL'} two processes write the same {len(w['files'])} files")
    for f in rig.out.glob(f"*.{os.getpid()}.input"):
        f.unlink()
    print(f"{'pass' if not bad else 'FAILED'}, {time.time() - t0:.0f} s")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
