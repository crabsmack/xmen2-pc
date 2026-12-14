"""achievecheck.py - RetroAchievements in XMen2Native, checked headless against a test server
(NOTES "Achievements"; platform/native/achievements.cpp).

The runner signs in from xmen2.ini's [achievements] and loads a set from XMEN2_RA_FAKE=DIR (DIR/<r>.json
answers each request, DIR/requests.log lists them), then plays the TAS's first frames. The set's
conditions are on g_TextWinTop ($FFC5A8, a word): 0 until sync 4,528, 5 from sync 4,529 (the first text
window; export.cpp's self-test comment), so with RetroAchievements' Mega Drive layout (the 68000's byte A
at A^1, as Genesis Plus GX keeps work RAM):

  8001  0xHc5a8=5      the word's low byte, 8 bits        unlocks at runner frame 4,529
  8002  0xc5a8=5       the word, 16 bits                   unlocks at runner frame 4,529
  8003  0xHc5a9=5      its high byte (the wrong layout)    never (the byte-order control)
  8004  0xHc5a8=5.5.   5 frames of it                      unlocks at 4,533, also through a quick save
                       and load inside those frames (XMEN2_HOTKEYS): the progress goes back with the state

  8005  1=1.300.       always, 300 hits                    unlocks a few hundred frames in (the control
                       for the warning entry: the same condition at an ordinary id)
  101000001            RetroAchievements' "Warning: Unknown Emulator" entry, as real sets carry it (1=1.300.):
                       rc_client raises its trigger event but never awards it; the runner logs `set warning`
                       and never announces or counts it

Cases: plain; the quick-save run (save, then load a few hundred frames later: 8004's frame is the plain
run's, and 8001/8002 unlock once); its negative control (XMEN2_RA_SKIP_RESTORE=1: the progress is not put
back, so 8004 unlocks at another frame). Also: every award says h=0 (casual), the User-Agent names the
program (xmen2-pc/...), the hash sent is the ROM's MD5, and the launcher's sign-in (launcher test script
`ra_signin`) writes the token and never the password.

Badges: a run whose test server serves every achievement's badge ("00000") as a solid magenta 64x64 PNG,
with XMEN2_CAPTURE_NOTICES=1 and XMEN2_CAPTURE: the badge fetched into the runner's achievements/ cache,
"shown" with the unlock, and ~32x32 magenta pixels in the captured notice near the run's end; its control
serves none: the notice without it and 0 magenta pixels (ffmpeg on PATH reads the captures).

    uv run tools/achievecheck.py [--frames 5200] [--out build/achievecheck] [--json]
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
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402
import harness  # noqa: E402
import xmen2check  # noqa: E402

TOKEN = "TestToken0123456789"
# The word is 5 for 5 to 9 frames from 4,529 (a probe: 5 hits unlock at 4,533, 10 not before 5,200), so
# the save and load fall inside that stretch:
HITS = 5            # 8004's hit count: plain, it unlocks at 4,533
SAVE_STEP = 4530    # the quick save, 2 hits in (after frame 4,530's conditions)
LOAD_STEP = 4532    # ... loaded at 4 hits: put back, 8004 unlocks at 4,533 again; not put back, at 4,531
WARNING_ID = 101000001   # RetroAchievements' warning entries start here (rc_client.c RC_CLIENT_ACHIEVEMENT_WARNING_ID)
BADGE_TAIL = 40     # the badge runs end this many frames after 8001's unlock, its notice (5 s) still showing
NOWIN = getattr(subprocess, "CREATE_NO_WINDOW", 0)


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


def fake_server(d: Path, md5: str, badge: bool = False) -> None:
    """The test server; with badge, every achievement's badge ("00000") a solid magenta 64x64 PNG
    (DIR/badges/00000.png)."""
    d.mkdir(parents=True, exist_ok=True)
    if badge:
        (d / "badges").mkdir()
        (d / "badges" / "00000.png").write_bytes(png_solid(64, 64, (255, 0, 255)))
    sets = {"Success": True, "GameId": 80, "Title": "X-Men 2: Clone Wars (test set)", "ConsoleId": 1,
            "ImageIconUrl": "", "RichPresenceGameId": 80, "RichPresencePatch": "",
            "Sets": [{"AchievementSetId": 1, "GameId": 80, "Title": None, "Type": "core", "ImageIconUrl": "",
                      "Achievements": [ach(8001, "low byte", "0xHc5a8=5"), ach(8002, "word", "0xc5a8=5"),
                                       ach(8003, "high byte (control)", "0xHc5a9=5"),
                                       ach(8004, "held", f"0xHc5a8=5.{HITS}."),
                                       ach(8005, "always (the warning's control)", "1=1.300."),
                                       ach(WARNING_ID, "Warning: Unknown Emulator", "1=1.300.", points=0)],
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


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--frames", type=int, default=5200)
    ap.add_argument("--out", default=str(common.BUILD / "achievecheck"))
    ap.add_argument("--no-launcher", action="store_true")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    common.ensure_rom()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    refs = harness.refs_dir()
    script = out / "tas.input"
    xmen2check.stepped_script(refs / "tas.input", refs / "tas-recomp-sync", script)
    hk = f"{SAVE_STEP}:save,{LOAD_STEP}:load"
    plain = run(out / "plain", script, a.frames, {})
    saved = run(out / "saveload", script, a.frames + (LOAD_STEP - SAVE_STEP), {"XMEN2_HOTKEYS": hk})
    control = run(out / "saveload-norestore", script, a.frames + (LOAD_STEP - SAVE_STEP),
                  {"XMEN2_HOTKEYS": hk, "XMEN2_RA_SKIP_RESTORE": "1"})
    # rewind: held 2 steps at 4,532 (frames 4,532 and 4,531 dropped, 4,531 and 4,532 played again)
    rw = f"{LOAD_STEP}:rewind2"
    rewound = run(out / "rewind", script, a.frames, {"XMEN2_HOTKEYS": rw})
    rw_control = run(out / "rewind-norestore", script, a.frames, {"XMEN2_HOTKEYS": rw, "XMEN2_RA_SKIP_RESTORE": "1"})
    # the badge in the unlock's notice, drawn into the capture (XMEN2_CAPTURE_NOTICES), and its control without one
    first = lambda r, i: (r["unlocks"].get(i) or [None])[0]   # noqa: E731
    bframes = (first(plain, 8001) or 4529) + BADGE_TAIL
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
        "8001 (low byte) at 4529": first(plain, 8001) == 4529,
        "8002 (word) at 4529": first(plain, 8002) == 4529,
        "8003 (high byte) never": 8003 not in plain["unlocks"],
        f"8004 ({HITS} frames) at {4529 + HITS - 1}": first(plain, 8004) == 4529 + HITS - 1,
        "save/load: 8004 at the plain run's frame": first(saved, 8004) == first(plain, 8004),
        "save/load: 8001 once": len(saved["unlocks"].get(8001, [])) == 1,
        "control (no restore): 8004 elsewhere": first(control, 8004) not in (None, first(plain, 8004)),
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
    ok = all(checks.values())
    res = {"ok": ok, "checks": checks, "plain": plain, "saveload": saved, "control": control, "rewind": rewound,
           "rewind_control": rw_control, "badge": badged, "badge_none": badge_none, "badge_px": [mag, mag_none],
           "launcher": launcher}
    (out / "result.json").write_text(json.dumps(res, indent=1), encoding="utf-8")
    if a.json:
        print(json.dumps(res))
    else:
        for k, v in checks.items():
            print(f"{'ok  ' if v else 'FAIL'} {k}")
        print(f"user agent: {plain['user_agent']}")
        print(f"unlocks: plain {plain['unlocks']}, save/load {saved['unlocks']}, control {control['unlocks']}, "
              f"rewind {rewound['unlocks']}, its control {rw_control['unlocks']}")
        print("PASS" if ok else "FAIL", out / "result.json")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
