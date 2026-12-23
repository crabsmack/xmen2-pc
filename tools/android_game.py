"""What the Android tools ask this repository for (android_build.py, android_replay.py, android_release.py)."""
from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402
import romscan  # noqa: E402
import xmen2check  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def desktop_exe() -> Path:
    """This machine's build of XMen2Native, from the same tree: what the phone is compared with."""
    exe = xmen2check.exe_path(xmen2check.NATIVE_EXE)
    if not exe.is_file():
        sys.exit(f"no {exe}: uv run tools/xmen2check.py native-build first")
    return exe


def bridge() -> Path:
    """Write everything the native build compiles that isn't in git (the bridges, the export table), and return the
    folder CMake gets as XMEN2_BRIDGE_NATIVE."""
    common.ensure_rom()
    out = ROOT / "build" / "android" / "gen"
    snap = xmen2check.snapshot_handc()
    for args in (["bridge.py", "--out", str(out / "bridge"), "--mode", "stepped"],
                 ["bridge.py", "--out", str(out / "bridge_native"), "--mode", "native"],
                 ["export_table.py", "--out", str(out / "native")]):
        r = subprocess.run([sys.executable, str(ROOT / "tools" / args[0]), *args[1:], "--src", str(snap)],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"{args[0]} failed: {(r.stdout + r.stderr).strip()[-400:]}")
    return out


def rom() -> Path:
    """The user's own dump, its hash checked."""
    return common.ensure_rom()


def recorded_input(run: str) -> Path:
    """A recorded run's --input-script file, by its name: the harness's (XMEN2_REFS), else the repository's."""
    disasm = Path(os.environ.get("XMEN2_DISASM") or ROOT.parent / "xmen2disasm")
    refs = Path(os.environ.get("XMEN2_REFS") or disasm / "build" / "phase_traces")
    for f in (refs / f"{run}.input", ROOT / "game" / "mp_inputs" / f"{run}.input"):
        if f.is_file():
            return f
    sys.exit(f"no {run}.input in {refs} or game/mp_inputs")


def releases() -> Path:
    """The folder release files go in, outside git."""
    out = ROOT / "build" / "android" / "releases"
    out.mkdir(parents=True, exist_ok=True)
    return out


def rom_windows(files: list[Path], root: Path, rom: bytes) -> dict[str, list[dict]]:
    """{path under root: [{"file_offset", "rom_offset", "bytes"}]}: each stretch of 256 bytes or more that a file
    shares with the ROM, runs of one value left out."""
    index = romscan.rom_index(rom)
    out = {}
    for f in files:
        if hits := romscan.scan(f.read_bytes(), rom, index):
            out[f.relative_to(root).as_posix()] = hits
    return out
