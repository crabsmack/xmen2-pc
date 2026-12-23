"""Build the native port for Android (arm64-v8a) with the NDK.

    python tools/android_build.py          # the command-line program, for `adb shell` (tools/android_replay.py)
    python tools/android_build.py --app    # the app: android/app/build/outputs/apk/debug/app-debug.apk
    python tools/android_build.py --app --release --version 1.8    # signed by XMEN2_ANDROID_KEYSTORE's key, if set

It needs the Android SDK (ANDROID_HOME) with the NDK and CMake below, and for --app gradle and a JDK 17+.
SDL2's source is fetched once from its GitHub release, by its SHA-256, into build/android.
The C and its bridge are the desktop build's (tools/android_game.py says where).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tarfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build" / "android"
NDK = "28.2.13676358"
CMAKE = "3.22.1"
SDL = "2.32.10"
SDL_SHA256 = "5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165"
API = 26


def background() -> None:
    """This process and what it starts at below-normal priority: a build must not slow the desktop."""
    if sys.platform == "win32":
        import ctypes
        k32 = ctypes.windll.kernel32
        k32.GetCurrentProcess.restype = ctypes.c_void_p
        k32.SetPriorityClass(ctypes.c_void_p(k32.GetCurrentProcess()), 0x00004000)   # BELOW_NORMAL
    else:
        os.nice(5)


def sdk() -> Path:
    for v in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.environ.get(v):
            return Path(os.environ[v])
    sys.exit("set ANDROID_HOME to the Android SDK")


def sdl_source() -> Path:
    src = OUT / f"SDL2-{SDL}"
    if (src / "CMakeLists.txt").exists():
        return src
    OUT.mkdir(parents=True, exist_ok=True)
    tgz = OUT / f"SDL2-{SDL}.tar.gz"
    url = f"https://github.com/libsdl-org/SDL/releases/download/release-{SDL}/{tgz.name}"
    with urllib.request.urlopen(url, timeout=120) as r:
        data = r.read()
    if hashlib.sha256(data).hexdigest() != SDL_SHA256:
        sys.exit(f"{url}: not the expected file (SHA-256)")
    tgz.write_bytes(data)
    with tarfile.open(tgz) as t:
        t.extractall(OUT, filter="data")
    tgz.unlink()
    return src


# the licenses of what the app is made of, in its assets/licenses (NOTICE.md says what each part is)
_E = "segagenesisrecomp/"
_X = "platform/native/external/"
LICENSES = {
    "xmen2-LICENSE.txt": ("LICENSE", "docs/public/LICENSE"),
    "NOTICE.md": ("NOTICE.md", "docs/public/NOTICE.md"),
    "segagenesisrecomp-LICENSE.md": (_E + "LICENSE.md",),
    "segagenesisrecomp-recompiler-LICENSE.txt": (_E + "LICENSE-recompiler",),
    "segagenesisrecomp-THIRD-PARTY-LICENSES.md": (_E + "THIRD-PARTY-LICENSES.md",),
    "ymfm-LICENSE.txt": (_E + "runner/external/ymfm/LICENSE",),
    "superzazu-z80-LICENSE.txt": (_E + "runner/external/superzazu/LICENSE",),
    "minicoro-LICENSE.txt": (_E + "runner/external/minicoro/LICENSE",),
    "rbengine-LICENSE.txt": (_E + "external/rbengine/LICENSE",),
    "recomp-net-LICENSE.txt": (_E + "external/recomp-net/LICENSE",),
    "imgui-LICENSE.txt": (_X + "imgui/LICENSE.txt",),
    "Karla-OFL.txt": (_X + "fonts/Karla-OFL.txt",),
    "Roboto-LICENSE.txt": (_X + "fonts/Roboto-LICENSE.txt",),
    "rcheevos-LICENSE.txt": (_X + "rcheevos/LICENSE",),
    "stb-LICENSE.txt": (_X + "stb/LICENSE.txt",),
}


def assets(sdl: Path) -> Path:
    out = OUT / "assets"
    (out / "licenses").mkdir(parents=True, exist_ok=True)
    for name, places in LICENSES.items():
        src = next((ROOT / p for p in places if (ROOT / p).is_file()), None)
        if not src:
            sys.exit(f"no license file for {name}: {', '.join(places)}")
        (out / "licenses" / name).write_bytes(src.read_bytes())
    (out / "licenses" / "SDL2-LICENSE.txt").write_bytes((sdl / "LICENSE.txt").read_bytes())
    return out


def bridge() -> Path:
    import android_game
    return android_game.bridge()


def run(cmd: list[str], log: Path, **kw) -> None:
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w", encoding="utf-8") as f:
        rc = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, **kw).returncode
    if rc:
        lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
        errs = [ln for ln in lines if "error" in ln.lower()][:30]
        print("\n".join(errs or lines[-30:]))
        sys.exit(f"failed ({rc}): {log}")


def commit() -> str:
    """The commit a version is built from, "-dirty" with changes in tracked files: the app's build.txt."""
    def git(*args: str) -> str:
        return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()
    return git("rev-parse", "HEAD") + ("-dirty" if git("status", "--porcelain", "--untracked-files=no") else "")


def main() -> int:
    background()
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", action="store_true", help="the APK (gradle) instead of the command-line program")
    ap.add_argument("--abis", default="arm64-v8a", help="--app: arm64-v8a, or x86_64 for the emulator (comma-separated)")
    ap.add_argument("--version", help="--app: the release's version (1.8, 1.8.1); none: a dev build")
    ap.add_argument("--release", action="store_true",
                    help="--app: the release build, signed with XMEN2_ANDROID_KEYSTORE's key (unsigned without it)")
    a = ap.parse_args()
    t0 = time.monotonic()
    root, src, br = sdk(), sdl_source(), bridge()
    if a.app:
        gradle = ROOT / "android"
        cmd = (["cmd", "/c", "gradle"] if os.name == "nt" else ["gradle"]) + [
            "--console=plain", "assembleRelease" if a.release else "assembleDebug", f"-PsdlSource={src.as_posix()}", f"-PbridgeNative={br.as_posix()}", f"-Pabis={a.abis}", f"-PassetsDir={assets(sdl_source())}"]
        if a.version:
            n = [int(x) for x in a.version.split("-")[0].split(".")] + [0, 0]
            cmd += [f"-PverName={a.version}", f"-PverCode={n[0] * 10000 + n[1] * 100 + n[2]}", f"-PverCommit={commit()}"]
        run(cmd, OUT / "gradle.log", cwd=gradle, env={**os.environ, "ANDROID_HOME": str(root)})
        kind = "release" if a.release else "debug"
        out = gradle / f"app/build/outputs/apk/{kind}/app-{kind}.apk"
        if a.release and not out.exists():
            out = gradle / "app/build/outputs/apk/release/app-release-unsigned.apk"
    else:
        ndk, cm = root / "ndk" / NDK, root / "cmake" / CMAKE / "bin"
        exe = ".exe" if os.name == "nt" else ""
        bdir = OUT / "cli"
        run([str(cm / f"cmake{exe}"), "-S", str(ROOT / "."), "-B", str(bdir), "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={(cm / f'ninja{exe}').as_posix()}",
             f"-DCMAKE_TOOLCHAIN_FILE={(ndk / 'build/cmake/android.toolchain.cmake').as_posix()}",
             "-DANDROID_ABI=arm64-v8a", f"-DANDROID_PLATFORM=android-{API}", "-DANDROID_STL=c++_static",
             "-DCMAKE_BUILD_TYPE=Release", "-DXMEN2_LIBRASHADER=OFF", "-DXMEN2_NETPLAY_ICE=OFF",
             f"-DXMEN2_SDL2_SOURCE={src.as_posix()}", f"-DXMEN2_BRIDGE_NATIVE={br.as_posix()}"], OUT / "configure.log")
        run([str(cm / f"cmake{exe}"), "--build", str(bdir), "--target", "XMen2Native"], OUT / "build.log")
        out = bdir / "XMen2Native"
    print(json.dumps({"ok": True, "out": str(out), "bytes": out.stat().st_size, "seconds": round(time.monotonic() - t0, 1)}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
