"""Is there room on the machine for one more heavy job? One rule for every project, on by default in dkit.slots.

Why (2026-12-21): a check that read free RAM only let a compile fail. Windows also limits *promised* memory (commit: RAM
plus the page file): with 8.8 GB of RAM free, commit fell to 0.8 GB of 77. A job asks here, and waits if it doesn't fit.
Kept identical in behaviour (directory, files, rule) to the copy the other suites on a machine use, so all share one check.

A job starts when all of these hold (rule()):
  RAM      free - what just-started jobs will still take >= its size + the reserve
  commit   the same for promised memory, with its own reserve
  CPU      while someone is at the machine: under CPU_MAX busy, or no other job holds a slot (CPU_WAIT_S at most)
The reserve is for whoever is at the machine: RAM 12 GB / commit 8 GB while they are, 3 / 3 while they're away.
Three exceptions keep work moving:
  present  a small job (<= SMALL_GB, measured) keeps 6 / 4 instead: such runs are short, so their memory comes back soon
           (inferred, not measured). With 10 GB free, a pool of 0.1 GB runners would otherwise run one at a time.
           Not while the user is busy (a game).
  away     with no other job running, the reserve is nobody's: the job needs only its own size
  present  with no other job running, a small job (<= TRICKLE_MAX_GB) may start if 4 GB stay free: one at a time.
           Not while the user is busy.
A running job is never stopped. Any reading that fails admits: this must never be a new way for a run to fail.

Who goes first (DKIT_ROOM_CLASS, which child processes inherit): play (work for a playtest) > check (the default) > night
(long unattended runs) > auto (work that started by itself). A job holds back while one of a higher class waits for room,
for the first YIELD_S of that wait. An auto job never starts while the user is busy (a game).

A build takes no slot, so it asks here instead: `with hold("build"):` or `room.py run --kind build -- ninja`. It lasts
minutes, not hours, so while someone is at the machine it keeps the small job's reserve whatever its size (not beside a
game), and its processes' peak is measured, so the next one asks for what it takes. It grows slowly: until it ends, what
it asked for and hasn't taken yet stays held back from others. Measured 2026-12-22, in commit: a full build of a 420-file
C/C++ port 2.0 GB; 668 files of a game's own compiler 0.4; two games' generated C with MSVC 7.6 and 7.8. So a build
nobody has measured asks for 8: with a 2.5 GB guess, free commit fell to 0.4 GB that night.
may_start(gb) answers without waiting or reserving anything (a scheduler's question; `room.py may-start`, exit 0 or 1).

Sizes are measured: record(kind, ram, commit) after a run, size(kind, n) before the next (p90 of the last runs x 1.25 +
0.25 GB; the largest of fewer than ten). Before the first measurement the size is a guess, and says so. Commit without a
measurement is RAM x COMMIT_PER_RAM (measured on two kinds of runs: 2.1 and 1.7).

Is it holding back too much? While any job waits, one line a minute says how busy the CPU was, what was free and what the
job lacked (held.jsonl). review() adds them up: hours something waited, and how many of those the machine was under half
busy. It is due every REVIEW_DAYS, or as soon as IDLE_HOURS of idle waiting pile up; `dkit status` says so at session start.

State lives in a per-user directory outside every repo (%LOCALAPPDATA%\\dkit\\room, else ~/.cache/dkit/room;
DKIT_ROOM_DIR overrides): peaks.json, the claims of just-started jobs, who is waiting, and waits.jsonl (every wait over a
minute, why, and how long), which `status` sums up. DKIT_ROOM=0 turns the check off.

    python room.py status      the readings, the reserve that applies, who waits, the waits of the last 14 days
    python room.py may-start --gb 2 [--class auto] [--json]     exit 0: a job of that size may start now; 1: not now, and why
    python room.py run [--kind build] [--gb 8] [--class C] -- COMMAND     wait for room, run it, learn its size
    python room.py review [--done "what was decided"]     is it holding back too much; --done starts the next period
    python room.py --selftest  the rule on planted readings

Stdlib only and self-contained.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import threading
import time
from pathlib import Path

GB = float(2 ** 30)
RAM_RESERVE = {"present": 12.0, "busy": 12.0, "away": 3.0}
COMMIT_RESERVE = {"present": 8.0, "busy": 8.0, "away": 3.0}
TRICKLE_MAX_GB, TRICKLE_FREE_GB = 2.0, 4.0
SMALL_GB, SMALL_RAM_RESERVE, SMALL_COMMIT_RESERVE = 0.6, 6.0, 4.0
CPU_MAX, CPU_WAIT_S = 0.90, 120.0
CLASSES = {"play": 0, "check": 1, "night": 2, "auto": 3}
CLASS_ENV, HELD_ENV = "DKIT_ROOM_CLASS", "DKIT_ROOM_HELD"   # HELD: this tree's build already asked
YIELD_S, WAITER_FRESH_S = 1800.0, 30.0
CLAIM_S, BUILD_CLAIM_S = 15.0, 45.0   # a just-started job's size is held back this long: it hasn't taken it yet. Measured
#                                       2026-12-22: 12 game runs had 90 % of theirs 1.5-3.7 s after starting; a build grows
COMMIT_PER_RAM = 2.2            # a game run; compilers use what they promise (BUILD_COMMIT_PER_RAM)
BUILD_GB, BUILD_COMMIT_PER_RAM, BUILD_RUNS = 8.0, 1.0, 3
MARGIN, PAD_GB, KEEP_RUNS, KEEP_DAYS = 1.25, 0.25, 20, 30
AWAY_IDLE_S = 15 * 60
PHONE_SILENT_S, PHONE_CACHE_S = 30 * 60, 300.0
FOLLOW_S = 3.0
SAMPLE_S, REVIEW_DAYS, IDLE_HOURS, IDLE_CPU = 60.0, 14, 4.0, 0.5
GAME_COVERS_GPU, GAME_GPU, GAME_FRESH_S = 10.0, 25.0, 20.0
_game_lock = threading.Lock()
_seq = [0]
_tlock = threading.Lock()


def on() -> bool:
    return os.environ.get("DKIT_ROOM", "1") != "0"


def room_dir() -> Path:
    if os.environ.get("DKIT_ROOM_DIR"):
        return Path(os.environ["DKIT_ROOM_DIR"])
    base = os.environ.get("LOCALAPPDATA") if sys.platform == "win32" else None
    return Path(base) / "dkit" / "room" if base else Path.home() / ".cache" / "dkit" / "room"


def _env(name: str, default: float) -> float:
    try:
        return float(os.environ[name])
    except (KeyError, ValueError):
        return default


# --- the readings ----------------------------------------------------------------------------------------------------
def memory() -> dict:
    """{"ram", "commit", "commit_limit"}: free RAM, free commit and its limit in GB (None where unknown)."""
    try:
        if sys.platform == "win32":
            import ctypes

            class MS(ctypes.Structure):
                _fields_ = [("n", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [(k, ctypes.c_ulonglong) for k in (
                    "ram_total", "ram", "commit_limit", "commit", "virt_total", "virt", "ext")]
            m = MS()
            m.n = ctypes.sizeof(MS)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)):
                return {"ram": m.ram / GB, "commit": m.commit / GB, "commit_limit": m.commit_limit / GB}
        else:
            d = {}
            with open("/proc/meminfo") as f:
                for line in f:
                    k, v = line.split(":", 1)
                    d[k] = int(v.split()[0]) / 2 ** 20
            strict = Path("/proc/sys/vm/overcommit_memory").read_text().strip() == "2"
            return {"ram": d.get("MemAvailable"), "commit": d["CommitLimit"] - d["Committed_AS"] if strict else None,
                    "commit_limit": d.get("CommitLimit")}
    except (OSError, AttributeError, ValueError, KeyError):
        pass
    return {"ram": None, "commit": None, "commit_limit": None}


_cpu = {"t": -1e9, "v": None}


def cpu_cached(max_age_s: float = 2.0) -> float | None:
    """cpu_busy(), sampled at most every 2 s in this process."""
    if time.monotonic() - _cpu["t"] > max_age_s:
        _cpu.update(v=cpu_busy(), t=time.monotonic())
    return _cpu["v"]


def cpu_busy(sample_s: float = 0.15) -> float | None:
    """The share of the machine's CPU time in use over a short sample, 0..1."""
    def times():
        if sys.platform == "win32":
            import ctypes
            i, k, u = (ctypes.c_ulonglong() for _ in range(3))
            if not ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(i), ctypes.byref(k), ctypes.byref(u)):
                raise OSError("GetSystemTimes")
            return i.value, k.value + u.value          # kernel time includes idle
        with open("/proc/stat") as f:
            v = [int(x) for x in f.readline().split()[1:9]]
        return v[3] + v[4], sum(v)
    try:
        a = times()
        time.sleep(sample_s)
        b = times()
        return max(0.0, 1.0 - (b[0] - a[0]) / (b[1] - a[1])) if b[1] > a[1] else None
    except (OSError, AttributeError, ValueError):
        return None


def _local_now():
    """This machine's local wall time, from Windows itself (the tools may run with TZ=UTC)."""
    import datetime as dt
    if sys.platform != "win32":
        return dt.datetime.now()
    import ctypes
    w = (ctypes.c_ushort * 8)()
    ctypes.windll.kernel32.GetLocalTime(ctypes.byref(w))
    return dt.datetime(w[0], w[1], w[3], w[4], w[5], w[6])


def known_away(now, sched: list, declared: list) -> str | None:
    """The away window covering `now` (a weekly schedule entry or a declared period), or None."""
    import datetime as dt
    names = ("mon", "tue", "wed", "thu", "fri", "sat", "sun")
    for e in declared:
        try:
            a = dt.datetime.fromisoformat(e["from"]) if e.get("from") else None
            if (a is None or a <= now) and now < dt.datetime.fromisoformat(e["until"]):
                return f"declared until {e['until']}"
        except (KeyError, ValueError, TypeError):
            continue
    for e in sched:
        try:
            days = [d.lower()[:3] for d in e.get("days", ["daily"])]
            lo, hi = (dt.time(*map(int, e[k].split(":"))) for k in ("from", "to"))
        except (KeyError, ValueError, TypeError, AttributeError):
            continue
        for back in (0, 1):                             # 1: began yesterday and crosses midnight
            day = (now - dt.timedelta(days=back)).date()
            if "dai" not in days and names[day.weekday()] not in days:
                continue
            start, end = dt.datetime.combine(day, lo), dt.datetime.combine(day, hi)
            if end <= start:
                end += dt.timedelta(days=1)
            if start <= now < end:
                return str(e.get("label") or "schedule")
    return None


def _presence_dir() -> Path:
    return Path(os.environ.get("PRESENCE_DIR") or Path.home() / ".config" / "presence")


def phone_reading(cfg: dict, d: Path) -> dict | None:
    """The user's phone as Home Assistant last heard it: {"state", "updated" (UTC s), "at"} or {"error"}; None when
    presence.toml has no [home_assistant]. Its cache file is shared by every project on the machine."""
    ha = cfg.get("home_assistant") or {}
    ent = ha.get("entity")
    if not ent:
        return None
    cache = d / "ha_cache.json"
    c = _read(cache)
    if isinstance(c, dict) and c.get("entity") == ent and 0 <= time.time() - float(c.get("at") or 0) < PHONE_CACHE_S:
        return c
    out: dict = {"entity": ent, "at": time.time()}
    try:
        import datetime as dt
        import urllib.request
        cred = json.loads(Path(os.path.expanduser(ha["secret_file"])).read_text(encoding="utf-8-sig"))

        def get(what: str) -> dict:
            req = urllib.request.Request(cred["base_url"].rstrip("/") + "/api/states/" + what,
                                         headers={"Authorization": "Bearer " + cred["token"]})
            with urllib.request.urlopen(req, timeout=5) as r:
                return json.loads(r.read().decode("utf-8"))
        a = get(ent).get("attributes") or {}
        tracker = a.get("source") or (a.get("device_trackers") or [None])[0]
        s = get(tracker)
        out.update(tracker=tracker, state=s.get("state"), updated=dt.datetime.fromisoformat(s["last_updated"]).timestamp())
    except Exception as e:   # noqa: BLE001 (unreachable, refused, malformed: unknown, never away)
        out["error"] = type(e).__name__
    try:
        tmp = cache.with_suffix(f".{os.getpid()}.tmp")
        tmp.write_text(json.dumps(out), encoding="utf-8")
        os.replace(tmp, cache)
    except OSError:
        pass
    return out


def phone_away(r: dict | None, now: float) -> str | None:
    """Why the phone says the user is out, or None. It reports only on the home network, so leaving shows as silence
    (its gaps at home, measured over 21 days: p99 21.9 min). "home" is never evidence of someone at the PC."""
    if not r or r.get("error") or r.get("state") in (None, "unknown", "unavailable"):
        return None
    quiet = now - float(r.get("updated") or now)
    if quiet > PHONE_SILENT_S:
        return f"the phone left the home network {quiet / 3600:.1f} h ago"
    return None if r["state"] == "home" else "the phone is not at home"


def _idle_s() -> float:
    """Seconds since the last keyboard or mouse input. A controller doesn't count for Windows."""
    import ctypes

    class LI(ctypes.Structure):
        _fields_ = [("n", ctypes.c_uint), ("t", ctypes.c_uint)]
    li = LI()
    li.n = ctypes.sizeof(LI)
    ctypes.windll.user32.GetLastInputInfo(ctypes.byref(li))
    return ((ctypes.windll.kernel32.GetTickCount() - li.t) & 0xFFFFFFFF) / 1000


def foreground() -> dict | None:
    """The foreground window: {"pid", "exe", "path", "covers" (its whole monitor, no title bar), "cloaked"}, or None."""
    import ctypes
    from ctypes import wintypes as wt
    u, k = ctypes.WinDLL("user32"), ctypes.WinDLL("kernel32")
    for f, res, args in ((u.GetForegroundWindow, wt.HWND, []), (u.GetShellWindow, wt.HWND, []),
                         (u.MonitorFromWindow, wt.HMONITOR, [wt.HWND, wt.DWORD]),
                         (u.GetWindowLongW, ctypes.c_long, [wt.HWND, ctypes.c_int]),
                         (u.GetWindowRect, wt.BOOL, [wt.HWND, ctypes.c_void_p]),
                         (u.GetMonitorInfoW, wt.BOOL, [wt.HMONITOR, ctypes.c_void_p]),
                         (u.GetWindowThreadProcessId, wt.DWORD, [wt.HWND, ctypes.c_void_p]),
                         (u.SetThreadDpiAwarenessContext, ctypes.c_void_p, [ctypes.c_void_p]),
                         (k.OpenProcess, wt.HANDLE, [wt.DWORD, wt.BOOL, wt.DWORD]),
                         (k.QueryFullProcessImageNameW, wt.BOOL, [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.c_void_p]),
                         (k.CloseHandle, wt.BOOL, [wt.HANDLE])):
        f.restype, f.argtypes = res, args
    old = u.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))   # window and monitor in one coordinate space
    try:
        h = u.GetForegroundWindow()
        if not h:
            return None
        pid, r, mi = wt.DWORD(), wt.RECT(), (wt.DWORD * 10)()    # MONITORINFO: size, monitor rect, work rect, flags
        u.GetWindowThreadProcessId(h, ctypes.byref(pid))
        u.GetWindowRect(h, ctypes.byref(r))
        mi[0] = ctypes.sizeof(mi)
        covers = False
        if u.GetMonitorInfoW(u.MonitorFromWindow(h, 2), ctypes.byref(mi)):
            m = [ctypes.c_long(x).value for x in mi[1:5]]
            covers = r.left <= m[0] and r.top <= m[1] and r.right >= m[2] and r.bottom >= m[3]
            covers = covers and u.GetWindowLongW(h, -16) & 0x00C00000 != 0x00C00000   # a caption: only maximized
        cloaked = ctypes.c_int(0)
        ctypes.WinDLL("dwmapi").DwmGetWindowAttribute(wt.HWND(h), 14, ctypes.byref(cloaked), 4)
        path, p = "", k.OpenProcess(0x1000, False, pid.value)
        if p:
            b, n = ctypes.create_unicode_buffer(1024), wt.DWORD(1024)
            path = b.value if k.QueryFullProcessImageNameW(p, 0, b, ctypes.byref(n)) else ""
            k.CloseHandle(p)
        exe = os.path.basename(path)
        shell = h == u.GetShellWindow() or exe.lower() in ("explorer.exe", "lockapp.exe")
        return {"pid": pid.value, "exe": exe, "path": path, "covers": covers and not shell, "cloaked": bool(cloaked.value)}
    finally:
        if old:
            u.SetThreadDpiAwarenessContext(ctypes.c_void_p(old))


def gpu_3d(pid: int, sample_s: float = 1.0) -> float | None:
    """The percent of a 3D engine this process keeps busy over a sample (Windows' performance counters), or None."""
    import ctypes
    from ctypes import wintypes as wt
    pdh = ctypes.WinDLL("pdh")

    class ITEM(ctypes.Structure):
        _fields_ = [("name", wt.LPWSTR), ("status", wt.DWORD), ("pad", wt.DWORD), ("v", ctypes.c_double)]
    q, c = ctypes.c_void_p(), ctypes.c_void_p()
    if pdh.PdhOpenQueryW(None, None, ctypes.byref(q)):
        return None
    try:
        if pdh.PdhAddEnglishCounterW(q, f"\\GPU Engine(pid_{pid}_*engtype_3D)\\Utilization Percentage", None, ctypes.byref(c)):
            return None
        pdh.PdhCollectQueryData(q)
        time.sleep(sample_s)
        pdh.PdhCollectQueryData(q)
        size, n = wt.DWORD(0), wt.DWORD(0)
        pdh.PdhGetFormattedCounterArrayW(c, 0x200, ctypes.byref(size), ctypes.byref(n), None)
        if not size.value:
            return 0.0                                  # it has no 3D engine open
        b = ctypes.create_string_buffer(size.value)
        if pdh.PdhGetFormattedCounterArrayW(c, 0x200, ctypes.byref(size), ctypes.byref(n), b):
            return None
        items = ctypes.cast(b, ctypes.POINTER(ITEM))
        return sum(max(0.0, items[i].v) for i in range(n.value))
    finally:
        pdh.PdhCloseQuery(q)


def game_rule(quns: int, fg: dict | None, gpu: float | None) -> str | None:
    """What makes the user busy, or None. A game needn't be exclusive full screen: borderless covers its monitor with no
    title bar, and a windowed one shows in the 3D engine. A program of Steam's library in front is one however little it
    draws: a light 2D game, streamed and played with a controller for 28 minutes, never read as busy and gave no input for
    23 of them (2026-12-24). Any other window that covers the monitor and hardly draws (a
    terminal: ~0-5 %) is not a game. A cloaked window is a check's own."""
    if quns in (3, 4):
        return "a full-screen program"
    if not fg or fg["cloaked"]:
        return None
    path = fg.get("path", "").lower().replace("/", "\\")
    if "\\steamapps\\common\\" in path and "\\wallpaper_engine\\" not in path:
        return f"{fg['exe']}, a Steam game, is in front"
    if (quns == 2 or fg["covers"]) and (gpu is None or gpu >= GAME_COVERS_GPU):
        return f"{fg['exe'] or 'a program'} covers its monitor and draws"
    if gpu is not None and gpu >= GAME_GPU:
        return f"{fg['exe'] or 'a program'} uses {gpu:.0f}% of the graphics card"
    return None


_game = {"t": -1e9, "v": None}


def game() -> str | None:
    """game_rule() on the machine now; one reading serves every process for GAME_FRESH_S (it samples for a second)."""
    if time.time() - _game["t"] < GAME_FRESH_S:
        return _game["v"]
    with _game_lock:
        if time.time() - _game["t"] < GAME_FRESH_S:
            return _game["v"]
        p = room_dir() / "game.json"
        e = _read(p)
        if not isinstance(e, dict) or not 0 <= time.time() - e.get("t", 0) < GAME_FRESH_S:   # wall: a reading's age
            import ctypes
            q = ctypes.c_int(0)
            v = None
            try:
                ctypes.windll.shell32.SHQueryUserNotificationState(ctypes.byref(q))
                fg = foreground()
                v = game_rule(q.value, fg, gpu_3d(fg["pid"]) if fg and not fg["cloaked"] else None)
            except (OSError, AttributeError, ValueError):
                v = "a full-screen program" if q.value in (2, 3, 4) else None
            e = {"t": time.time(), "v": v}
            try:
                p.parent.mkdir(parents=True, exist_ok=True)
                tmp = p.with_suffix(f".{os.getpid()}.tmp")
                tmp.write_text(json.dumps(e), encoding="utf-8")
                os.replace(tmp, p)
            except OSError:
                pass
        _game.update(t=e["t"], v=e.get("v"))
        return _game["v"]


def state() -> tuple[str, str]:
    """("away" | "present" | "busy", why). Busy: a game or other full-screen program (game()), whoever else says away:
    a game streamed to another place and played with a controller gives no input Windows counts (2026-12-25). Away needs
    both no input for 15 min and a known window: a declared period, the phone off the home network, or the schedule
    (presence.toml, declared.json in PRESENCE_DIR, default ~/.config/presence), since no input alone also means a film.
    A project that knows more about away names a function in DKIT_ROOM_STATE="module:function" -> (state, why); only its
    "away" is used."""
    over = os.environ.get("DKIT_ROOM_PRESENCE", "")
    if over in RAM_RESERVE:
        return over, "DKIT_ROOM_PRESENCE"
    if sys.platform == "win32":
        g = game()
        if g:
            return "busy", g
    spec = os.environ.get("DKIT_ROOM_STATE", "")
    if spec:
        try:
            import importlib
            mod, _, attr = spec.partition(":")
            s, why = getattr(importlib.import_module(mod), attr)()[:2]
            if s == "away":
                return s, why
        except Exception:   # noqa: BLE001 (a hook that fails: the built-in reading)
            pass
    if sys.platform != "win32":
        return "away", "not a desktop"
    idle = _idle_s()
    if idle >= AWAY_IDLE_S:
        d = _presence_dir()
        cfg: dict = {}
        try:
            import tomllib
            cfg = tomllib.loads((d / "presence.toml").read_text(encoding="utf-8-sig"))
        except (OSError, ValueError, ImportError):
            pass
        now, declared = _local_now(), _read(d / "declared.json") or []
        w = known_away(now, [], declared) or phone_away(phone_reading(cfg, d), time.time()) \
            or known_away(now, cfg.get("schedule") or [], [])
        if w:
            return "away", f"{w}, no input for {idle / 60:.0f} min"
    return "present", f"input {idle:.0f} s ago"


# --- the directory's files -------------------------------------------------------------------------------------------
class _Lock:
    """An OS lock on the directory, gone with its holder; gives up after 5 s (the caller goes on without it)."""

    def __enter__(self):
        d = room_dir()
        d.mkdir(parents=True, exist_ok=True)
        self.f = open(d / ".lock", "a+b")
        t0 = time.monotonic()
        while True:
            try:
                if sys.platform == "win32":
                    import msvcrt
                    self.f.seek(0)
                    msvcrt.locking(self.f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                return self
            except OSError:
                if time.monotonic() - t0 > 5:   # wall: gives up and goes on unlocked, never a failure
                    return self
                time.sleep(0.02)

    def __exit__(self, *exc):
        try:
            if sys.platform == "win32":
                import msvcrt
                self.f.seek(0)
                msvcrt.locking(self.f.fileno(), msvcrt.LK_UNLCK, 1)
        except OSError:
            pass
        self.f.close()


def _read(p: Path):
    try:
        return json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def _live(prefix: str, max_age: float) -> list[dict]:
    """The fresh records named prefix-*; stale ones are removed."""
    out, now = [], time.time()
    for p in room_dir().glob(f"{prefix}-*.json"):
        e = _read(p)
        if isinstance(e, dict) and now - e.get("t", 0) <= max_age:
            out.append({**e, "file": p.name})
        elif e is not None or now - _mtime(p) > max_age:
            try:
                p.unlink()
            except OSError:
                pass
    return out


def _mtime(p: Path) -> float:
    try:
        return p.stat().st_mtime
    except OSError:
        return time.time()


# --- sizes -----------------------------------------------------------------------------------------------------------
def record(kind: str, ram_gb: float | None, commit_gb: float | None) -> None:
    """One finished run's peaks. Never raises; skipped inside a selftest (DKIT_FOOTPRINT_PLANTED=1)."""
    if not ram_gb or ram_gb <= 0 or os.environ.get("DKIT_FOOTPRINT_PLANTED") == "1" or not on():
        return
    try:
        with _Lock():
            p, now = room_dir() / "peaks.json", time.time()
            d = _read(p) or {}
            runs = [r for r in d.get(kind, []) if now - r[0] < KEEP_DAYS * 86400][-(KEEP_RUNS - 1):]
            d[kind] = runs + [[round(now), round(ram_gb, 3), round(commit_gb, 3) if commit_gb else None]]
            tmp = p.with_suffix(f".{os.getpid()}.tmp")
            tmp.write_text(json.dumps(d), encoding="utf-8")
            os.replace(tmp, p)
    except OSError:
        pass


def _p90(v: list[float]) -> float:
    s = sorted(v)
    return s[max(0, -(-9 * len(s) // 10) - 1)]


def build_size(kind: str, guess_gb: float = BUILD_GB) -> tuple[float, float, str]:
    """(RAM GB, commit GB, why) for one build. The largest of its last runs, not a p90: most builds are of a file or
    two, and the full one is what must fit. Until BUILD_RUNS are measured, never less than the guess."""
    runs = (_read(room_dir() / "peaks.json") or {}).get(kind) or []
    top = max((r[2] or r[1] for r in runs), default=0.0) * MARGIN + (PAD_GB if runs else 0.0)
    if len(runs) < BUILD_RUNS:
        top = max(top, guess_gb)
    return round(top, 2), round(top * BUILD_COMMIT_PER_RAM, 2), f"{kind}: {len(runs)} build(s) measured"


def size(kind: str | None, n: int = 1, guess_gb: float = 1.5) -> tuple[float, float, str]:
    """(RAM GB, commit GB, why) for n jobs of this kind at once."""
    runs = ((_read(room_dir() / "peaks.json") or {}).get(kind) or []) if kind else []
    if not runs:
        ram = guess_gb * n
        return ram, ram * COMMIT_PER_RAM, f"{guess_gb:g} GB x {n} guessed"
    ram = _p90([r[1] for r in runs]) * n * MARGIN + PAD_GB
    com = [r[2] for r in runs if r[2]]
    commit = _p90(com) * n * MARGIN + PAD_GB if com else ram * COMMIT_PER_RAM
    return round(ram, 2), round(commit, 2), f"{kind}: measured, {len(runs)} run(s)"


def peaks_of(proc) -> tuple[float | None, float | None]:
    """(peak RAM, peak commit) in GB of a finished subprocess.Popen, from Windows' own counters; (None, None) elsewhere."""
    if sys.platform != "win32":
        return None, None
    try:
        import ctypes
        from ctypes import wintypes

        class PMC(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [(k, ctypes.c_size_t) for k in (
                "peak_ws", "ws", "a", "b", "c", "d", "commit", "peak_commit")]
        f = ctypes.WinDLL("kernel32").K32GetProcessMemoryInfo
        f.argtypes = [wintypes.HANDLE, ctypes.POINTER(PMC), wintypes.DWORD]
        m = PMC()
        m.cb = ctypes.sizeof(PMC)
        if f(int(proc._handle), ctypes.byref(m), m.cb):
            return m.peak_ws / GB, m.peak_commit / GB
    except (OSError, AttributeError, TypeError, ValueError):
        pass
    return None, None


# --- the rule --------------------------------------------------------------------------------------------------------
def rule(st: str, ram_need: float, commit_need: float, mem: dict, others: int, cpu: float | None = None,
         waited_s: float = 0.0, claimed: tuple[float, float] = (0.0, 0.0), brief: bool = False) -> tuple[bool, str]:
    """(may it start, why): the module doc's rule on given readings."""
    ram, com = mem.get("ram"), mem.get("commit")
    ram = None if ram is None else ram - claimed[0]
    com = None if com is None else com - claimed[1]
    rr = _env("DKIT_ROOM_RAM_RESERVE_GB", RAM_RESERVE[st]) if st != "away" else RAM_RESERVE[st]
    cr = _env("DKIT_ROOM_COMMIT_RESERVE_GB", COMMIT_RESERVE[st]) if st != "away" else COMMIT_RESERVE[st]
    if others == 0 and st == "away":
        rr = cr = 0.0
    elif others == 0 and st == "present" and ram_need <= TRICKLE_MAX_GB:
        rr = min(rr, TRICKLE_FREE_GB)
        cr = min(cr, TRICKLE_FREE_GB)
    elif st == "present" and (brief or ram_need <= SMALL_GB):
        rr = min(rr, SMALL_RAM_RESERVE)
        cr = min(cr, SMALL_COMMIT_RESERVE)
    if com is not None and com < commit_need + cr:
        return False, f"free promised memory {com:.1f} GB < {commit_need + cr:.1f} ({commit_need:.1f} + reserve {cr:g})"
    if ram is not None and ram < ram_need + rr:
        return False, f"free RAM {ram:.1f} GB < {ram_need + rr:.1f} ({ram_need:.1f} + reserve {rr:g})"
    if st != "away" and cpu is not None and cpu >= CPU_MAX and others > 0 and waited_s < CPU_WAIT_S:
        return False, f"CPU {cpu * 100:.0f}% busy"
    return True, "room"


def job_class(cls: str | None = None) -> str:
    c = cls or os.environ.get(CLASS_ENV, "check")
    return c if c in CLASSES else "check"


def _judge(st: str, cls: str, ram: float, commit: float, others: int, cpu: float | None, waited: float,
           me: str = "", brief: bool = False) -> tuple[bool, str]:
    """rule() with the machine's readings, the claims and who waits; reserves nothing."""
    if cls == "auto" and st == "busy":
        return False, "the user is busy (a game): nothing starts by itself"
    claims = [c for c in _live("claim", BUILD_CLAIM_S) if time.time() - c.get("t", 0) < c.get("keep", CLAIM_S)]
    held = (sum(c.get("ram", 0) for c in claims), sum(c.get("commit", 0) for c in claims))
    ok, why = rule(st, ram, commit, memory(), max(others, len(claims)), cpu, waited, held, brief)
    if ok:
        first = [w for w in _live("wait", WAITER_FRESH_S) if w.get("id") != me
                 and CLASSES.get(w.get("cls"), 1) < CLASSES[cls] and time.time() - w.get("since", 0) < YIELD_S]
        if first:
            return False, f"a {first[0]['cls']} job waits first"
    return ok, why


def _slots():
    """slots.py beside this file, or None."""
    try:
        if __package__:
            from . import slots
        else:
            import slots
        return slots
    except ImportError:
        return None


def may_start(gb: float = 1.5, commit_gb: float | None = None, cls: str | None = None) -> tuple[bool, str, str]:
    """(may one job of this size start now, why, the user's state). Waits for nothing and reserves nothing."""
    st, swhy = state()
    if not on():
        return True, "the check is off", st
    s = _slots()
    if s is not None and s.quiet_blocks() is not None:
        return False, "a quiet timing run holds the machine", st
    others = s.held_anywhere() if s is not None else 1
    cpu = cpu_cached() if others and st != "away" else None
    ok, why = _judge(st, job_class(cls), gb, commit_gb if commit_gb is not None else gb * COMMIT_PER_RAM, others, cpu, 0.0)
    return ok, f"{why} ({st}: {swhy})", st


_tls = threading.local()
_measuring = threading.Lock()   # one measured block per process: a job object counts every thread's children


class hold:
    """Wait for room, then run heavy work that takes no slot (a build, a packaging step). A no-op inside this thread's
    own slot or hold, or with the check off. env() for a child that may itself ask: this tree already has. Failures
    admit. What this process and its children take inside the block becomes the kind's size (one block at a time)."""

    def __init__(self, kind: str = "build", gb: float = BUILD_GB, log=None, cls: str | None = None, poll_s: float = 5.0,
                 measure: bool = True):
        self.kind, self.gb, self.log, self.cls, self.poll_s = kind, gb, log, cls, poll_s
        self.req, self.nested, self.measure, self.job = None, False, measure, None
        self.stop = self.thread = None

    @staticmethod
    def env() -> dict:
        return {HELD_ENV: "1"}

    def __enter__(self) -> "hold":
        s = _slots()
        self.nested = (not on() or os.environ.get(HELD_ENV) == "1" or getattr(_tls, "held", False)
                       or (s is not None and (s.parent_holds() or s.held_by_thread())))
        if self.nested:
            return self
        try:
            ram, commit, _ = build_size(self.kind, self.gb)
            self.req, said = Ask(ram, commit, self.kind, self.cls, brief=True), ""
            while True:
                if s is not None and s.quiet_blocks() is not None:
                    ok, why = False, "a quiet timing run holds the machine"
                else:
                    ok, why = self.req.ask(s.held_anywhere() if s is not None else 1)
                if ok:
                    break
                if self.log and why.split(" ")[:2] != said:
                    said = why.split(" ")[:2]
                    self.log(f"  (machine room: {self.kind} waits: {why})")
                time.sleep(self.poll_s)
        except Exception as e:   # noqa: BLE001 (never a new failure mode)
            if self.log:
                self.log(f"  (machine room: check failed ({type(e).__name__}): admitted)")
        finally:
            if self.req is not None:
                self.req.end()
        _tls.held = True
        if self.measure and _measuring.acquire(blocking=False):
            self.job = _Job(None)
            self.follow(self.job)
        return self

    def follow(self, job: "_Job") -> None:
        """While the build runs, hold back what it asked for and hasn't taken yet (a thread of this process)."""
        if self.req is None or job.h is None:
            return
        stop = self.stop = threading.Event()

        def loop():
            while not stop.wait(FOLLOW_S):
                used = job.commit_now()
                if used is None:
                    return
                self.req.taken(used)
        self.thread = threading.Thread(target=loop, daemon=True, name="room-claim")
        self.thread.start()

    def unfollow(self) -> None:
        if self.stop is not None:
            self.stop.set()
            self.thread.join(5)
            self.stop = None

    def __exit__(self, *exc) -> None:
        if self.nested:
            return
        _tls.held = False
        self.learn(ok=not exc or exc[0] is None)

    def learn(self, ok: bool = True) -> None:
        """The block is over: nothing is held back for it, and its peak becomes the kind's size."""
        self.unfollow()
        if self.req is not None:
            self.req.done()
        job, self.job = self.job, None
        if job is None:
            return
        peak = job.peak_commit()
        _measuring.release()
        _record_build(self.kind, peak, ok)


def _record_build(kind: str, peak: float | None, ok: bool) -> None:
    """A build's peak. A failed one stopped early, so it counts only when it is the largest yet: it may have failed for
    lack of memory."""
    if peak and (ok or peak > max((r[2] or 0 for r in (_read(room_dir() / "peaks.json") or {}).get(kind) or []), default=0)):
        record(kind, peak / BUILD_COMMIT_PER_RAM, peak)


def wait(kind: str = "build", gb: float = BUILD_GB, log=None, cls: str | None = None) -> float:
    """Wait for room and return the seconds waited, for a caller with no block to wrap: the claim and the measured size
    are this process's, until it ends."""
    t0 = time.monotonic()
    h = hold(kind, gb, log, cls)
    h.__enter__()
    if not h.nested:
        _tls.held = False
        if h.job is not None:
            import atexit
            atexit.register(h.learn)
    return time.monotonic() - t0


class _Job:
    """A Windows job object around a process tree, for its peak promised memory (a build's compilers are children).
    proc None: this process and what it starts from here on. It limits nothing, and a child may still leave it."""

    def __init__(self, proc):
        self.h = None
        if sys.platform != "win32":
            return
        try:
            import ctypes
            from ctypes import wintypes
            k = self.k = ctypes.WinDLL("kernel32")
            k.CreateJobObjectW.restype = wintypes.HANDLE
            k.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
            k.QueryInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD,
                                                    ctypes.c_void_p]
            k.CloseHandle.argtypes = [wintypes.HANDLE]
            k.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
            k.GetCurrentProcess.restype = wintypes.HANDLE
            h = k.CreateJobObjectW(None, None)
            lim = ctypes.create_string_buffer(144)     # LimitFlags at 16: JOB_OBJECT_LIMIT_BREAKAWAY_OK
            lim.raw = bytes(16) + (0x800).to_bytes(4, "little") + bytes(124)
            if h:
                k.SetInformationJobObject(h, 9, lim, 144)
            if h and k.AssignProcessToJobObject(h, k.GetCurrentProcess() if proc is None else int(proc._handle)):
                self.h = h
            elif h:
                k.CloseHandle(h)
        except (OSError, AttributeError, TypeError, ValueError):
            pass

    def commit_now(self) -> float | None:
        """GB in use by the tree at this moment."""
        h = self.h
        if not h:
            return None
        import ctypes
        b = ctypes.create_string_buffer(16)            # JOBOBJECT_MEMORY_USAGE_INFORMATION: now, peak
        return int.from_bytes(b.raw[:8], "little") / GB if self.k.QueryInformationJobObject(h, 28, b, 16, None) else None

    def peak_commit(self) -> float | None:
        """GB, and closes the job."""
        if not self.h:
            return None
        import ctypes
        b = ctypes.create_string_buffer(144)            # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, 64-bit
        ok = self.k.QueryInformationJobObject(self.h, 9, b, 144, None)
        self.k.CloseHandle(self.h)
        self.h = None
        return int.from_bytes(b.raw[136:144], "little") / GB if ok else None   # PeakJobMemoryUsed


def _popen(cmd: list[str], env: dict):
    """The child at background priority and with no window: through nowin in the package, plainly as a copied file."""
    if __package__:
        from . import nowin
        return nowin.Popen(cmd, env=env)
    return subprocess.Popen(cmd, env=env, creationflags=0x4000 if sys.platform == "win32" else 0)   # below normal


def run(cmd: list[str], kind: str = "build", gb: float = BUILD_GB, cls: str | None = None, log=print) -> int:
    """cmd's exit code, started once there is room; its tree's peak is recorded as the kind's size when it succeeds."""
    env_cls = {CLASS_ENV: job_class(cls), **hold.env()}
    with hold(kind, gb, log, cls, measure=False) as h:
        p = _popen(cmd, {**os.environ, **env_cls})
        job = _Job(p)
        if not h.nested:
            h.follow(job)
        rc = p.wait()
        h.unfollow()
        peak = job.peak_commit()
        if not h.nested:
            _record_build(kind, peak, rc == 0)
        return rc


class Ask:
    """One job's request, asked again until it is admitted: ask(others) -> (ok, why); end() once it is over."""

    def __init__(self, ram: float, commit: float | None = None, label: str = "", cls: str | None = None,
                 brief: bool = False):
        self.brief = brief
        self.ram, self.commit = ram, commit if commit is not None else ram * COMMIT_PER_RAM
        self.label = label
        self.cls = job_class(cls)
        with _tlock:
            _seq[0] += 1
            self.id = f"{os.getpid()}-{_seq[0]}"
        self.t0 = time.time()
        self.why = ""
        self.reasons: dict[str, float] = {}
        self._last = self.t0

    def ask(self, others: int) -> tuple[bool, str]:
        now = time.time()
        waited = now - self.t0
        if self.why:
            self.reasons[self.why] = self.reasons.get(self.why, 0.0) + now - self._last
        self._last = now
        st, _ = state()
        cpu = cpu_cached() if others and st != "away" else None
        with _Lock():
            ok, why = _judge(st, self.cls, self.ram, self.commit, others, cpu, waited, self.id, self.brief)
            d = room_dir()
            if ok:
                (d / f"claim-{self.id}.json").write_text(json.dumps(
                    {"t": now, "ram": self.ram, "commit": self.commit,
                     "keep": BUILD_CLAIM_S if self.brief else CLAIM_S}), encoding="utf-8")
                self._unwait()
            else:
                (d / f"wait-{self.id}.json").write_text(json.dumps(
                    {"t": now, "id": self.id, "cls": self.cls, "since": self.t0, "label": self.label, "why": why}),
                    encoding="utf-8")
        if not ok:
            _held(st, why)
        self.why = "" if ok else why.split(" ", 2)[0] + " " + why.split(" ", 2)[1]
        return ok, f"{why} ({st})"

    def taken(self, gb: float) -> None:
        """The admitted job uses this much by now: only the rest of its size stays held back."""
        p = room_dir() / f"claim-{self.id}.json"
        try:
            tmp = p.with_suffix(".tmp")
            tmp.write_text(json.dumps({"t": time.time(), "ram": max(0.0, self.ram - gb), "commit": max(0.0, self.commit - gb),
                                       "keep": BUILD_CLAIM_S}), encoding="utf-8")
            os.replace(tmp, p)
        except OSError:
            pass

    def done(self) -> None:
        """The admitted job is over: what it claimed is free again."""
        for _ in range(20):
            try:
                (room_dir() / f"claim-{self.id}.json").unlink(missing_ok=True)
                return
            except OSError:                            # a virus scanner or indexer has the just-written file open
                time.sleep(0.05)

    def _unwait(self) -> None:
        try:
            (room_dir() / f"wait-{self.id}.json").unlink()
        except OSError:
            pass

    def end(self) -> None:
        """Forget the request; a wait of a minute or more is logged."""
        self._unwait()
        s = time.time() - self.t0
        if s >= 60 and self.reasons:
            try:
                with open(room_dir() / "waits.jsonl", "a", encoding="utf-8") as f:
                    f.write(json.dumps({"t": round(self.t0), "s": round(s), "cls": self.cls, "label": self.label,
                                        "why": {k: round(v) for k, v in self.reasons.items()}}) + "\n")
            except OSError:
                pass


def short_of_commit(need_gb: float = 0.5) -> bool:
    """A job pool's quick look: too little promised memory left for one more small job, whoever is at the machine."""
    c = memory()["commit"]
    return on() and c is not None and c < need_gb + COMMIT_RESERVE["away"]


# --- is it holding back too much -------------------------------------------------------------------------------------
def _held(st: str, why: str) -> None:
    """One line a minute, machine-wide, while anything waits. Never raises."""
    try:
        p, now = room_dir() / "held.jsonl", time.time()
        if p.exists() and now - p.stat().st_mtime < SAMPLE_S:
            return
        cpu, m = cpu_busy(), memory()
        p.parent.mkdir(parents=True, exist_ok=True)
        with _Lock():
            if p.exists() and now - p.stat().st_mtime < SAMPLE_S:
                return
            with open(p, "a", encoding="utf-8") as f:
                f.write(json.dumps({"t": round(now), "st": st, "cpu": None if cpu is None else round(cpu, 2),
                                    "ram": m["ram"] and round(m["ram"], 1), "commit": m["commit"] and round(m["commit"], 1),
                                    "why": " ".join(why.split(" ")[:2])}) + "\n")
    except (OSError, TypeError, KeyError):
        pass


def review(now: float | None = None) -> dict:
    """Since the last review: hours something waited, those with the CPU under IDLE_CPU busy (by state and by what was
    lacking), the free memory then, and whether a review is due."""
    now = now or time.time()
    d = room_dir()
    mark = _read(d / "reviewed.json") or {}
    if not mark.get("t"):
        mark = {"t": now, "note": "counting starts"}
        try:
            d.mkdir(parents=True, exist_ok=True)
            (d / "reviewed.json").write_text(json.dumps(mark), encoding="utf-8")
        except OSError:
            pass
    rows = []
    try:
        for line in (d / "held.jsonl").read_text(encoding="utf-8").splitlines():
            try:
                e = json.loads(line)
                if e["t"] >= mark["t"]:
                    rows.append(e)
            except (ValueError, KeyError, TypeError):
                continue
    except OSError:
        pass
    h = SAMPLE_S / 3600
    idle = [e for e in rows if e.get("cpu") is not None and e["cpu"] < IDLE_CPU]
    by: dict[str, float] = {}
    for e in idle:
        k = f"{e.get('st')}, {e.get('why')}"
        by[k] = by.get(k, 0.0) + h
    mid = lambda k: sorted(v)[len(v) // 2] if (v := [e[k] for e in idle if e.get(k) is not None]) else None   # noqa: E731
    days = (now - mark["t"]) / 86400
    return {"days": round(days, 1), "held_h": round(len(rows) * h, 1), "idle_h": round(len(idle) * h, 1),
            "idle_by": {k: round(v, 1) for k, v in sorted(by.items(), key=lambda x: -x[1])}, "idle_free_ram": mid("ram"),
            "idle_free_commit": mid("commit"), "last": mark.get("note", ""),
            "due": days >= REVIEW_DAYS or len(idle) * h >= IDLE_HOURS}


def review_text(r: dict) -> str:
    s = (f"last {r['days']:g} days: jobs held back {r['held_h']:g} h, {r['idle_h']:g} h of it with the CPU under "
         f"{IDLE_CPU:.0%} busy")
    if r["idle_by"]:
        s += (" (" + "; ".join(f"{k}: {v:g} h" for k, v in list(r["idle_by"].items())[:4])
              + f"); free then, at the median: RAM {r['idle_free_ram']} GB, promised memory {r['idle_free_commit']} GB")
    return s


def status_line() -> str | None:
    """For a session's start: None until a review is due."""
    try:
        r = review() if on() else {"due": False}
        return (f"machine room review due: {review_text(r)}. Lower the reserve that held idle hours back, or say why not, "
                "then `dkit room review --done NOTE`") if r["due"] else None
    except Exception:   # noqa: BLE001 (a status line, never a failure)
        return None


# --- by hand ---------------------------------------------------------------------------------------------------------
def cli_status(out=print) -> int:
    m, (st, why) = memory(), state()
    fmt = lambda v: "?" if v is None else f"{v:.1f}"   # noqa: E731
    out(f"free RAM {fmt(m['ram'])} GB, free promised memory {fmt(m['commit'])} of {fmt(m['commit_limit'])} GB; "
        f"{st} ({why}): keeping {RAM_RESERVE[st]:g} / {COMMIT_RESERVE[st]:g} GB" + ("" if on() else "; the check is off"))
    for w in _live("wait", WAITER_FRESH_S):
        out(f"waiting {(time.time() - w['since']) / 60:.0f} min [{w['cls']}] {w['label']}: {w['why']}")
    n, tot, by = 0, 0.0, {}
    try:
        for line in (room_dir() / "waits.jsonl").read_text(encoding="utf-8").splitlines():
            e = json.loads(line)
            if time.time() - e["t"] < 14 * 86400:
                n, tot = n + 1, tot + e["s"]
                for k, v in e["why"].items():
                    by[k] = by.get(k, 0) + v
    except (OSError, ValueError, KeyError):
        pass
    out(f"last 14 days: {n} wait(s) over a minute, {tot / 3600:.1f} h in all"
        + "".join(f"; {k} {v / 3600:.1f} h" for k, v in sorted(by.items(), key=lambda x: -x[1])))
    return 0


def selftest() -> dict:
    m = lambda ram, com: {"ram": ram, "commit": com}   # noqa: E731
    c = {
        "the night it failed: RAM free, promised memory gone": not rule("present", 0.8, 1.2, m(8.8, 0.8), 3)[0],
        "its control: the same with promised memory free": rule("present", 0.8, 1.2, m(16, 30), 3)[0],
        "present keeps the 12 GB": not rule("present", 0.8, 1.2, m(12.5, 60), 3)[0],
        "away keeps 3": rule("away", 0.8, 1.2, m(4, 60), 3)[0] and not rule("away", 0.8, 1.2, m(3.5, 60), 3)[0],
        "away and alone needs only its size": rule("away", 3, 5, m(3.1, 5.1), 0)[0],
        "present and alone: one small job": rule("present", 0.8, 1.2, m(6, 9), 0)[0],
        "... not a big one": not rule("present", 5, 9, m(12, 60), 0)[0],
        "... not beside a full-screen program": not rule("busy", 0.8, 1.2, m(6, 9), 0)[0],
        "present: small jobs run side by side": rule("present", 0.4, 0.9, m(10, 6), 9)[0]
        and not rule("present", 0.4, 0.9, m(6.2, 20), 9)[0] and not rule("busy", 0.4, 0.9, m(10, 20), 9)[0],
        "present: a build beside other work keeps 6 / 4": rule("present", 2.5, 2.5, m(10, 7), 3, brief=True)[0]
        and not rule("present", 2.5, 2.5, m(10, 7), 3)[0] and not rule("present", 2.5, 2.5, m(8, 20), 3, brief=True)[0],
        "... not beside a game": not rule("busy", 2.5, 2.5, m(13, 30), 3, brief=True)[0],
        "just-started jobs count": not rule("away", 1, 2, m(10, 10), 5, claimed=(7, 7))[0],
        "a full CPU waits": not rule("present", 1, 2, m(30, 60), 9, cpu=0.97)[0],
        "... but not for ever": rule("present", 1, 2, m(30, 60), 9, cpu=0.97, waited_s=200)[0],
        "... nor while away": rule("away", 1, 2, m(30, 60), 9, cpu=0.97)[0],
        "a borderless game is busy": bool(game_rule(5, {"exe": "g", "covers": True, "cloaked": False}, 40)),
        "a windowed game is busy": bool(game_rule(5, {"exe": "g", "covers": False, "cloaked": False}, 40)),
        "a full-screen terminal is not": not game_rule(2, {"exe": "t", "covers": True, "cloaked": False}, 3),
        "a light Steam game is busy": bool(game_rule(5, {"exe": "g", "path": "D:\\SteamLibrary\\steamapps\\common\\G\\g.exe",
                                                         "covers": True, "cloaked": False}, 2)),
        "the same game elsewhere goes by its drawing": not game_rule(5, {"exe": "g", "path": "D:\\G\\g.exe", "covers": True,
                                                                         "cloaked": False}, 2),
        "a check's cloaked window is not": not game_rule(5, {"exe": "g", "covers": True, "cloaked": True}, 90),
        "no readings admit": rule("present", 1, 2, m(None, None), 3)[0],
    }
    return {"ok": all(c.values()), "cases": c}


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if "--selftest" in argv:
        r = selftest()
        for k, v in r["cases"].items():
            print(("PASS  " if v else "FAIL  ") + k)
        return 0 if r["ok"] else 1
    if argv[:1] in ([], ["status"]):
        return cli_status()
    import argparse
    ap = argparse.ArgumentParser(prog="room")
    sub = ap.add_subparsers(dest="op", required=True)
    a_may = sub.add_parser("may-start")
    a_may.add_argument("--gb", type=float, default=1.5)
    a_may.add_argument("--class", dest="cls", choices=list(CLASSES))
    a_may.add_argument("--json", action="store_true")
    sub.add_parser("review").add_argument("--done", default="")
    a_run = sub.add_parser("run")
    a_run.add_argument("--kind", default="build")
    a_run.add_argument("--gb", type=float, default=BUILD_GB)
    a_run.add_argument("--class", dest="cls", choices=list(CLASSES))
    a_run.add_argument("cmd", nargs=argparse.REMAINDER)
    a = ap.parse_args(argv)
    if a.op == "may-start":
        ok, why, st = may_start(a.gb, cls=a.cls)
        print(json.dumps({"ok": ok, "why": why, "state": st}) if a.json else ("yes: " if ok else "no: ") + why)
        return 0 if ok else 1
    if a.op == "review":
        r = review()
        print(review_text(r) + ("; a review is due" if r["due"] else ""))
        if a.done:
            (room_dir() / "reviewed.json").write_text(json.dumps({"t": time.time(), "note": a.done}), encoding="utf-8")
            (room_dir() / "held.jsonl").unlink(missing_ok=True)
            print("recorded; the next period starts now")
        return 0
    cmd = a.cmd[1:] if a.cmd[:1] == ["--"] else a.cmd
    if not cmd:
        ap.error("run needs a command after --")
    return run(cmd, a.kind, a.gb, a.cls)


if __name__ == "__main__":
    raise SystemExit(main())
