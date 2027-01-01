"""librashader.so for shader_preset on Linux (NOTES "Shader presets"): librashader publishes Windows
libraries only, so its C API is built here from the source of the release the Windows zip ships
(v0.12.0), pinned by the tag's commit, with the lock file it carries (`--locked`). Run on Linux (P9's
build runs it in WSL through `xmen2check.py native-build`); needs git, cargo (rustup), a C++ compiler.

The result is cached per version, outside every build dir (a build takes minutes):
    $XMEN2_LIBRASHADER_CACHE or ~/.cache/xmen2/librashader-<version>/librashader.so
With --arch arm64 on an x86-64 PC it is cross-compiled (GCC's aarch64-linux-gnu, the Rust target
aarch64-unknown-linux-gnu) into the same directory's name with -arm64 at its end.
native.cmake copies it beside the program. Prints the path (a JSON line with --json); exit 1 when it
can't be built (no cargo, offline), and the game then says the library is missing.

usage: python3 tools/librashader_linux.py [--arch arm64] [--json] [--force]
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

VERSION = "0.12.0"
REPO = "https://github.com/SnowflakePowered/librashader.git"
TAG = f"librashader-v{VERSION}"
COMMIT = "87e8a97b50516d997defeaa168173dcd185d4022"   # the tag's commit (an annotated tag: 5537e838)


ARM64 = "aarch64-unknown-linux-gnu"


def cache_dir(cross: bool = False) -> Path:
    env = os.environ.get("XMEN2_LIBRASHADER_CACHE")
    d = Path(env) if env else Path.home() / ".cache" / "xmen2" / f"librashader-{VERSION}"
    return d.with_name(d.name + "-arm64") if cross else d


def find_cargo() -> str | None:
    c = shutil.which("cargo")
    if c:
        return c
    c = Path.home() / ".cargo" / "bin" / "cargo"
    return str(c) if c.is_file() else None


def run(args: list[str], cwd: Path | None = None, log=None) -> int:
    return subprocess.run(args, cwd=cwd, stdout=log, stderr=subprocess.STDOUT if log else None).returncode


def cross_env() -> dict[str, str]:
    """cargo and the cc crate told to use GCC's ARM64 cross-compiler."""
    gcc, t = "aarch64-linux-gnu-", ARM64.replace("-", "_")
    return {f"CARGO_TARGET_{t.upper()}_LINKER": gcc + "gcc", f"CC_{t}": gcc + "gcc", f"CXX_{t}": gcc + "g++",
            f"AR_{t}": gcc + "ar"}


def build(force: bool, cross: bool = False) -> tuple[Path | None, str]:
    out = cache_dir(cross)
    so = out / "librashader.so"
    if so.is_file() and not force:
        return so, "cached"
    cargo = find_cargo()
    if not cargo:
        return None, "no cargo (install Rust: https://rustup.rs)"
    src = out / "src"
    out.mkdir(parents=True, exist_ok=True)
    log_path = out / "build.log"
    with open(log_path, "w", encoding="utf-8") as log:
        if not (src / ".git").is_dir():
            if src.exists():
                shutil.rmtree(src)
            if run(["git", "clone", "--depth", "1", "--branch", TAG, REPO, str(src)], log=log):
                return None, f"clone failed, see {log_path}"
        head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=src, capture_output=True, text=True).stdout.strip()
        if head != COMMIT:
            return None, f"{TAG} is {head}, not the pinned {COMMIT}"
        env = dict(os.environ, PATH=str(Path(cargo).parent) + os.pathsep + os.environ.get("PATH", ""))
        # the C API as upstream builds its releases (librashader-build-script: cargo build of librashader-capi
        # with the "optimized" profile and its default features, then liblibrashader_capi.so renamed)
        cmd = [cargo, "run", "--locked", "-p", "librashader-build-script", "--", "--profile", "optimized", "--", "--locked"]
        if cross:   # the same library without the script, which also runs what it builds to write the C headers
            if not shutil.which("aarch64-linux-gnu-g++"):
                return None, "no ARM64 cross-compiler (apt install g++-aarch64-linux-gnu)"
            env.update(cross_env())
            cmd = [cargo, "build", "--locked", "-p", "librashader-capi", "--profile", "optimized", "--target", ARM64]
        r = subprocess.run(cmd, cwd=src, env=env, stdout=log, stderr=subprocess.STDOUT)
        if r.returncode:
            return None, f"cargo build failed, see {log_path}"
    built = (src / "target" / ARM64 / "optimized" / "liblibrashader_capi.so" if cross
             else src / "target" / "optimized" / "librashader.so")
    if not built.is_file():
        return None, f"no {built}, see {log_path}"
    tmp = out / "librashader.so.tmp"
    shutil.copy2(built, tmp)
    tmp.replace(so)
    return so, "built"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--arch", choices=["x86_64", "arm64"], help="the processor to build for (default: this PC's)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--force", action="store_true", help="build again even when cached")
    a = ap.parse_args()
    if not sys.platform.startswith("linux"):
        sys.exit("librashader_linux.py runs on Linux (the Windows build fetches the upstream DLL)")
    here = "arm64" if platform.machine() in ("aarch64", "arm64") else platform.machine()
    if a.arch and a.arch != here and a.arch != "arm64":
        sys.exit(f"--arch {a.arch}: only arm64 is cross-compiled (this is {here})")
    so, how = build(a.force, cross=a.arch == "arm64" and here != "arm64")
    if a.json:
        print(json.dumps({"ok": so is not None, "so": str(so) if so else None, "how": how, "version": VERSION,
                          "commit": COMMIT}))
    else:
        print(so if so else f"librashader.so not built: {how}", file=sys.stdout if so else sys.stderr)
    return 0 if so else 1


if __name__ == "__main__":
    sys.exit(main())
