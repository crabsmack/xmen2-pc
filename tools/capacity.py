"""How much runs at once, from measurements of this machine and not from fixed counts.

    uv run tools/capacity.py                what is known here: the jobs, each kind's memory
    uv run tools/capacity.py measure        measures the throughput (~3 min; an idle machine) and stores it
    uv run tools/capacity.py --selftest     the rules on planted numbers

Two measurements, in one file outside every checkout (~/.cache/xmen2/capacity.json, or XMEN2_CAPACITY), shared
by this repo's tools and xmen2disasm's phase.py (which loads this module from the game repo):

- Throughput -> jobs(): `measure` plays the same trace on 1/4, 1/2, 3/4 and all of the logical CPUs and keeps the
  smallest count within 3% of the best frames a second: past it, more processes only make each one slower. Nothing
  measured on this CPU yet: the logical CPUs less two, said to be a guess. XMEN2_JOBS / PHASE_JOBS override.
- Memory -> need(kind): each runner's peak (its working set, read from the process as it ends) goes into the file
  under its kind (trace-<mode>, group, verify, netplay); the largest recent one x 1.25 is the size a job of that
  kind asks tools/room.py for, which decides when it starts. An unmeasured kind counts as 0.3 GB, said to be a guess.
- Builds -> projects(): how many projects compile side by side, from the free commit and a compiler's peak.
"""
from __future__ import annotations

import contextlib
import json
import os
import platform
import subprocess
import sys
import threading
import time
from pathlib import Path

GUESS_GB = 0.3       # an unmeasured kind
MARGIN = 1.25        # over the largest recent peak
KEEP = 40            # peaks kept per kind
WITHIN = 0.97        # the smallest job count at least this share of the best throughput
_lock = threading.Lock()


def path() -> Path:
    return Path(os.environ.get("XMEN2_CAPACITY") or Path.home() / ".cache" / "xmen2" / "capacity.json")


def _read() -> dict:
    try:
        d = json.loads(path().read_text(encoding="utf-8"))
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


@contextlib.contextmanager
def _update():
    """The file under a lock every process takes, written whole."""
    p = path()
    p.parent.mkdir(parents=True, exist_ok=True)
    with _lock, open(p.with_suffix(".lock"), "a+b") as lk:
        for _ in range(600):
            try:
                if sys.platform == "win32":
                    import msvcrt
                    lk.seek(0)
                    msvcrt.locking(lk.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(lk.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                time.sleep(0.05)
        d = _read()
        yield d
        tmp = p.with_name(f"{p.name}.{os.getpid()}.tmp")
        tmp.write_text(json.dumps(d, indent=1), encoding="utf-8")
        for _ in range(40):   # a reader holding the file open makes the replace fail for a moment
            try:
                os.replace(tmp, p)
                break
            except PermissionError:
                time.sleep(0.05)


def machine() -> str:
    return f"{platform.processor() or platform.machine()}, {os.cpu_count()} CPUs"


# ---- throughput -----------------------------------------------------------------------------------

def pick(rates: dict[int, float]) -> int:
    best = max(rates.values())
    return min(n for n, r in rates.items() if r >= WITHIN * best)


def jobs() -> tuple[int, str]:
    """(processes at once, where the number comes from)"""
    for k in ("XMEN2_JOBS", "PHASE_JOBS"):
        if os.environ.get(k):
            return max(1, int(os.environ[k])), k
    t = known("throughput")
    if t.get("jobs"):
        return int(t["jobs"]), f"measured {t.get('date', '?')}"
    return max(1, (os.cpu_count() or 2) - 2), "a guess, the CPUs less two: `uv run tools/capacity.py measure` in the game repo"


# ---- memory ---------------------------------------------------------------------------------------

def peak_gb(p: subprocess.Popen) -> float | None:
    """An ended process's largest working set (Windows: its handle still answers); None elsewhere."""
    if sys.platform != "win32":
        return None
    import ctypes
    from ctypes import wintypes

    class PMC(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (n, ctypes.c_size_t) for n in ("peak_ws", "ws", "a", "b", "c", "d", "pagefile", "peak_pagefile")]
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.K32GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(PMC), wintypes.DWORD]
    m = PMC()
    m.cb = ctypes.sizeof(m)
    h = getattr(p, "_handle", None)
    if h is None or not k32.K32GetProcessMemoryInfo(int(h), ctypes.byref(m), m.cb):
        return None
    return m.peak_ws / 2**30


def record(kind: str, gb: float | None) -> None:
    if not gb:
        return
    with _update() as d:
        runs = d.setdefault("memory", {}).setdefault(kind, [])
        runs.append(round(gb, 3))
        del runs[:-KEEP]


def need(kind: str) -> tuple[float, str]:
    """(GB one job of this kind takes, why); a kind covers its own sub-kinds ("trace": "trace-native", ...)"""
    mem = _read().get("memory") or {}
    runs = [gb for k, v in mem.items() if k == kind or k.startswith(kind + "-") for gb in v]
    if not runs:
        return GUESS_GB, f"{GUESS_GB:g} GB guessed (no {kind} measured yet)"
    return max(runs) * MARGIN, f"{max(runs):.2f} GB x {MARGIN:g} ({len(runs)} {kind} runs)"


# ---- builds ---------------------------------------------------------------------------------------

LEFT_GB = 3.0        # promised memory a build leaves to everything else
COMPILER_GB = 0.24   # one of a project's parallel compilers at the build's peak (2026-12-22: 33 took 7.7 GB)


def free_commit_gb() -> float | None:
    """What the system can still promise a program (Windows: RAM and page file less what is promised); a compiler
    fails on this (C1060, or C1356 "unable to find mspdbcore.dll") while RAM still looks free. None elsewhere."""
    if sys.platform != "win32":
        return None
    import ctypes
    n = (ctypes.c_ulonglong * 8)()   # MEMORYSTATUSEX: two DWORDs, then seven sizes
    ctypes.cast(n, ctypes.POINTER(ctypes.c_ulong))[0] = 64
    return n[4] / 2**30 if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(n)) else None


def projects(most: int, free: float | None = None, cpus: int | None = None) -> int:
    """How many of a build's projects compile side by side, each running a compiler per CPU (/MP)."""
    free = free_commit_gb() if free is None else free
    if free is None:
        return most
    each = COMPILER_GB * MARGIN * (cpus or os.cpu_count() or 2)
    return max(1, min(most, int((free - LEFT_GB) / each)))


# ---- anything else measured on this machine ---------------------------------------------------------

def note(key: str, value: dict) -> None:
    with _update() as d:
        d[key] = {"machine": machine(), "date": time.strftime("%Y-%m-%d", time.gmtime()), **value}


def known(key: str) -> dict:
    """note()'s value when it was measured on this CPU, else {}."""
    v = _read().get(key) or {}
    return v if v.get("machine") == machine() else {}


def run(kind: str, cmd: list[str], timeout: float | None = None, **kw) -> subprocess.CompletedProcess:
    """subprocess.run for one runner, its peak memory recorded under kind."""
    with subprocess.Popen(cmd, **kw) as p:
        try:
            out, err = p.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.communicate()
            raise
        except BaseException:
            p.kill()
            raise
        if p.returncode == 0:
            record(kind, peak_gb(p))
        return subprocess.CompletedProcess(cmd, p.returncode, out, err)


# ---- the tool -------------------------------------------------------------------------------------

def measure(frames: int) -> int:
    """The same native trace (the TAS's first frames) on n processes at once, for each n; frames a second overall."""
    import shutil
    import tempfile
    from concurrent.futures import ThreadPoolExecutor

    import capture
    import common
    import harness
    import recordcheck
    exe, rom = capture.native_exe(), common.ensure_rom()
    if not exe.is_file():
        sys.exit(f"no native runner at {exe}: build it first")
    cpus = os.cpu_count() or 2
    counts = sorted({max(1, cpus * k // 4) for k in (1, 2, 3, 4)})
    rates: dict[int, float] = {}
    with tempfile.TemporaryDirectory(prefix="xmen2cap_") as td:
        script = Path(td) / "in.input"
        pads = recordcheck.frames_of((harness.refs_dir() / "tas.input").read_text())[:frames]
        script.write_text(recordcheck.script_of(pads), newline="\n")
        dirs = []
        for i in range(max(counts)):   # a runner copy each, as the harness plays them
            d = Path(td) / str(i)
            d.mkdir()
            for f in [exe, *exe.parent.glob("*.dll")]:
                shutil.copy2(f, d / f.name)
            dirs.append(d)

        def one(d: Path) -> None:
            r = run("trace-native", [str(d / exe.name), str(rom), "--benchmark", str(frames), "--input-script", str(script)], cwd=d,
                    env={**os.environ, "SDL_AUDIODRIVER": "dummy", "XMEN2_SYNC_CSV": str(d / "sync.csv")},
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if r.returncode:
                raise RuntimeError(f"the runner failed ({r.returncode})")
        for n in counts:
            t0 = time.monotonic()
            with ThreadPoolExecutor(n) as ex:   # twice round, so a slow start weighs less
                list(ex.map(one, [dirs[i % n] for i in range(n)]))
                list(ex.map(one, [dirs[i % n] for i in range(n)]))
            rates[n] = 2 * n * frames / (time.monotonic() - t0)
            print(f"{n:3} at once: {rates[n]:,.0f} frames/s", flush=True)
    n = pick(rates)
    note("throughput", {"jobs": n, "frames_per_s": {str(k): round(v) for k, v in rates.items()}})
    print(f"jobs here: {n} (the fewest within {1 - WITHIN:.0%} of the best)")
    return 0


def selftest() -> int:
    import tempfile
    bad = []

    def want(what: str, got, exp) -> None:
        if got != exp:
            bad.append(f"{what}: {got!r}, want {exp!r}")
    old = {k: os.environ.get(k) for k in ("XMEN2_CAPACITY", "XMEN2_JOBS", "PHASE_JOBS")}
    with tempfile.TemporaryDirectory() as td:
        for k in old:
            os.environ.pop(k, None)
        os.environ["XMEN2_CAPACITY"] = str(Path(td) / "c.json")
        want("no measurement is a guess", "guess" in jobs()[1], True)
        want("an unmeasured kind is a guess", need("trace")[0], GUESS_GB)
        want("the fewest within 3% of the best", pick({8: 700.0, 16: 990.0, 24: 1000.0, 32: 985.0}), 16)
        want("still rising: the most", pick({8: 500.0, 16: 800.0, 32: 1000.0}), 32)
        with _update() as d:
            d["throughput"] = {"machine": machine(), "jobs": 16, "date": "x"}
        want("measured jobs", jobs()[0], 16)
        with _update() as d:
            d["throughput"]["machine"] = "another CPU"
        want("another machine's number isn't used", "guess" in jobs()[1], True)
        for gb in (0.2, 0.4, 0.3):
            record("trace", gb)
        want("the largest peak x the margin", round(need("trace")[0], 3), 0.5)
        record("trace-native", 0.8)
        want("a kind covers its sub-kinds", (round(need("trace")[0], 3), round(need("trace-native")[0], 3)), (1.0, 1.0))
        with _update() as d:
            del d["memory"]["trace-native"]
        want("five projects in 60 GB", projects(5, 60.0, 32), 5)
        want("one in 15 GB (2026-12-22: five ran out of heap)", projects(5, 15.0, 32), 1)
        want("never none", projects(5, 2.0, 32), 1)
        if sys.platform == "win32":
            want("the free commit reads", 0.1 < (free_commit_gb() or 0) < 4096, True)
        if sys.platform == "win32":
            r = run("child", [getattr(sys, "_base_executable", sys.executable), "-c", "b = bytearray(200 << 20)\nb[::4096] = b'x' * len(b[::4096])"])
            got = (_read()["memory"].get("child") or [0])[-1]
            want("a child's 200 MB is seen", r.returncode == 0 and 0.19 < got < 0.3, True)
    for k, v in old.items():
        if v is None:
            os.environ.pop(k, None)
        else:
            os.environ[k] = v
    print("\n".join(bad) if bad else "selftest: ok")
    return 1 if bad else 0


def main() -> int:
    import argparse
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", nargs="?", choices=["measure"])
    ap.add_argument("--frames", type=int, default=6000)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if a.cmd == "measure":
        return measure(a.frames)
    n, why = jobs()
    print(f"{path()}\njobs: {n} ({why})")
    for kind in sorted(_read().get("memory") or {}):
        print(f"{kind}: {need(kind)[1]}")
    return 0


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    raise SystemExit(main())
