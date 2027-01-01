"""achievecheck.py - RetroAchievements in XMen2Native, checked headless against a test server
(NOTES "Achievements"; platform/native/achievements.cpp).

The runner signs in from xmen2.ini's [achievements] and loads a set from XMEN2_RA_FAKE=DIR (DIR/<r>.json
answers each request, DIR/requests.log lists them), then plays the TAS's first frames. The set's
conditions are on g_TextWinTop ($FFC5A8, a word): 0 until sync 4,528, 5 from sync 4,529 (the first text
window), so with RetroAchievements' Mega Drive layout (the 68000's byte A at A^1, as Genesis Plus GX keeps
work RAM):

  8001  0xHc5a8=5      the word's low byte, 8 bits        unlocks at runner frame 4,529
  8002  0xc5a8=5       the word, 16 bits                   unlocks at runner frame 4,529
  8003  0xHc5a9=5      its high byte (the wrong layout)    never (the byte-order control)
  8004  0xHc5a8=5.5.   5 frames of it                      unlocks at 4,533, also through a quick save
                       and load inside those frames (XMEN2_HOTKEYS): the progress goes back with the state

  8005  1=1.300.       always, 300 hits                    unlocks a few hundred frames in (the control
                       for the warning entry: the same condition at an ordinary id), also when another run
                       of the program loads a save made on the way from disk (XMEN2_SAVE_DIR)
  101000001            RetroAchievements' "Warning: Unknown Emulator" entry, as real sets carry it (1=1.300.):
                       rc_client raises its trigger event but never awards it; the runner logs `set warning`
                       and never announces or counts it

Frame 4,529 comes from outside the client: a run that isn't signed in dumps the exporter's RAM image (the sync
rows' own, XMEN2_SYNC_DUMP), where $FFC5A8 must be 00 05 at sync 4,529 and 00 00 one sync before, sync N being
runner frame N. The byte-order control is planted too: XMEN2_RA_LAYOUT_PLANT=1 reads the 68000's own order, and
then exactly 8003 of the four must unlock, at 4,529, so the layout's own checks fail on that run. (Set for the
whole tool, the plant makes it fail.)

Cases: plain; the quick-save run (save, then load a few hundred frames later: 8004's frame is the plain
run's, and 8001/8002 unlock once); its negative control (XMEN2_RA_SKIP_RESTORE=1: the progress is not put
back, so 8004 unlocks at another frame). Also: every award says h=0 (casual), the User-Agent names the
program (xmen2-pc/...), the hash sent is the ROM's MD5, and the launcher's sign-in (launcher test script
`ra_signin`) writes the token and never the password.

Badges: a run whose test server serves every achievement's badge ("00000") as a solid magenta 64x64 PNG,
with XMEN2_CAPTURE_NOTICES=1 and XMEN2_CAPTURE: the badge fetched into the runner's achievements/ cache,
"shown" with the unlock, and ~32x32 magenta pixels in the captured notice near the run's end; its control
serves none: the notice without it and 0 magenta pixels (ffmpeg on PATH reads the captures).

Online (two seats, `xmen2check.py netplay` on a lossy loopback link, the rollback driver forcing a wrong guess
of the other seat's pad every MISPREDICT_EVERY rows: XMEN2_RB_FORCE_MISPREDICT): the conditions read only the
ticks every seat has confirmed. The plant (XMEN2_RA_NET_PLANT, test server only) makes the pads each frame's
tick ran with readable at RetroAchievements' $10000, 2 bytes a seat:

  8101  seat 0's pad with B, C and Start all held   the TAS never holds them together, and a forced guess flips
  8102  seat 1's pad, the same                       exactly those bits: true only on a mispredicted frame

The rule's session must never unlock 8101/8102, while 8001/8002/8004 unlock at 4,529/4,529/4,533 on both seats,
both seats read the same confirmed frames (the summary's hash up to frame ONLINE_FRAMES), the digests agree,
and rollbacks happened (the seats' rollback counts, frames kept and then replaced by a later run). Its control
(XMEN2_RA_NET_LIVE=1, the old rule: each frame as it is shown) must unlock the plant.

    uv run tools/achievecheck.py [--frames 5200] [--out build/achievecheck] [--no-online] [--json]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402
import harness  # noqa: E402
import xmen2check  # noqa: E402

TOKEN = "TestToken0123456789"
TEXT_WIN_TOP = 0xC5A8   # g_TextWinTop's offset in work RAM ($FFC5A8)
FRAME = 4529        # the first frame it is 5: read from the exporter's RAM image (ram_words), not from the client
# The word is 5 for 5 to 9 frames from there (5 hits unlock at 4,533, 10 not before 5,200), so the save and
# load fall inside that stretch:
HITS = 5            # 8004's hit count: plain, it unlocks at 4,533
SAVE_STEP = 4530    # the quick save, 2 hits in (after frame 4,530's conditions)
LOAD_STEP = 4532    # ... loaded at 4 hits: put back, 8004 unlocks at 4,533 again; not put back, at 4,531
WARNING_ID = 101000001   # RetroAchievements' warning entries start here (rc_client.c RC_CLIENT_ACHIEVEMENT_WARNING_ID)
BADGE_TAIL = 40     # the badge runs end this many frames after 8001's unlock, its notice (5 s) still showing
NOWIN = getattr(subprocess, "CREATE_NO_WINDOW", 0)
ONLINE_FRAMES = 4560          # the online sessions' length: past 8004's 4,533
ONLINE_LINK = "latency=60,jitter=10,loss=2,seed=7"
MISPREDICT_EVERY = 25         # the driver's forced wrong guess, every this many remote rows
# B (0x10), C (0x20), Start (0x80): the bits the driver's forced guess flips (netplay.cpp inject_flip_bits),
# all three held (rcheevos bit 4, 5, 7 of the pad's low byte)
PLANT = "0xQ{a:x}=1_0xR{a:x}=1_0xT{a:x}=1"


def ach(i: int, title: str, cond: str, points: int = 5) -> dict:
    return {"ID": i, "Title": title, "Description": f"test: {cond}", "Flags": 3, "Points": points, "MemAddr": cond,
            "Author": "test", "BadgeName": "00000", "Type": "", "Rarity": 1.0, "RarityHardcore": 1.0,
            "Created": 0, "Modified": 0}


def png_solid(w: int, h: int, rgb: tuple[int, int, int]) -> bytes:
    """A w x h PNG of one colour (8-bit RGB), without an image library."""
    import struct
    import zlib
    raw = b"".join(b"\0" + bytes(rgb) * w for _ in range(h))

    def chunk(t: bytes, d: bytes) -> bytes:
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def magenta_near_end(video: Path) -> int | None:
    """Pixels of the solid badge's magenta in a picture of the capture ~0.2 s before its end (None: no
    picture read)."""
    r = subprocess.run(["ffmpeg", "-loglevel", "error", "-sseof", "-0.2", "-i", str(video), "-frames:v", "1",
                        "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True, creationflags=NOWIN)
    b = r.stdout
    if r.returncode or not b:
        return None
    return sum(1 for i in range(0, len(b) - 2, 3) if b[i] > 200 and b[i + 1] < 60 and b[i + 2] > 200)


def fake_server(d: Path, md5: str, badge: bool = False, plant: bool = False) -> None:
    """The test server; with badge, every achievement's badge ("00000") a solid magenta 64x64 PNG
    (DIR/badges/00000.png); with plant, the online check's 8101/8102 on the pads region at $10000."""
    d.mkdir(parents=True, exist_ok=True)
    if badge:
        (d / "badges").mkdir()
        (d / "badges" / "00000.png").write_bytes(png_solid(64, 64, (255, 0, 255)))
    planted = [ach(8101, "seat 0's pad guessed (the plant)", PLANT.format(a=0x10001)),
               ach(8102, "seat 1's pad guessed (the plant)", PLANT.format(a=0x10003))] if plant else []
    sets = {"Success": True, "GameId": 80, "Title": "X-Men 2: Clone Wars (test set)", "ConsoleId": 1,
            "ImageIconUrl": "", "RichPresenceGameId": 80, "RichPresencePatch": "",
            "Sets": [{"AchievementSetId": 1, "GameId": 80, "Title": None, "Type": "core", "ImageIconUrl": "",
                      "Achievements": [ach(8001, "low byte", "0xHc5a8=5"), ach(8002, "word", "0xc5a8=5"),
                                       ach(8003, "high byte (control)", "0xHc5a9=5"),
                                       ach(8004, "held", f"0xHc5a8=5.{HITS}."),
                                       ach(8005, "always (the warning's control)", "1=1.300."),
                                       ach(WARNING_ID, "Warning: Unknown Emulator", "1=1.300.", points=0),
                                       *planted],
                      "Leaderboards": []}]}
    files = {
        "login2": {"Success": True, "User": "tester", "DisplayName": "Tester", "Token": TOKEN, "Score": 0,
                   "SoftcoreScore": 0, "Messages": 0, "Permissions": 1, "AccountType": "Registered"},
        "achievementsets": sets,
        "startsession": {"Success": True, "Unlocks": [], "HardcoreUnlocks": []},
        "awardachievement": {"Success": True, "Score": 0, "SoftcoreScore": 5, "AchievementID": 0,
                             "AchievementsRemaining": 1},
        "ping": {"Success": True},
    }
    for name, body in files.items():
        (d / f"{name}.json").write_text(json.dumps(body), encoding="utf-8")
    (d / "requests.log").write_text("", encoding="utf-8")
    (d / "md5.txt").write_text(md5, encoding="utf-8")


def run(out: Path, script: Path, frames: int, env_extra: dict[str, str], badge: bool = False) -> dict:
    if out.exists():
        shutil.rmtree(out)
    run_dir = out / "runner"   # its own achievements/ badge cache too
    run_dir.mkdir(parents=True)
    src = xmen2check.exe_path(xmen2check.NATIVE_EXE)
    xmen2check.copy_runner(src, run_dir)
    (run_dir / "xmen2.ini").write_text(f"[achievements]\nenabled = 1\nuser = tester\ntoken = {TOKEN}\n", encoding="utf-8")
    md5 = hashlib.md5(common.ROM.read_bytes()).hexdigest()
    fake = out / "server"
    fake_server(fake, md5, badge)
    env = {**os.environ, "SDL_AUDIODRIVER": "dummy", "GENESIS_NO_LAUNCHER": "1", "XMEN2_RA_FAKE": str(fake),
           "XMEN2_NO_MESSAGEBOX": "1", **env_extra}
    p = subprocess.run([str(run_dir / src.name), str(common.ROM), "--benchmark", str(frames), "--input-script", str(script)],
                       capture_output=True, text=True, errors="replace", env=env, timeout=1800)
    (out / "runner.log").write_text(p.stderr, encoding="utf-8")
    unlocks: dict[int, list[int]] = {}
    for m in re.finditer(r"\[achievements\] unlocked (\d+) \"[^\"]*\" at frame (\d+)", p.stderr):
        unlocks.setdefault(int(m.group(1)), []).append(int(m.group(2)))
    ua = re.search(r"\[achievements\] casual mode, ROM ([0-9a-f]{32}), as (.+)", p.stderr)
    reqs = (fake / "requests.log").read_text(encoding="utf-8").splitlines()
    awards = [r for r in reqs if "r=awardachievement" in r]
    counters = next((json.loads(l.split("counters ", 1)[1]) for l in reversed(p.stderr.splitlines())
                     if l.startswith("[xmen2] counters ")), {})
    warnings = [int(m.group(1)) for m in re.finditer(r"\[achievements\] set warning (\d+) \"[^\"]*\" \(not announced\)",
                                                     p.stderr)]
    badge_lines = re.findall(r"\[achievements\] badge (\S+): (.+)", p.stderr)
    return {"exit": p.returncode, "unlocks": unlocks, "hash": ua.group(1) if ua else None, "md5": md5,
            "warnings": warnings, "badge_lines": badge_lines,
            "user_agent": ua.group(2).strip() if ua else None, "requests": [r.split(" ", 2)[2].split("&")[0] for r in reqs],
            "awards": awards, "awards_casual": bool(awards) and all("&h=0" in a for a in awards),
            "warning_awarded": any(re.search(rf"[&?]a={WARNING_ID}(&|$)", a) for a in awards),
            "token_in_log": TOKEN in (fake / "requests.log").read_text(encoding="utf-8"),
            "achievements": counters.get("host", {}).get("achievements") if isinstance(counters.get("host"), dict)
            else counters.get("achievements")}


def ram_words(out: Path, script: Path, syncs: list[int]) -> dict:
    """g_TextWinTop's two bytes, in the 68000's order, at these sync points of a run with no achievements at all:
    the exporter's RAM image (XMEN2_SYNC_DUMP). frames: each one's runner frame, from the sync rows."""
    if out.exists():
        shutil.rmtree(out)
    run_dir = out / "runner"
    run_dir.mkdir(parents=True)
    src = xmen2check.exe_path(xmen2check.NATIVE_EXE)
    xmen2check.copy_runner(src, run_dir)
    env = {k: v for k, v in os.environ.items() if not k.startswith("XMEN2_RA_")}
    env.update({"SDL_AUDIODRIVER": "dummy", "GENESIS_NO_LAUNCHER": "1", "XMEN2_NO_MESSAGEBOX": "1",
                "XMEN2_SYNC_DUMP": ",".join(map(str, syncs)), "XMEN2_DUMP_DIR": str(out),
                "XMEN2_SYNC_CSV": str(out / "sync.csv")})
    p = subprocess.run([str(run_dir / src.name), str(common.ROM), "--benchmark", str(max(syncs) + 1),
                        "--input-script", str(script)], capture_output=True, text=True, errors="replace", env=env,
                       timeout=1800)
    (out / "runner.log").write_text(p.stderr, encoding="utf-8")
    words, frames = {}, {}
    for s in syncs:
        f = out / f"s{s:06d}.ram"
        if f.is_file():
            words[s] = f.read_bytes()[TEXT_WIN_TOP:TEXT_WIN_TOP + 2].hex(" ")
    if (out / "sync.csv").is_file():
        for line in (out / "sync.csv").read_text(encoding="utf-8").splitlines()[1:]:
            c = line.split(",")
            if int(c[0]) in syncs:
                frames[int(c[0])] = int(c[1])
    return {"exit": p.returncode, "words": words, "frames": frames, "client": "[achievements]" in p.stderr}


def layout_checks(unlocks: dict[int, list[int]]) -> dict[str, bool]:
    """What says the conditions read RetroAchievements' layout: true of the plain run, and false of the planted one."""
    return {f"8001 (low byte) at {FRAME}": unlocks.get(8001) == [FRAME],
            f"8002 (word) at {FRAME}": unlocks.get(8002) == [FRAME],
            "8003 (high byte) never": 8003 not in unlocks}


def launcher_sign_in(out: Path) -> dict:
    """The launcher's Achievements page: ra_signin through the test server, then the file it wrote."""
    d = out / "launcher"
    if d.exists():
        shutil.rmtree(d)
    run_dir = d / "runner"
    run_dir.mkdir(parents=True)
    src = xmen2check.exe_path(xmen2check.NATIVE_EXE)
    xmen2check.copy_runner(src, run_dir)
    fake = d / "server"
    fake_server(fake, "")
    script = d / "launcher.txt"
    shots = d / "shots"
    shots.mkdir()
    script.write_text("tab achievements\nra_signin tester s3cret-Pa55\nwait signed\n"
                      f"shot {shots / 'achievements.bmp'}\npress quit\n", encoding="utf-8")
    env = {**os.environ, "SDL_AUDIODRIVER": "dummy", "SDL_VIDEODRIVER": "dummy", "XMEN2_RA_FAKE": str(fake),
           "XMEN2_LAUNCHER_TEST": str(script),
           "XMEN2_NO_MESSAGEBOX": "1"}
    p = subprocess.run([str(run_dir / src.name), "--launcher"], capture_output=True, text=True, errors="replace",
                       env=env, timeout=300)
    (d / "runner.log").write_text(p.stderr, encoding="utf-8")
    ini = run_dir / "xmen2.ini"
    text = ini.read_text(encoding="utf-8") if ini.is_file() else ""
    reqs = (fake / "requests.log").read_text(encoding="utf-8")
    return {"exit": p.returncode, "ini_has_token": f"token = {TOKEN}" in text, "ini_has_user": "user = tester" in text,
            "password_in_ini": "s3cret" in text, "password_in_log": "s3cret" in reqs,
            "login_sent": "r=login2" in reqs, "shot": str(shots / "achievements.bmp")}


ONLINE_LINE = re.compile(r"\[achievements\] online: (live|confirmed), (\d+) frames read from (\d+) confirmed ticks "
                         r"\(the last tick (-?\d+), frame (\d+)\), (\d+) replaced by a later run, (\d+) runs of a tick "
                         r"already read, (\d+) never confirmed, (\d+) dropped, peak (\d+) kept, (\d+) before the first "
                         r"tick, hash ([0-9a-f]{16}) over (\d+) frames")


def online_start(out: Path, script: Path, live: bool) -> tuple[subprocess.Popen, Path, Path]:
    """A two-seat netplay session signed in to the test server with the plant (the old rule with live), started
    in the background: (process, its directory, its stdout file)."""
    d = out / ("online-live" if live else "online")
    if d.exists():
        shutil.rmtree(d)
    d.mkdir(parents=True)
    fake = d / "server"
    fake_server(fake, hashlib.md5(common.ROM.read_bytes()).hexdigest(), plant=True)
    inp = d / "input.input"
    xmen2check.write_script(xmen2check.input_pads(script)[:ONLINE_FRAMES], inp)
    env = {**os.environ, "XMEN2_RA_FAKE": str(fake), "XMEN2_RA_USER": "tester", "XMEN2_RA_TOKEN": TOKEN,
           "XMEN2_NO_MESSAGEBOX": "1", "XMEN2_RB_FORCE_MISPREDICT": str(MISPREDICT_EVERY), "XMEN2_RA_NET_PLANT": "1",
           "XMEN2_RA_NET_HASH_UPTO": str(ONLINE_FRAMES)}
    if live:
        env["XMEN2_RA_NET_LIVE"] = "1"
    so = d / "netplay.json"
    cmd = [sys.executable, str(Path(__file__).resolve().parent / "xmen2check.py"), "netplay", "--json", "--seats", "2",
           "--transport", "lan", "--input", str(inp), "--link", ONLINE_LINK, "--out", str(d / "np"), "--timeout", "900"]
    f = open(so, "w", encoding="utf-8")
    p = subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT, env=env, creationflags=NOWIN)
    p._out_file = f  # type: ignore[attr-defined]
    return p, d, so


def online_finish(p: subprocess.Popen, d: Path, so: Path) -> dict:
    """The session's seats: exit, unlocks, the online summary line, the forced guesses, rollbacks, digests."""
    try:
        p.wait(timeout=1200)
    except subprocess.TimeoutExpired:
        p.kill()   # this process only (by its handle); the harness kills its own seats on its timeout
        p.wait()
    p._out_file.close()  # type: ignore[attr-defined]
    text = so.read_text(encoding="utf-8", errors="replace")
    j = next((json.loads(l) for l in reversed(text.splitlines()) if l.startswith("{")), {})
    seats = []
    for s in j.get("seats", []):
        log = Path(s["log"]).read_text(encoding="utf-8", errors="replace") if Path(s["log"]).is_file() else ""
        unlocks: dict[int, list[int]] = {}
        for m in re.finditer(r"\[achievements\] unlocked (\d+) \"[^\"]*\" at frame (\d+)", log):
            unlocks.setdefault(int(m.group(1)), []).append(int(m.group(2)))
        m = ONLINE_LINE.search(log)
        summ = None
        if m:
            g = m.groups()
            summ = {"rule": g[0], "frames": int(g[1]), "ticks": int(g[2]), "last_tick": int(g[3]), "last_frame": int(g[4]),
                    "replaced": int(g[5]), "rerun": int(g[6]), "unconfirmed": int(g[7]), "dropped": int(g[8]),
                    "peak": int(g[9]), "before": int(g[10]), "hash": g[11], "hashed": int(g[12])}
        dig = Path(s["digest_csv"])
        seats.append({"seat": s["seat"], "exit": s["exit"], "rollbacks": s.get("rollbacks"),
                      "replayed_ticks": s.get("replayed_ticks"), "unlocks": unlocks, "online": summ,
                      "forced_guesses": len(re.findall(r"forced late row", log)),
                      "digests": dig.read_text() if dig.is_file() else None, "log": s["log"]})
    return {"ok": j.get("ok", False), "seats": seats, "dir": str(d)}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--frames", type=int, default=5200)
    ap.add_argument("--out", default=str(common.BUILD / "achievecheck"))
    ap.add_argument("--no-launcher", action="store_true")
    ap.add_argument("--no-online", action="store_true", help="skip the two-seat sessions (~1.5 min, run alongside)")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    common.ensure_rom()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    refs = harness.refs_dir()
    script = out / "tas.input"
    xmen2check.stepped_script(refs / "tas.input", refs / "tas-recomp-sync", script)
    # the online sessions are paced at the console's rate: they run alongside the headless runs below
    sessions = [] if a.no_online else [online_start(out, script, live=False), online_start(out, script, live=True)]
    hk = f"{SAVE_STEP}:save,{LOAD_STEP}:load"
    # the frame's anchor and the byte-order plant run beside the plain run (short, a core each)
    pool = ThreadPoolExecutor(2)
    anchor_run = pool.submit(ram_words, out / "anchor", script, [FRAME - 1, FRAME])
    planted_run = pool.submit(run, out / "layout-plant", script, a.frames, {"XMEN2_RA_LAYOUT_PLANT": "1"})
    plain = run(out / "plain", script, a.frames, {})
    anchor, planted = anchor_run.result(), planted_run.result()
    pool.shutdown()
    saved = run(out / "saveload", script, a.frames + (LOAD_STEP - SAVE_STEP), {"XMEN2_HOTKEYS": hk})
    control = run(out / "saveload-norestore", script, a.frames + (LOAD_STEP - SAVE_STEP),
                  {"XMEN2_HOTKEYS": hk, "XMEN2_RA_SKIP_RESTORE": "1"})
    # rewind: held 2 steps at 4,532 (frames 4,532 and 4,531 dropped, 4,531 and 4,532 played again)
    rw = f"{LOAD_STEP}:rewind2"
    rewound = run(out / "rewind", script, a.frames, {"XMEN2_HOTKEYS": rw})
    rw_control = run(out / "rewind-norestore", script, a.frames, {"XMEN2_HOTKEYS": rw, "XMEN2_RA_SKIP_RESTORE": "1"})
    # a quick save kept on disk (8005 at about 200 of its 300 hits), loaded by another run of the program: once its set
    # is there, and at its frame 2, before that (the progress waits for the set: a few frames' hits are missed)
    disk = {"XMEN2_SAVE_DIR": str(out / "disk-saves"), "XMEN2_HOTKEYS": "200:save"}
    shutil.rmtree(out / "disk-saves", ignore_errors=True)
    run(out / "disk-save", script, 202, disk)
    disk["XMEN2_HOTKEYS"] = "30:load"
    disked = run(out / "disk-load", script, 700, disk)
    disk_control = run(out / "disk-norestore", script, 700, {**disk, "XMEN2_RA_SKIP_RESTORE": "1"})
    disk_early = run(out / "disk-early", script, 700, {**disk, "XMEN2_HOTKEYS": "2:load"})
    # the badge in the unlock's notice, drawn into the capture (XMEN2_CAPTURE_NOTICES), and its control without one
    first = lambda r, i: (r["unlocks"].get(i) or [None])[0]   # noqa: E731
    bframes = (first(plain, 8001) or FRAME) + BADGE_TAIL
    badged = run(out / "badge", script, bframes, {"XMEN2_CAPTURE_NOTICES": "1",
                                                  "XMEN2_CAPTURE": str(out / "badge.mkv")}, badge=True)
    badge_none = run(out / "badge-none", script, bframes, {"XMEN2_CAPTURE_NOTICES": "1",
                                                           "XMEN2_CAPTURE": str(out / "badge-none.mkv")})
    mag = magenta_near_end(out / "badge.mkv")
    mag_none = magenta_near_end(out / "badge-none.mkv")
    bc = (badged["achievements"] or {}).get("badges") or {}
    bc_none = (badge_none["achievements"] or {}).get("badges") or {}
    launcher = None if a.no_launcher else launcher_sign_in(out)

    n_unlocks = sum(len(v) for v in plain["unlocks"].values())
    checks = {
        f"frame {FRAME} without the client: $FFC5A8 in the exporter's RAM is {anchor['words'].get(FRAME)} there, "
        f"{anchor['words'].get(FRAME - 1)} one sync before":
            anchor["exit"] == 0 and not anchor["client"] and anchor["words"] == {FRAME - 1: "00 00", FRAME: "00 05"}
            and anchor["frames"] == {FRAME - 1: FRAME - 1, FRAME: FRAME},
        **layout_checks(plain["unlocks"]),
        f"byte-order plant: of 8001-8004 exactly 8003 unlocks, at {FRAME}, and the layout's checks fail on it":
            planted["exit"] == 0 and {i: f for i, f in planted["unlocks"].items() if 8001 <= i <= 8004} == {8003: [FRAME]}
            and not any(layout_checks(planted["unlocks"]).values()),
        f"8004 ({HITS} frames) at {FRAME + HITS - 1}": first(plain, 8004) == FRAME + HITS - 1,
        "save/load: 8004 at the plain run's frame": first(saved, 8004) == first(plain, 8004),
        "save/load: 8001 once": len(saved["unlocks"].get(8001, [])) == 1,
        "control (no restore): 8004 elsewhere": first(control, 8004) not in (None, first(plain, 8004)),
        "saved to disk, loaded by another run: 8005 at the plain run's frame": first(disked, 8005) == first(plain, 8005) is not None,
        "... before its set was there: 8005 within 10 frames of it": 0 <= (first(disk_early, 8005) or 0) - (first(plain, 8005) or 9999) <= 10,
        "its control (no restore): 8005 over 100 frames later": (first(disk_control, 8005) or 0) > (first(plain, 8005) or 9999) + 100,
        "rewind: 8004 at the plain run's frame": first(rewound, 8004) == first(plain, 8004),
        "rewind control (no restore): 8004 elsewhere": first(rw_control, 8004) not in (None, first(plain, 8004)),
        "awards casual (h=0)": plain["awards_casual"] and saved["awards_casual"],
        "hash = the ROM's MD5": plain["hash"] == plain["md5"],
        "user agent names xmen2-pc": bool(plain["user_agent"]) and plain["user_agent"].startswith("xmen2-pc/"),
        "token not logged": not plain["token_in_log"],
        "exits 0": plain["exit"] == 0 and saved["exit"] == 0 and control["exit"] == 0,
        f"warning {WARNING_ID}: logged as a set warning, never unlocked, counted or awarded":
            plain["warnings"] == [WARNING_ID] and WARNING_ID not in plain["unlocks"] and not plain["warning_awarded"]
            and (plain["achievements"] or {}).get("unlocks") == n_unlocks,
        "warning control (8005, the same condition at an ordinary id): unlocked once":
            len(plain["unlocks"].get(8005, [])) == 1,
        f"badge: fetched from the test server, shown with the unlock, {mag} magenta px in the captured notice":
            bc.get("fetched") == 1 and bc.get("shown", 0) >= 1 and ("00000", "shown") in badged["badge_lines"]
            and mag is not None and mag >= 32 * 32 // 2 and badged["exit"] == 0,
        f"badge control (none served): the notice without it, {mag_none} magenta px":
            bc_none.get("fetched") == 0 and bc_none.get("failed") == 1 and bc_none.get("shown") == 0
            and ("00000", "not cached, the notice without it") in badge_none["badge_lines"] and mag_none == 0
            and badge_none["exit"] == 0,
    }
    if launcher:
        checks["launcher: token and user written"] = launcher["ini_has_token"] and launcher["ini_has_user"]
        checks["launcher: password nowhere"] = not launcher["password_in_ini"] and not launcher["password_in_log"]
    on = on_live = None
    if sessions:
        on, on_live = (online_finish(*s) for s in sessions)
        st, lv = on["seats"], on_live["seats"]
        sm = [s["online"] or {} for s in st]
        got = lambda s, i: (s["unlocks"].get(i) or [None])[0]   # noqa: E731
        plant_on = lambda ss: sorted({i for s in ss for i in s["unlocks"] if i in (8101, 8102)})   # noqa: E731
        checks.update({
            "online: both seats exit 0, the same digests": on["ok"] and len(st) == 2 and all(s["exit"] == 0 for s in st)
                and bool(st[0]["digests"]) and st[0]["digests"] == st[1]["digests"],
            f"online: rollbacks happened ({[s['rollbacks'] for s in st]} a seat, {[s['forced_guesses'] for s in st]} "
            f"forced wrong guesses, {[m.get('replaced') for m in sm]} kept frames replaced by a later run)":
                all((s["rollbacks"] or 0) > 0 and s["forced_guesses"] > 0 for s in st)
                and all((m.get("replaced") or 0) > 0 for m in sm),
            "online: the rule's summary on both seats (confirmed, none dropped)":
                all(m.get("rule") == "confirmed" and m.get("dropped") == 0 for m in sm) and len(sm) == 2,
            f"online: both seats read the same confirmed frames up to {ONLINE_FRAMES} "
            f"({[m.get('hashed') for m in sm]}, hash {[m.get('hash') for m in sm]})":
                len(sm) == 2 and sm[0].get("hashed") == sm[1].get("hashed") == ONLINE_FRAMES
                and sm[0].get("hash") == sm[1].get("hash"),
            f"online: 8001/8002 at {FRAME}, 8004 at {FRAME + HITS - 1} on both seats (confirmed frames, the plain "
            "run's frames)":
                len(st) == 2 and all(got(s, 8001) == first(plain, 8001) == FRAME and got(s, 8002) == FRAME
                                     and got(s, 8004) == first(plain, 8004) for s in st),
            "online: the plant (true only on a mispredicted frame) never unlocks": len(st) == 2 and not plant_on(st),
            f"online control (the old rule, each frame as shown): the plant unlocks ({plant_on(lv)}), "
            f"{[s['rollbacks'] for s in lv]} rollbacks":
                on_live["ok"] and bool(plant_on(lv)) and all((s["rollbacks"] or 0) > 0 for s in lv),
        })
    ok = all(checks.values())
    res = {"ok": ok, "checks": checks, "anchor": anchor, "plain": plain, "layout_plant": planted, "saveload": saved, "control": control, "rewind": rewound,
           "rewind_control": rw_control, "badge": badged, "badge_none": badge_none, "badge_px": [mag, mag_none],
           "launcher": launcher, "online": on, "online_live": on_live}
    (out / "result.json").write_text(json.dumps(res, indent=1), encoding="utf-8")
    if a.json:
        print(json.dumps(res))
    else:
        for k, v in checks.items():
            print(f"{'ok  ' if v else 'FAIL'} {k}")
        print(f"user agent: {plain['user_agent']}")
        print(f"unlocks: plain {plain['unlocks']}, byte-order plant {planted['unlocks']}, save/load {saved['unlocks']}, control {control['unlocks']}, "
              f"rewind {rewound['unlocks']}, its control {rw_control['unlocks']}")
        if on:
            print(f"online: unlocks {[s['unlocks'] for s in on['seats']]}, control {[s['unlocks'] for s in on_live['seats']]}; "
                  f"summary {[s['online'] for s in on['seats']]}")
        print("PASS" if ok else "FAIL", out / "result.json")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
