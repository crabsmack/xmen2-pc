"""The screenshot key, F12 (platform/native/screenshot.cpp; docs/NOTES.md "Screenshots").

    uv run tools/screenshotcheck.py OUT [--exe EXE] [--view 20:9]

Played runs without a window or sound (SDL's dummy video and audio), side by side at the game's speed, about 40 s. The
key goes through the window's event queue (XMEN2_KEY_TEST). A picture passes when its pixels, read back from the PNG,
have the hash --hash-frames writes for the frame the log says it is of:
  press     four presses in the wide view (--view, 16:9), one while the message of the one before shows and two in one second
  none      the same run without a press: no folder, and its sync, digest and picture rows are press's
  high-fps  at 120 pictures a second: the game's own frame, never one in between
  rewind    pressed while a rewind is held at its oldest frame
  fallback  screenshots can't be a folder beside the program: the app-data folder has it, and the message says so
  quit      pressed in the run's last frame: quitting waits for the file
  online    two seats over a bad link, one presses: it has its picture, and both seats' digests agree
Controls: a pixel changed in a picture must not match, and a program without the key must fail (--exe an older build).
Exit 1 on any failure."""
from __future__ import annotations

import argparse
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402
import xmen2check  # noqa: E402

FRAMES = 1700   # the stage begins at 1433
SCENE = ["--session", "1", "--scene", "1", "--input-script", str(common.GAME / "mp_inputs" / "scene1.input")]
VIEWS = {"16:10": 352, "16:9": 400, "19.5:9": 480, "20:9": 496}   # each one's width


def png(path: Path) -> tuple[int, int, bytes]:
    """width, height and the RGB rows of an 8-bit RGB PNG"""
    b = path.read_bytes()
    if b[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    at, data, w, h = 8, b"", 0, 0
    while at < len(b):
        n, kind = struct.unpack(">I4s", b[at:at + 8])
        body = b[at + 8:at + 8 + n]
        if zlib.crc32(kind + body) != struct.unpack(">I", b[at + 8 + n:at + 12 + n])[0]:
            raise ValueError(f"{kind}: bad checksum")
        if kind == b"IHDR":
            w, h, depth, color = struct.unpack(">IIBB", body[:10])
            if (depth, color) != (8, 2):
                raise ValueError(f"depth {depth}, color type {color}")
        elif kind == b"IDAT":
            data += body
        at += 12 + n
    raw, size, out, prev = zlib.decompress(data), w * 3, bytearray(), bytearray(w * 3)
    for y in range(h):
        how, row = raw[y * (size + 1)], bytearray(raw[y * (size + 1) + 1:(y + 1) * (size + 1)])
        for i in range(size):
            a, up, c = (row[i - 3], prev[i], prev[i - 3]) if i >= 3 else (0, prev[i], 0)
            if how == 4:
                p = a + up - c
                add = min((abs(p - a), 0, a), (abs(p - up), 1, up), (abs(p - c), 2, c))[2]
            else:
                add = (0, a, up, (a + up) // 2)[how]
            row[i] = (row[i] + add) & 255
        out += row
        prev = row
    return w, h, bytes(out)


def fb_hash(rgb: bytes) -> int:
    """main.cpp's fb_hash: FNV-1a 64 of the ARGB words' bytes"""
    x = 0xCBF29CE484222325
    for i in range(0, len(rgb), 3):
        for v in (rgb[i + 2], rgb[i + 1], rgb[i], 255):
            x = ((x ^ v) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return x


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--exe", default="")
    ap.add_argument("--view", default="16:9", choices=list(VIEWS), help="the wide view's shape")
    a = ap.parse_args()
    wide = f"players=4,widescreen={a.view},high_fps=0"
    src = Path(a.exe).resolve() if a.exe else xmen2check.exe_path(xmen2check.NATIVE_EXE)
    out = Path(a.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    rom = str(common.ensure_rom())
    fails: list[str] = []

    def report(name: str, bad: list[str], good: str) -> None:
        print(f"{'FAIL' if bad else 'PASS'}  {name}: {'; '.join(bad) or good}", flush=True)
        if bad:
            fails.append(name)

    def run(name: str, *args: str, env: dict | None = None, blocked: bool = False) -> subprocess.CompletedProcess:
        """a played run in a folder of its own"""
        d = out / name
        d.mkdir()
        for f in [src, *src.parent.glob("*.dll"), *src.parent.glob("librashader.so")]:
            shutil.copy2(f, d / f.name)
        if blocked:
            (d / "screenshots").write_text("a file, not a folder\n")
        e = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_NO_MESSAGEBOX": "1", "XMEN2_RECORD": "0",
             "LOCALAPPDATA": str(d / "appdata"), "XDG_STATE_HOME": str(d / "appdata"), "XMEN2_SYNC_CSV": str(d / "sync.csv"),
             "XMEN2_DUMP_DIR": str(d)}
        e.pop("XMEN2_LOG", None)
        (d / "appdata").mkdir()
        r = subprocess.run([str(d / src.name), rom, "--no-launcher", "--hash-frames", "1", "--hash-out", str(d / "fbhash.log"),
                            "--digest", str(d / "digest.csv"), *args], env={**e, **(env or {})}, cwd=d, capture_output=True,
                           text=True, errors="replace", timeout=300)
        (d / "runner.log").write_text(r.stderr, encoding="utf-8")
        return r

    def pictures(name: str, r: subprocess.CompletedProcess, want: int, size: tuple[int, int], where: str = "") -> tuple[list[str], str]:
        """what is wrong with a run's pictures, and what they are"""
        d = out / name
        folder = d / where / "screenshots"
        files = sorted(folder.glob("*")) if folder.is_dir() else []
        said = re.findall(r"F12: frame (\d+), \d+x\d+, screenshots/(\S+\.png)", r.stderr)
        bad = [f"exit {r.returncode}: {r.stderr[-300:]}"] if r.returncode else []
        if len(files) != want or sorted(n for _, n in said) != [f.name for f in files]:
            bad.append(f"{len(files)} files and {len(said)} log lines, want {want}")
        hashes: dict[int, set[str]] = {}
        for f, h in re.findall(r"frame=(\d+) .*hash=0x(\w+)", (d / "fbhash.log").read_text() if (d / "fbhash.log").is_file() else ""):
            hashes.setdefault(int(f), set()).add(h)
        alone = 0
        for frame, file in said:
            k = int(frame)
            try:
                w, h, rgb = png(folder / file)
            except (OSError, ValueError, zlib.error) as e:
                bad.append(f"{file}: {e}")
                continue
            got = f"{fb_hash(rgb):016X}"
            if (w, h) != size or hashes.get(k) != {got}:
                bad.append(f"{file}: {w}x{h} {got}, frame {k} is {size[0]}x{size[1]} {hashes.get(k)}")
            if len(set(rgb[i:i + 3] for i in range(0, len(rgb), 3))) < 8:
                bad.append(f"{file}: a picture of fewer than 8 colours shows nothing")
            alone += got not in hashes.get(k - 1, set()) | hashes.get(k + 1, set())
            if f"{fb_hash(bytes([rgb[0] ^ 1]) + rgb[1:]):016X}" in hashes.get(k, set()):
                bad.append("control: a changed pixel has the same hash")
        if want and not bad and not alone:
            bad.append("every picture is also the frame before's or after's: nothing shows it is of the right frame")
        return bad, (f"{len(files)} of {want} pictures, each its frame's ({', '.join(f for f, _ in said)}; {alone} unlike both "
                     f"frames beside it), {size[0]}x{size[1]}")

    def text(name: str, file: str) -> str:
        p = out / name / file
        return p.read_text() if p.is_file() else ""

    def online(i: int, ports: list[int]) -> subprocess.CompletedProcess:
        return run(f"online{i}", "--netplay", "lan", "--seat", str(i), "--seats", "2", "--bind", f"127.0.0.1:{ports[i]}",
                   *(["--peer", f"127.0.0.1:{ports[0]}"] if i else ["--session", "1"]), "--quit-after", "1200",
                   "--options", "widescreen=0,high_fps=0", "--record-inputs", str(out / f"online{i}.input"), env={
                       "RNET_SIM_LATENCY_MS": "120", "RNET_SIM_JITTER_MS": "40", "RNET_SIM_LOSS_PCT": "10",
                       "RNET_SIM_SEED": str(7 + i), **({} if i else {"XMEN2_KEY_TEST": "700:F12"})})

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s1, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s2:
        s1.bind(("127.0.0.1", 0))
        s2.bind(("127.0.0.1", 0))
        ports = [s.getsockname()[1] for s in (s1, s2)]
    last = ["--quit-after", str(FRAMES)]
    with ThreadPoolExecutor(8) as pool:
        press = pool.submit(run, "press", *SCENE, *last, "--options", wide,
                            env={"XMEN2_KEY_TEST": "900:F12,1450:F12,1480:F12,1600:F12"})
        none = pool.submit(run, "none", *SCENE, *last, "--options", wide)
        fps = pool.submit(run, "high-fps", *SCENE, *last, "--options", "players=4,widescreen=0,high_fps=120",
                          env={"XMEN2_KEY_TEST": "2401:F12,3101:F12"})
        rewind = pool.submit(run, "rewind", *SCENE, *last, "--options", wide,
                             env={"XMEN2_HOTKEYS": "1600:rewind300", "XMEN2_REWIND_SECONDS": "2", "XMEN2_KEY_TEST": "1800:F12"})
        fallback = pool.submit(run, "fallback", *SCENE, *last, "--options", wide, blocked=True,
                               env={"XMEN2_KEY_TEST": "1500:F12"})
        leave = pool.submit(run, "quit", *SCENE, "--quit-after", "900", "--options", wide, env={"XMEN2_KEY_TEST": "899:F12"})
        seats = [pool.submit(online, i, ports) for i in (0, 1)]

        report("press", *pictures("press", press.result(), 4, (VIEWS[a.view], 224)))
        r = none.result()
        bad = [f"exit {r.returncode}"] if r.returncode else []
        bad += ["a screenshots folder"] if (out / "none" / "screenshots").exists() else []
        rows = {f: (text("press", f).splitlines(), text("none", f).splitlines()) for f in ("sync.csv", "digest.csv", "fbhash.log")}
        bad += [f"{f}: {len(x)} and {len(y)} rows, not the same" for f, (x, y) in rows.items() if x != y or len(x) < FRAMES - 5]
        report("none", bad, "no folder; " + ", ".join(f"{len(x)} {f} rows" for f, (x, _) in rows.items()) + " as with the presses")
        report("high-fps", *pictures("high-fps", fps.result(), 2, (320, 224)))
        r = rewind.result()
        bad, good = pictures("rewind", r, 1, (VIEWS[a.view], 224))
        frame = re.search(r"F12: frame (\d+)", r.stderr)
        if frame and not int(frame.group(1)) < 1600 - 100:
            bad.append(f"frame {frame.group(1)}: not the rewind's oldest")
        report("rewind", bad, good)
        r = fallback.result()
        bad, good = pictures("fallback", r, 1, (VIEWS[a.view], 224), "appdata/xmen2-pc")
        bad += [] if "in the user's app-data folder" in r.stderr else ["the log doesn't say where"]
        report("fallback", bad, good)
        r = leave.result()
        files = sorted((out / "quit" / "screenshots").glob("*"))
        want = re.search(r"frame=900 .*hash=0x(\w+)", text("quit", "fbhash.log"))
        try:
            got = [f"{fb_hash(png(f)[2]):016X}" for f in files]
        except (ValueError, zlib.error) as e:
            got = [str(e)]
        report("quit", [] if r.returncode == 0 and want and got == [want.group(1)] else
               [f"exit {r.returncode}, pictures {got}, want {want and want.group(1)}"], "the last frame's picture, whole")
        r = [s.result() for s in seats]
        bad, good = pictures("online0", r[0], 1, (320, 224))
        bad += [f"seat 1: exit {r[1].returncode}: {r[1].stderr[-300:]}"] if r[1].returncode else []
        bad += ["seat 1 has a picture"] if (out / "online1" / "screenshots").exists() else []
        # a played seat's recording has the game's digest every 60th sync point, of the frames no rollback can change
        x, y = (re.findall(r"^# row .*$", text(".", f"online{i}.input"), re.M) for i in (0, 1))
        n = min(len(x), len(y))
        bad += [f"digests: {len(x)} and {len(y)} rows, not the same"] if n < 12 or x[:n] != y[:n] else []
        report("online", bad, f"{good}; the digests every 60 frames equal on both seats, {n} rows")
    print("7/7 pass" if not fails else f"failed: {', '.join(fails)}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
