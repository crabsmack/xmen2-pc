"""What a stop leaves: crash-reports/<time>/ with the reason and the session's inputs, which replay to the same stop
(platform/native/crash_report.cpp; docs/NOTES.md "Crash reports").

    uv run tools/crashcheck.py OUT [--exe EXE] [--only CASE,...]
    uv run tools/crashcheck.py OUT --wsl [...]      the same in WSL, on `native-build --wsl`'s program (or --exe, a WSL path)

Headless and silent. Each planted stop's folder is replayed by its own command (tools/capture.py replay_report):
the same reason at the same frame, and every sync row and canonical digest of the timeline the game was on equal.
  exception    a host exception in the TAS (XMEN2_CRASH_FRAME), in the runner's loop
  game         ... in the game's own code, on the fiber's stack (XMEN2_CRASH_GAME_FRAME): its frames in the log and in
               the report, no folder in either
  fatal        one of the port's own fatal errors (XMEN2_STOP_FRAME)
  jumps        after a quick load and two rewinds, with other inputs played after each (XMEN2_SCRIPT_BY_STEP)
  f10          the wide game: an F10 a load undid is not in the inputs, one pressed right after the load is
  online       one of two seats over a bad link stops: its inputs, guesses included, reach the stop offline
  control-pads     exception's inputs with one frame's pads changed: must differ
  control-jumps    jumps' inputs as a log that ignores the load and the rewinds would have them: must differ
  release      a played run of a release build: the folder beside the program, no recording, nothing personal in it
  fallback     ... whose folder can't be written: in the user's app-data folder
  normal       a played run that is quit and a headless one that ends: nothing written
  off          XMEN2_CRASH_REPORTS=0, and a headless run that stops: nothing written
"""
from __future__ import annotations

import argparse
import getpass
import os
import platform
import re
import shutil
import socket
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capture  # noqa: E402
import common  # noqa: E402
import harness  # noqa: E402
from recordcheck import frames_of, script_of, with_flip  # noqa: E402

JUMPS = "2000:save,3000:load,4500:rewind90,5200:rewind200"
CASES = ("exception", "game", "fatal", "jumps", "f10", "online", "release", "fallback", "normal", "off")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--exe", default="")
    ap.add_argument("--only", default=",".join(CASES))
    ap.add_argument("--wsl", action="store_true", help="run the check in this machine's WSL")
    a = ap.parse_args()
    if a.wsl:
        return in_wsl(a)
    src = Path(a.exe).resolve() if a.exe else capture.native_exe()
    out = Path(a.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    (out / "appdata").mkdir(parents=True)
    rom = str(common.ensure_rom())
    pads = frames_of((harness.refs_dir() / "tas.input").read_text())[:9000]
    two = frames_of((harness.refs_dir() / "scenario-options-menu.input").read_text())[:9000]
    fails: list[str] = []

    def report(name: str, ok: bool, why: str) -> None:
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {why}", flush=True)
        if not ok:
            fails.append(name)

    def program(name: str, *marks: str) -> Path:
        d = out / name / "program"
        d.mkdir(parents=True)
        for f in [src, *src.parent.glob("*.dll"), *src.parent.glob("librashader.so")]:
            shutil.copy2(f, d / f.name)
        for m in marks:
            (d / m).write_text("v0 test\n")
        return d / src.name

    def run(exe: Path, *args: str, env: dict | None = None) -> subprocess.CompletedProcess:
        e = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_NO_MESSAGEBOX": "1",
             "LOCALAPPDATA": str(out / "appdata"), "XDG_STATE_HOME": str(out / "appdata")}
        for k in ("XMEN2_RECORD", "XMEN2_LOG", "XMEN2_CRASH_REPORTS", "XMEN2_CRASH_FRAME", "XMEN2_CRASH_GAME_FRAME",
                  "XMEN2_STOP_FRAME"):
            e.pop(k, None)
        return subprocess.run([str(exe), *args], env={**e, **(env or {})}, cwd=exe.parent, capture_output=True, text=True,
                              errors="replace", timeout=900)

    def folders(d: Path) -> list[Path]:
        return sorted(p for p in d.iterdir() if p.is_dir()) if d.is_dir() else []

    def last_rows(path: Path) -> dict[str, str]:
        """Each sync point's last row up to the last one written: the timeline the game was on."""
        lines = [l for l in path.read_text().splitlines() if l[:1].isdigit()]
        rows = {l.split(",")[0]: l for l in lines}
        end = int(lines[-1].split(",")[0]) if lines else 0
        return {k: v for k, v in rows.items() if int(k) <= end}

    def stopped(name: str, script: str, stop: dict, *args: str, env: dict | None = None) -> tuple[Path | None, bool, str]:
        """Plays script to a planted stop, replays the folder it leaves: (folder, ok, what happened)"""
        d = out / name
        exe = program(name)
        (d / "script.input").write_text(script, newline="\n")
        r = run(exe, rom, "--benchmark", "9000", "--input-script", str(d / "script.input"), "--session", "7", "--digest",
                str(d / "digest.csv"), *args,
                env={"XMEN2_CRASH_REPORTS": str(d / "reports"), "XMEN2_SYNC_CSV": str(d / "sync.csv"), **stop, **(env or {})})
        (d / "log.txt").write_text(r.stderr)
        got = folders(d / "reports")
        if r.returncode == 0 or len(got) != 1:
            return None, False, f"exit {r.returncode}, {len(got)} reports: {r.stderr[-400:]}"
        (d / "replay").mkdir()
        res = capture.replay_report(got[0], exe, d / "replay", {**stop, "XMEN2_SYNC_CSV": str(d / "replay" / "sync.csv")})
        ok, why = res["same"], res["why"]
        for f in ("sync.csv", "digest.csv"):
            x, y = last_rows(d / f), last_rows(d / "replay" / f)
            bad = [k for k in x.keys() | y.keys() if x.get(k) != y.get(k)]
            ok = ok and not bad and len(x) > 1000
            why += f"; {f} {len(x)} sync points, {len(bad)} differ"
        return got[0], ok, why

    def differs(name: str, folder: Path, text: str, stop: dict) -> None:
        """A control: folder's report with other inputs must not replay as the same game."""
        d = out / name
        shutil.copytree(folder, d / folder.name)
        (d / folder.name / "inputs.input").write_text(text, newline="\n")
        res = capture.replay_report(d / folder.name, src, d, stop)
        report(name, not res["same"] and "DIFFERS" in res["why"], res["why"])

    def exception() -> None:
        stop = {"XMEN2_CRASH_FRAME": "5000"}
        folder, ok, why = stopped("exception", script_of(pads), stop)
        if folder:
            text = (folder / "report.txt").read_text()
            ok = ok and ("exception C0000005" if os.name == "nt" else "signal 11") in text and "[crash]  #" in text
        report("exception", ok, why)
        if folder:
            differs("control-pads", folder, with_rows((folder / "inputs.input").read_text(), lambda t: with_flip(t, 2000)), stop)

    def game() -> None:
        folder, ok, why = stopped("game", script_of(pads), {"XMEN2_CRASH_GAME_FRAME": "5000"})
        if folder:
            here = re.escape(src.name) + r"\+0x"
            first = (r"exception C0000005 at " if os.name == "nt" else r"signal 11 \([^)]*\) at ") + here
            for what, text in (("log", (out / "game" / "log.txt").read_text()), ("report", (folder / "report.txt").read_text())):
                lines = [l for l in text.splitlines() if l.startswith("[crash]")]
                stack = [l for l in lines if re.match(r"\[crash\]  #\d+ " + here, l)]
                paths = [l for l in lines if "crash-reports/" not in l and re.search(r"[\\/]", l)]
                ok = ok and any(re.match(r"\[crash\] " + first, l) for l in lines) and len(stack) >= 3 and not paths
                why += f"; {what}: {len(stack)} frames of the program's, folders: {paths[:1] or 'none'}"
        report("game", ok, why)

    def fatal() -> None:
        report("fatal", *stopped("fatal", script_of(pads), {"XMEN2_STOP_FRAME": "5000"})[1:])

    def jumps() -> None:
        stop = {"XMEN2_CRASH_FRAME": "5000"}
        folder, ok, why = stopped("jumps", script_of(pads), stop, env={"XMEN2_HOTKEYS": JUMPS, "XMEN2_SCRIPT_BY_STEP": "1"})
        if not folder:
            report("jumps", ok, why)
            return
        kept, n = frames_of((folder / "inputs.input").read_text()), capture.read_report(folder)["frame"]
        plain = [" ".join(f"{int(x, 16):X}" for x in (p.split() + ["0"] * 4)[:4]) for p in pads[:n]]
        other = sum(x != y for x, y in zip(kept, plain))
        report("jumps", ok and len(kept) == n and other > 100, why + f"; {other} frames' pads not the script's own")
        differs("control-jumps", folder, with_rows((folder / "inputs.input").read_text(), lambda t: heads(t) + script_of(plain)), stop)

    def f10() -> None:
        # pressed at step 2500 (frame 2500, which the load at 3000 undoes) and at 3001, the first frame after it
        folder, ok, why = stopped("f10", script_of(two, (2500, 3001)), {"XMEN2_CRASH_FRAME": "5000"}, "--options",
                                  "widescreen=16:9-gameplay", env={"XMEN2_HOTKEYS": "2000:save,3000:load", "XMEN2_SCRIPT_BY_STEP": "1"})
        at = []
        if folder:
            n = 0
            for l in (folder / "inputs.input").read_text().splitlines():
                if l.startswith("WAIT"):
                    n += int(l.split()[1])
                elif l == "F10":
                    at.append(n + 1)
        report("f10", ok and at == [2001], f"{why}; F10 before frames {at}")

    def online() -> None:
        d = out / "online"
        exes = [program(f"online/{i}") for i in (0, 1)]
        script = d / "script.input"
        # the other seat plays the same buttons 100 frames later, so each seat guesses wrong at every change
        first = [p.split()[0] for p in pads]
        script.write_text(script_of([f"{x} {y}" for x, y in zip(first, ["0"] * 100 + first)]), newline="\n")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a1, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a2:
            a1.bind(("127.0.0.1", 0))
            a2.bind(("127.0.0.1", 0))
            ports = [s.getsockname()[1] for s in (a1, a2)]

        def seat(i: int) -> subprocess.CompletedProcess:
            stop = {"XMEN2_CRASH_FRAME": "2500"} if i == 0 else {}
            return run(exes[i], rom, "--netplay", "lan", "--seat", str(i), "--seats", "2", "--bind", f"127.0.0.1:{ports[i]}",
                       *(["--peer", f"127.0.0.1:{ports[0]}"] if i else ["--session", "1"]), "--benchmark", "3300",
                       "--input-script", str(script),
                       env={"RNET_SIM_LATENCY_MS": "120", "RNET_SIM_JITTER_MS": "40", "RNET_SIM_LOSS_PCT": "10",
                            "RNET_SIM_SEED": str(7 + i), "XMEN2_CRASH_REPORTS": str(d / f"reports{i}"), **stop})
        with ThreadPoolExecutor(2) as ex:
            rs = list(ex.map(seat, (0, 1)))
        got, other = folders(d / "reports0"), folders(d / "reports1")
        if len(got) != 1 or other:
            report("online", False, f"exits {[r.returncode for r in rs]}, {len(got)} and {len(other)} reports: {rs[0].stderr[-500:]}")
            return
        (d / "replay").mkdir()
        res = capture.replay_report(got[0], src, d / "replay", {"XMEN2_CRASH_FRAME": "2500"})
        take = (got[0] / "inputs.input").read_text()
        second = sum(p.split()[1] != "0" for p in frames_of(take))
        rows = len(capture.read_rows(got[0] / "inputs.input"))
        report("online", res["same"] and rows >= 30 and second > 50,
               f"{res['why']}; the other seat's pads held in {second} frames; the other seat left with {rs[1].returncode}, no report")

    def personal(folder: Path) -> list[str]:
        """What of this machine's names a report has in it."""
        text = "".join(p.read_text(encoding="utf-8", errors="replace") for p in folder.iterdir()).lower()
        names = {getpass.getuser(), platform.node(), str(Path.home()), str(out), str(common.ROOT), Path(rom).parent.as_posix()}
        return [n for n in names if n and (n.lower() in text or n.replace("\\", "/").lower() in text)] + \
            re.findall(r"\b[a-z]:[\\/]|/home/|\\\\users", text)

    def release() -> None:
        exe = program("release", "build.txt")
        r = run(exe, rom, "--no-launcher", "--options", f"shader_preset={out / 'a preset.slangp'}", "--quit-after", "400",
                env={"XMEN2_CRASH_FRAME": "300"})
        got = folders(exe.parent / "crash-reports")
        if r.returncode == 0 or len(got) != 1:
            report("release", False, f"exit {r.returncode}, {len(got)} reports: {r.stderr[-400:]}")
            return
        rep, bad = capture.read_report(got[0]), personal(got[0])
        (out / "release" / "replay").mkdir()
        res = capture.replay_report(got[0], src, out / "release" / "replay", {"XMEN2_CRASH_FRAME": "300"})
        ok = res["same"] and not bad and rep["build"] == "v0 test" and not (exe.parent / "recordings").exists()
        report("release", ok, f"{res['why']}; build {rep['build']}; personal: {bad or 'nothing'}; no recordings folder")

    def fallback() -> None:
        exe = program("fallback", "build.txt")
        (exe.parent / "crash-reports").write_text("a file where the folder would go\n")
        r = run(exe, rom, "--no-launcher", "--quit-after", "120", env={"XMEN2_STOP_FRAME": "60"})
        got = folders(out / "appdata" / "xmen2-pc" / "crash-reports")
        report("fallback", len(got) == 1 and (got[0] / "inputs.input").is_file() and "app-data folder" in r.stderr,
               f"exit {r.returncode}, {len(got)} reports in the app-data folder")

    def normal() -> None:
        exe = program("normal", "build.txt")
        before = sorted(p.name for p in exe.parent.iterdir())
        r = run(exe, rom, "--no-launcher", "--quit-after", "300")
        same = sorted(p.name for p in exe.parent.iterdir()) == before
        s = out / "normal" / "script.input"
        s.write_text(script_of(pads[:2000]), newline="\n")
        q = run(exe, rom, "--benchmark", "2000", "--input-script", str(s), "--session", "7",
                env={"XMEN2_CRASH_REPORTS": str(out / "normal" / "reports")})
        report("normal", r.returncode == q.returncode == 0 and same and not (out / "normal" / "reports").exists(),
               f"exits {r.returncode}, {q.returncode}; the program's folder as it was: {same}; no reports folder")

    def off() -> None:
        exe = program("off", "build.txt")
        before = sorted(p.name for p in exe.parent.iterdir())
        r = run(exe, rom, "--no-launcher", "--quit-after", "120", env={"XMEN2_CRASH_REPORTS": "0", "XMEN2_STOP_FRAME": "60"})
        q = run(exe, rom, "--benchmark", "120", env={"XMEN2_STOP_FRAME": "60"})
        same = sorted(p.name for p in exe.parent.iterdir()) == before
        report("off", r.returncode == q.returncode == 5 and same, f"exits {r.returncode}, {q.returncode}; the program's folder as it was: {same}")

    todo = [c for c in CASES if c in a.only.split(",")]
    fns = dict(exception=exception, game=game, fatal=fatal, jumps=jumps, f10=f10, online=online, release=release,
               fallback=fallback, normal=normal, off=off)

    def guarded(c: str) -> None:
        try:
            fns[c]()
        except Exception as e:  # noqa: BLE001 - a case that breaks is a failed case, not a lost run
            report(c, False, f"{type(e).__name__}: {e}")
    with ThreadPoolExecutor(4) as ex:   # each case plays one or two runners at a time
        list(ex.map(guarded, todo))
    print("all pass" if not fails else f"failed: {', '.join(fails)}")
    return 1 if fails else 0


def in_wsl(a) -> int:
    """This check in WSL; OUT is a WSL path (a folder of its own there: /mnt is slow)."""
    import xmen2check
    here, exe = xmen2check.wsl_path(common.ROOT), a.exe or xmen2check.linux_native_dir() + "/XMen2Native"
    r = subprocess.run(xmen2check.wsl_argv(
        f"cd '{here}' && XMEN2_REFS='{xmen2check.wsl_path(harness.refs_dir())}' python3 tools/crashcheck.py '{a.out}' "
        f"--exe {exe} --only {a.only}"))
    return r.returncode


def heads(text: str) -> str:
    return "\n".join(l for l in text.splitlines() if l.startswith("#") and not l.startswith("# row")) + "\n"


def with_rows(text: str, change) -> str:
    """change(text) with text's `# row` lines (what the replay is compared with) kept once, at its end."""
    rows = [l for l in text.splitlines() if l.startswith("# row")]
    body = [l for l in change(text).splitlines() if not l.startswith("# row")]
    return "\n".join(body + rows) + "\n"


if __name__ == "__main__":
    raise SystemExit(main())
