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

Cases: plain; the quick-save run (save, then load a few hundred frames later: 8004's frame is the plain
run's, and 8001/8002 unlock once); its negative control (XMEN2_RA_SKIP_RESTORE=1: the progress is not put
back, so 8004 unlocks at another frame). Also: every award says h=0 (casual), the User-Agent names the
program (xmen2-pc/...), the hash sent is the ROM's MD5, and the launcher's sign-in (launcher test script
`ra_signin`) writes the token and never the password.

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


def ach(i: int, title: str, cond: str) -> dict:
    return {"ID": i, "Title": title, "Description": f"test: {cond}", "Flags": 3, "Points": 5, "MemAddr": cond,
            "Author": "test", "BadgeName": "00000", "Type": "", "Rarity": 1.0, "RarityHardcore": 1.0,
            "Created": 0, "Modified": 0}


def fake_server(d: Path, md5: str) -> None:
    d.mkdir(parents=True, exist_ok=True)
    sets = {"Success": True, "GameId": 80, "Title": "X-Men 2: Clone Wars (test set)", "ConsoleId": 1,
            "ImageIconUrl": "", "RichPresenceGameId": 80, "RichPresencePatch": "",
            "Sets": [{"AchievementSetId": 1, "GameId": 80, "Title": None, "Type": "core", "ImageIconUrl": "",
                      "Achievements": [ach(8001, "low byte", "0xHc5a8=5"), ach(8002, "word", "0xc5a8=5"),
                                       ach(8003, "high byte (control)", "0xHc5a9=5"),
                                       ach(8004, "held", f"0xHc5a8=5.{HITS}.")],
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


def run(out: Path, script: Path, frames: int, env_extra: dict[str, str]) -> dict:
    if out.exists():
        shutil.rmtree(out)
    run_dir = out / "runner"
    run_dir.mkdir(parents=True)
    src = xmen2check.exe_path(xmen2check.NATIVE_EXE)
    xmen2check.copy_runner(src, run_dir)
    (run_dir / "xmen2.ini").write_text(f"[achievements]\nenabled = 1\nuser = tester\ntoken = {TOKEN}\n", encoding="utf-8")
    md5 = hashlib.md5(common.ROM.read_bytes()).hexdigest()
    fake = out / "server"
    fake_server(fake, md5)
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
    return {"exit": p.returncode, "unlocks": unlocks, "hash": ua.group(1) if ua else None, "md5": md5,
            "user_agent": ua.group(2).strip() if ua else None, "requests": [r.split(" ", 2)[2].split("&")[0] for r in reqs],
            "awards": awards, "awards_casual": bool(awards) and all("&h=0" in a for a in awards),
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
    launcher = None if a.no_launcher else launcher_sign_in(out)

    first = lambda r, i: (r["unlocks"].get(i) or [None])[0]   # noqa: E731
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
    }
    if launcher:
        checks["launcher: token and user written"] = launcher["ini_has_token"] and launcher["ini_has_user"]
        checks["launcher: password nowhere"] = not launcher["password_in_ini"] and not launcher["password_in_log"]
    ok = all(checks.values())
    res = {"ok": ok, "checks": checks, "plain": plain, "saveload": saved, "control": control, "rewind": rewound,
           "rewind_control": rw_control, "launcher": launcher}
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
