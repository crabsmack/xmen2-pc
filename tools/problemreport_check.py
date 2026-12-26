"""The launcher's "Report a problem" (platform/native/problem_report.cpp; docs/NOTES.md "Report a problem").

    uv run tools/problemreport_check.py [CASE ...] [--exe EXE] [--out DIR]     ~15 s, no window, no browser, no ROM

The launcher itself, headless (XMEN2_LAUNCHER_TEST: `report` presses the button), side by side, each in a folder of its
own planted as a player's would be: logs, crash reports, settings, and things that must stay out (a ROM, saves,
recordings, screenshots). Nothing is opened or posted: the folder and the address are printed.
  planted    the zip beside the program holds exactly the expected files; every planted name, folder, address, join
             code and sign-in is gone from all of them, and what a report needs is still there
  own-log    started as by a double-click, the launcher keeping its own log: this run's and the run before's
  readonly   the program's folder can't be written: logs, reports and the zip in the app-data folder
  nowhere    neither can be written: no zip, the page still offered
  empty      no log or crash report yet: the zip says so, the page still offered
  long       a 9 MB log: its start and end, under GitHub's size limit, nothing planted left at the cut
  control    planted with nothing taken out (XMEN2_REPORT_NOREDACT=1): the same judge must find every plant
In each the address must be the new-issue page with the version, the system and the questions, and nothing else.
It also runs by itself on Linux: python3 tools/problemreport_check.py --exe EXE, not as root
(root writes to a read-only folder). Exit 1 on any failure."""
from __future__ import annotations

import argparse
import getpass
import io
import os
import platform
import re
import shutil
import subprocess
import sys
import time
import urllib.parse
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402

WIN = sys.platform == "win32"
PAGE = "https://github.com/crabsmack/xmen2-pc/issues/new"
VERSION = "9.8.7"
CASES = ("planted", "own-log", "readonly", "nowhere", "empty", "long", "control")

USER, COMPUTER, RA_USER, RA_TOKEN = "Zebulon", "QUARTZ-PC7", "AchieverZed", "tok3nPLANTED99x"
CODE = "XM2-5AB3-K9QF-M2PX-TV7"
SHELF, ROMS, PRESETS = "Quillfeather Projects", "Marrowby, my ROMs", "Tamsin's shaders"
ADDRESSES = ("203.0.113.77", "192.168.77.5", "2001:db8:77::5", "00:1b:44:11:3a:b7")
HOST = "friend.example.net"
STAMPS = ("20251201-101010", "20251202-101010", "20251203-101010", "20251203-101010-2", "20251204-101010")
PADS = "PADS 000 000\nWAIT 100\nPADS 080 000\nWAIT 8\nPADS 0C0 001\nWAIT 60\n"


def paths(home: str, prog: str) -> dict[str, str]:
    s = "\\" if WIN else "/"
    drive = "D:\\" if WIN else "/mnt/"
    return {"rom": f"{drive}{SHELF}{s}{ROMS}{s}game one.md", "preset": f"{home}{s}{PRESETS}{s}crt.slangp",
            "swap": f"{drive}{SHELF}{s}swap", "prog": prog, "home": home}


def log_text(p: dict[str, str], which: str) -> str:
    esc = p["rom"].replace("\\", "\\\\")
    return f"""[diag] log file xmen2.log ({which})
[diag] build v{VERSION} abcdef0; started 2025-12-04 12:34:56 UTC
[diag] SDL 2.28.5, GPU Some Card (driver 32.0.15.6094)
[diag] options {{"widescreen": "16:9", "shader_preset": "{p['preset']}"}}
[native] cannot read {p['rom']}: No such file or directory
[native] {{"rom": "{esc}", "frames": 1200}}
[native] opened '{p['prog']}/xmen2.ini' and {p['preset'].replace(chr(92), '/')} --options widescreen=16:9
[native] home {p['home']}
[native] home is {p['home']} (as set)
[native] shader_preset=hidden-shelf/crt.slangp,widescreen=16:9
[diag] options {{"shader_preset": "hidden-shelf/deep/crt.slangp", "lives": "inf"}}
[native] beside {p['prog']} (x86){'/' if not WIN else chr(92)}hidden-shelf{'/' if not WIN else chr(92)}b.md
[native] address file:///{p['rom'].replace(chr(92), '/').lstrip('/')}
[native] {'a share, ' + chr(92) * 2 + 'marrowbyserver' + chr(92) + 'Quillfeather' + chr(92) + 'a.md' if WIN else 'from file:///home/marrowby/Quillfeather/a.md'}
[native] another's home {'C:' + chr(92) + 'Users' + chr(92) + 'Marrowby Quill' if WIN else '/home/marrowby'}
[room] {USER.upper()} on {COMPUTER.lower()}: code {CODE}, also {CODE.lower()}
[room] peer {ADDRESSES[0]}:7000, local {ADDRESSES[1]}:7001, again {ADDRESSES[0]}:7000, 127.0.0.1:7002
[room] candidate {ADDRESSES[2]} 7000 typ host, adapter {ADDRESSES[3]}
[diag] end: 60 s, frame 3600: speed 99.9%; ms p50/p99/max: logic 1.0/2.0/3.0; 4:3 or 16:9 / 16:10; at 12:34:56
[native] see https://github.com/crabsmack/xmen2-pc/issues
[native] {which} is whole
"""


def settings(p: dict[str, str]) -> str:
    return f"""# settings
[rom]
path = {p['rom']}
[options]
lives = inf
shader_preset = hidden-shelf/deep/crt.slangp
[netplay]
# the launcher's online settings, as last used
mode = join
players = 3
seat = 2
connection = code
router = 1
port = 7123
host = {HOST}
folder = {p['swap']}
code = {CODE}
[achievements]
# signed in as {RA_USER}
enabled = 1
user = {RA_USER}
token = {RA_TOKEN}
[player1]
a = Z
"""


def report_text(p: dict[str, str], stamp: str) -> str:
    return (f"X-Men 2: Clone Wars (native PC port) stopped.\n\nWhy:      report {stamp}\n"
            f"Options:  lives=inf,shader_preset={p['preset']},widescreen=16:9 (at the stop)\n"
            f"  XMen2.exe \"game one.md\" --benchmark 1200 --options shader_preset={p['preset']},lives=inf\n")


def inputs_text(p: dict[str, str]) -> str:
    return f"# replay: XMen2.exe \"game one.md\" --options shader_preset={p['preset']}\n{PADS}OPTION shader_preset {p['preset']}\n"


def plant(case: str, prog: Path, user: Path, p: dict[str, str]) -> None:
    (prog / "build.txt").write_text(f"v{VERSION} abcdef0\n")
    if case == "empty":
        return
    where = user if case == "readonly" else prog
    where.mkdir(parents=True, exist_ok=True)
    enc = {"encoding": "utf-8", "newline": "\n"}
    body = log_text(p, "this run")
    if case == "long":   # the plants all through it, so also where it is cut
        body = body + (log_text(p, "a middle one") * 6000)[:9_000_000] + "\n" + log_text(p, "the last one")
    (where / "xmen2.log").write_text(body, **enc)
    (where / "xmen2.prev.log").write_text(log_text(p, "the run before"), **enc)
    if case == "readonly":   # older ones left beside the program, from before
        (prog / "xmen2.log").write_text("an old log\n", **enc)
        os.utime(prog / "xmen2.log", (1e9, 1e9))
    (prog / "xmen2.ini").write_text(settings(p), **enc)
    for i, stamp in enumerate(STAMPS):
        d = (user if i == 3 and case != "nowhere" else where) / "crash-reports" / stamp
        d.mkdir(parents=True)
        (d / "report.txt").write_text(report_text(p, stamp), **enc)
        (d / "inputs.input").write_text(inputs_text(p), **enc)
        (d / "notes by me.txt").write_text("mine\n")
    mine = where / "crash-reports" / f"99999999-{USER}"
    mine.mkdir()
    (mine / "report.txt").write_text("mine\n")
    for name in ("game one.md", "gamecontrollerdb.txt", "saves/slot1.sav", "recordings/20251204-101010.input", "screenshots/a.png"):
        f = prog / name
        f.parent.mkdir(exist_ok=True)
        f.write_text("stays out\n")


def set_writable(d: Path, on: bool) -> None:
    if WIN:
        what = ["/remove:d", "*S-1-1-0"] if on else ["/deny", "*S-1-1-0:(OI)(CI)(WD,AD,WEA,WA)"]
        subprocess.run(["icacls", str(d), *what], check=True, capture_output=True)
    else:
        d.chmod(0o755 if on else 0o555)
    probe = d / "probe.tmp"
    try:
        probe.write_text("x")
        probe.unlink()
        ok = True
    except OSError:
        ok = False
    if ok != on:
        raise SystemExit(f"{d}: could not make it {'writable' if on else 'read-only'}: nothing measured")


def run(case: str, exe: Path, out: Path, gate: common.MemGate) -> dict:
    d = out / case
    prog, home = d / SHELF / "the game", d / "homes" / USER
    base = home / "appdata"
    user = base / "xmen2-pc"
    prog.mkdir(parents=True)
    base.mkdir(parents=True)
    for f in exe.parent.iterdir():
        if f.name == exe.name or f.suffix.lower() in (".dll", ".so"):
            shutil.copy2(f, prog / f.name)
    p = paths(str(home), str(prog))
    plant(case, prog, user, p)
    (d / "script.txt").write_text(f"tab play\nshow 1\nshow 1\nshot {d / 'opens.bmp'}\nreport\nshow 1\nshow 1\nshow 1\n"
                                  f"shot {d / 'page.bmp'}\npress quit\n", encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if not k.startswith(("XMEN2_", "RNET_"))}
    env |= {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_LAUNCHER_TEST": str(d / "script.txt"),
            "XMEN2_NO_MESSAGEBOX": "1", "LOCALAPPDATA": str(base), "XDG_STATE_HOME": str(base), "USERPROFILE": str(home), "HOME": str(home),
            "USERNAME": USER, "USER": USER, "LOGNAME": USER, "COMPUTERNAME": COMPUTER, "HOSTNAME": COMPUTER}
    if case == "control":
        env["XMEN2_REPORT_NOREDACT"] = "1"
    if case == "nowhere":
        env["LOCALAPPDATA"] = env["XDG_STATE_HOME"] = str(prog)
        env["XMEN2_REPORT_NOBROWSER"] = "1"   # and its page without a browser: the words still stand
    flags = (subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS) if WIN else 0
    ro = case in ("readonly", "nowhere")
    if ro:
        set_writable(prog, False)
    try:
        with gate, open(d / "stderr.txt", "w") as err:
            r = subprocess.run([str(prog / exe.name)], cwd=prog, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL if case == "own-log" else err, timeout=120, creationflags=flags)
    finally:
        if ro:
            set_writable(prog, True)
    said = r.stdout.decode("utf-8", "replace")
    got = dict(re.findall(r"^\[launcher\] report (folder|zip|page) (.*?)\r?$", said, re.M))
    for f in [prog / exe.name, *prog.glob("*.dll"), *prog.glob("*.so")]:
        f.unlink(missing_ok=True)
    return {"exit": r.returncode, "said": said, "got": got, "prog": prog, "user": user, "p": p, "dir": d,
            "zips": sorted(d.rglob("*.zip"))}


def system_name() -> str:
    if WIN:
        return f"Windows {platform.version()}"
    pretty = re.search(r'^PRETTY_NAME="?([^"\n]*)', Path("/etc/os-release").read_text(), re.M)
    u = os.uname()
    return f"{pretty[1]}, {u.sysname} {u.release} {u.machine}"


def judge_page(url: str) -> list[str]:
    want = (f"**Game version:** v{VERSION}\n**System:** {system_name()}\n\n**What happened?**\n\n\n**Where in the game?** "
            "(stage, how many players, online or not)\n\n\n**The zip:** drag it here from the folder that opened\n")
    base, _, query = url.partition("?")
    q = urllib.parse.parse_qs(query, strict_parsing=True) if query else {}
    if base != PAGE or q != {"body": [want]}:
        return [f"the address is not the page, version, system and questions alone: {url[:300]}"]
    return []


def plants(r: dict) -> dict[str, str]:
    """what must be gone: its name here, a pattern"""
    names = {"user": USER, "computer": COMPUTER, "RA user": RA_USER, "RA token": RA_TOKEN, "join code": CODE[4:], "host": HOST,
             "shelf": "Quill", "ROM folder": "Marrowby", "preset folder": "Tamsin", "relative folder": "hidden-shelf",
             "swap folder": "swap", **{f"address {a}": a for a in ADDRESSES}}
    found = {k: re.escape(v) for k, v in names.items()}
    found |= {"a drive": r"\b[A-Za-z]:[\\/]", "a Unix folder": r"(?<![\w<>/.:])/(home|mnt|tmp|Users)/", "a share": r"\\\\\w",
              "the real user": rf"\b{re.escape(getpass.getuser())}\b", "the real computer": rf"\b{re.escape(platform.node())}\b"}
    return found


def judge_zip(case: str, r: dict) -> tuple[list[str], str]:
    zips, bad = r["zips"], []
    place = r["user"] if case == "readonly" else r["prog"]
    if len(zips) != 1 or zips[0].parent != place or not re.fullmatch(r"xmen2-report-\d{8}-\d{6}\.zip", zips[0].name):
        return [f"not one zip in {place}: {zips}"], ""
    if r["got"].get("zip") != str(zips[0]) or r["got"].get("folder") != str(place):
        bad.append(f"what it says it opens isn't the zip's place: {r['got']}")
    data = zips[0].read_bytes()
    z = zipfile.ZipFile(io.BytesIO(data))
    if z.testzip():
        bad.append("a file in the zip is damaged")
    texts = {n: z.read(n).decode("utf-8", "replace") for n in z.namelist()}
    want = ["README.txt"]
    if case != "empty":
        want += ["xmen2.log", "xmen2.prev.log"]
        want += [f"crash-reports/{s}/{n}" for s in sorted(STAMPS)[::-1][:3] for n in ("report.txt", "inputs.input")] + ["xmen2.ini"]
    if sorted(z.namelist()) != sorted(want):
        bad.append(f"files {sorted(set(z.namelist()) ^ set(want))} should not differ")
        return bad, ""
    if case == "empty":
        if "no log, crash report or settings were found" not in texts["README.txt"]:
            bad.append("README.txt doesn't say nothing was found")
        return bad, f"README.txt alone, {len(data)} bytes"
    left = {k: [n for n, t in texts.items() if re.search(v, t, re.I)] for k, v in plants(r).items()}
    left = {k: v for k, v in left.items() if v}
    bad += [f"{k} still in {', '.join(v)}" for k, v in left.items()]
    if case == "control":
        return bad, ""
    # what a report needs is still there
    log, ini = texts["xmen2.prev.log"], texts["xmen2.ini"]
    kept = ["32.0.15.6094", "12:34:56", "127.0.0.1:7002", "speed 99.9%; ms p50/p99/max: logic 1.0/2.0/3.0; 4:3 or 16:9 / 16:10",
            "https://github.com/crabsmack/xmen2-pc/issues", "game one.md", "/crt.slangp", "No such file or directory",
            "--options widescreen=16:9", ",widescreen=16:9", '"frames": 1200', "the run before is whole",
            "peer <address 1>:7000, local <address 2>:7001, again <address 1>:7000"]
    if case != "own-log":
        kept += ["home is <folder> (as set)"]
    bad += [f"the log lost {k!r}" for k in kept if k.replace("the run before", "this run" if case == "own-log" else "the run before") not in log]
    now = texts["xmen2.log"]
    if case == "own-log" and not (now.startswith("[diag] log file xmen2.log (the run before's") and "[launcher] display" in now):
        bad.append("this run's log is not the launcher's own")
    if case not in ("own-log", "long") and "this run is whole" not in now:
        bad.append("this run's log is not the newest one")
    if case == "long" and not ("this run is whole" in now and "the last one is whole" in now and "bytes left out here" in now and len(data) < 24 << 20):
        bad.append(f"the long log: {len(now)} bytes, its start or end missing")
    for k in ("lives = inf", "path = <folder>/game one.md", "shader_preset = <folder>/crt.slangp", "port = 7123", "mode = join", "players = 3",
              "seat = 2", "connection = code", "router = 1", "enabled = 1", "a = Z"):
        if k not in ini:
            bad.append(f"xmen2.ini lost {k!r}")
    for n, t in texts.items():
        if n.endswith("inputs.input") and PADS not in t:
            bad.append(f"{n}: the replay's lines changed")
        if n.endswith("report.txt") and (n.split("/")[1] not in t or ",widescreen=16:9 (at the stop)" not in t):
            bad.append(f"{n}: not that report, or its options are gone")
    if VERSION not in texts["README.txt"]:
        bad.append("README.txt has no version")
    places = re.search(r"\((\d+) places\)", texts["README.txt"])
    return bad, f"{len(want)} files, {len(plants(r))} kinds of plant gone ({places[1] if places else '?'} places), {len(data):,} bytes"


def judge(case: str, r: dict) -> tuple[list[str], str]:
    bad = [f"exit {r['exit']}"] if r["exit"] else []
    bad += judge_page(r["got"].get("page", ""))
    if case == "nowhere":
        bad += [f"a zip where none can be: {r['zips'] or r['got']}"] if r["zips"] or "zip" in r["got"] else []
        return bad, "no zip, the page still offered"
    if case == "control":
        found, _ = judge_zip(case, r)
        planted = {k for k in plants(r) if not k.startswith("the real ") and (WIN or k not in ("a drive", "a share")) and (not WIN or k != "a Unix folder")}
        missed = [k for k in sorted(planted) if not any(f.startswith(f"{k} still in") for f in found)]
        return bad + ([f"the judge did not see {missed} (it said {found})"] if missed else []), f"the judge finds all {len(planted)} kinds of plant"
    more, good = judge_zip(case, r)
    return bad + more, good


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cases", nargs="*", help=f"default: all ({', '.join(CASES)})")
    ap.add_argument("--exe", type=Path)
    ap.add_argument("--out", type=Path, help="default: build/problemreport-check")
    a = ap.parse_args()
    if unknown := set(a.cases) - set(CASES):
        ap.error(f"no case {', '.join(unknown)}")
    exe = (a.exe or common.BUILD / "Release" / ("XMen2Native.exe" if WIN else "XMen2Native")).resolve()
    if not exe.is_file():
        raise SystemExit(f"no {exe}: uv run tools/xmen2check.py native-build --json")
    out = (a.out or common.BUILD / "problemreport-check").resolve()
    if out.exists():
        shutil.rmtree(out)
    cases, t0, fails, gate = a.cases or list(CASES), time.monotonic(), 0, common.MemGate()
    with ThreadPoolExecutor(4) as ex:
        runs = {c: ex.submit(run, c, exe, out, gate) for c in cases}
        for c in cases:
            bad, good = judge(c, runs[c].result())
            fails += bool(bad)
            print(f"{'FAIL' if bad else 'ok  '} {c}: {'; '.join(bad) or good}", flush=True)
    print(f"problemreport_check: {'FAIL' if fails else 'PASS'} ({len(cases) - fails}/{len(cases)}), {time.monotonic() - t0:.0f} s; {out}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
