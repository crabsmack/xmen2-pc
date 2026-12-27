"""Names the frames of a player's crash report.

A packaged XMen2.exe has no linker map beside it, so its `[crash]` lines read `XMen2.exe+0x26403a`.
The runners are reproducible (CMakeLists XMEN2_REPRODUCIBLE): build the commit the log's `[diag] build`
line names and its map names the frames, as crash_win.cpp would have with the map beside it.

    uv run tools/crashsym.py PLAYER.log [--map build/Release/XMen2Native.map]
"""
from __future__ import annotations

import argparse
import bisect
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FRAME = re.compile(r"\b(XMen2(?:Native)?\.exe)\+0x([0-9a-fA-F]+)")


def read_map(path: Path) -> tuple[list[int], list[str]]:
    """(rvas, names), sorted: the MSVC map's public symbols, as crash_win.cpp read_map reads them."""
    preferred = 0x140000000
    syms: list[tuple[int, str]] = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"\s*Preferred load address is ([0-9a-fA-F]+)", line)
        if m:
            preferred = int(m.group(1), 16)
            continue
        m = re.match(r"\s*[0-9a-fA-F]+:[0-9a-fA-F]+\s+(\S+)\s+([0-9a-fA-F]+)", line)
        if m and int(m.group(2), 16) > preferred:
            syms.append((int(m.group(2), 16) - preferred, m.group(1)))
    syms.sort()
    return [s[0] for s in syms], [s[1] for s in syms]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log", type=Path)
    ap.add_argument("--map", type=Path, default=ROOT / "build" / "Release" / "XMen2Native.map")
    a = ap.parse_args()
    if not a.map.is_file():
        sys.exit(f"no map at {a.map}: build the commit the log names (`[diag] build ...`) first")
    rvas, names = read_map(a.map)
    text = a.log.read_text(encoding="utf-8", errors="replace").splitlines()
    for line in text:
        if line.startswith("[diag] build"):
            print(line)
    shown = 0
    for line in text:
        if not line.startswith("[crash]"):
            continue
        shown += 1

        def name(m: re.Match) -> str:
            rva = int(m.group(2), 16)
            i = bisect.bisect_right(rvas, rva) - 1
            return m.group(0) + (f" ({names[i]}+0x{rva - rvas[i]:x})" if i >= 0 else "")

        print(FRAME.sub(name, line) if "(" not in line.split("+0x", 1)[-1][:20] else line)
    if not shown:
        print("no [crash] lines in the log")
    # Linux: offsets into the program, named by addr2line from the same commit's build ("xmen2(+0x1234)" up to v1.11.0)
    linux = re.findall(r"\b(?:xmen2|XMen2Native)\(?\+0x([0-9a-f]+)\b", "\n".join(text))
    if linux:
        print("Linux frames: in WSL, on a build of the log's commit (native-build --wsl):\n"
              f"  addr2line -f -C -e XMen2Native {' '.join('0x' + o for o in linux)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
