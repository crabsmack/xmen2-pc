"""The Android release file: built, scanned for the cartridge's bytes, its signature checked.

    uv run tools/android_release.py 1.8 [--debug-key]
    uv run tools/android_release.py --save-password      once, by the user; --forget-password undoes it

The release key is XMEN2_ANDROID_KEYSTORE's, else ~/.android/xmen2-release.jks (kept outside the repository and
backed up: an update installs over an earlier one only when signed with the same key); its password is
XMEN2_ANDROID_KEYSTORE_PASSWORD's, else the one --save-password kept beside the key, else asked for here. The saved one
is encrypted by Windows for this account on this machine (DPAPI), so a copy of the file opens nowhere else; it is no
backup of the password. The key is made once, by the user (docs/RELEASING.md). --debug-key signs with this machine's
Android debug key instead: for trying the release build, never for publishing. Writes
android_game.releases()/release-v<version>/xmen2-android[-debugkey].apk and prints JSON; exit 0 = ok.
"""
from __future__ import annotations

import argparse
import ctypes
import getpass
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

import android_game
from android_build import LICENSES, ROOT, background, commit, sdk


def tool(name: str) -> str:
    d = sorted((sdk() / "build-tools").iterdir(), key=lambda p: [int(x) for x in re.findall(r"\d+", p.name)])[-1]
    ext = "" if os.name != "nt" else ".bat" if name == "apksigner" else ".exe"
    return str(d / f"{name}{ext}")


def sdl_table(name: str, hit: dict, rom: bytes) -> bool:
    """SDL's expansion table (zeros, then 0, 1, 2 ... 255), which a cartridge's sound driver can have too
    (seen in one game; a user's ruling per game: record yours). Here SDL is compiled from its
    release's source (SHA-256 in android_build.py), so the bytes are excused, not a file's hash: in libSDL2.so
    only, and only a run that is that table's."""
    w = rom[hit["rom_offset"]:hit["rom_offset"] + 256]
    return name.endswith("/libSDL2.so") and all(y in (x, x + 1) and (y > x or x in (0, 1)) for x, y in zip(w, w[1:]))


class Blob(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("data", ctypes.POINTER(ctypes.c_char))]


def dpapi(name: str, data: bytes) -> bytes:
    """CryptProtectData or CryptUnprotectData, for this Windows account, with no window of its own."""
    if os.name != "nt":
        sys.exit("a saved password needs Windows: set XMEN2_ANDROID_KEYSTORE_PASSWORD, or type it when asked")
    given, got = Blob(len(data), ctypes.create_string_buffer(data, len(data))), Blob()
    if not getattr(ctypes.windll.crypt32, name)(ctypes.byref(given), None, None, None, None, 1, ctypes.byref(got)):
        sys.exit(f"{name} failed: the password was saved by another account or machine? Save it again (--save-password)")
    try:
        return ctypes.string_at(got.data, got.size)
    finally:
        ctypes.windll.kernel32.LocalFree(got.data)


def saved(key: Path) -> Path:
    return key.with_name(key.name + ".password")


def opens(key: Path, password: str) -> bool:
    """Does the password open the key's file? (keytool, the password in its environment, not its arguments)"""
    home = os.environ.get("JAVA_HOME")
    exe = str(Path(home) / "bin" / "keytool") if home else shutil.which("keytool")
    if not exe:
        sys.exit("no keytool: set JAVA_HOME")
    return subprocess.run([exe, "-list", "-keystore", str(key), "-storepass:env", "XMEN2_KEY_TRY"], capture_output=True,
                          stdin=subprocess.DEVNULL, env={**os.environ, "XMEN2_KEY_TRY": password}).returncode == 0


def save_password(key: Path, password: str) -> None:
    if not opens(key, password):
        sys.exit(f"that password doesn't open {key.name}: nothing saved")
    saved(key).write_bytes(dpapi("CryptProtectData", password.encode("utf-8")))
    print(f"saved, encrypted for this Windows account: {saved(key)}")


def typed_here() -> bool:
    """Can someone type? On Windows isatty() is true for NUL too, and getpass would wait on it for ever."""
    if os.name != "nt":
        return sys.stdin.isatty()
    import msvcrt
    mode = ctypes.c_uint32()
    return bool(sys.stdin and ctypes.windll.kernel32.GetConsoleMode(ctypes.c_void_p(msvcrt.get_osfhandle(sys.stdin.fileno())), ctypes.byref(mode)))


def key_password(key: Path) -> str:
    if saved(key).is_file():
        return dpapi("CryptUnprotectData", saved(key).read_bytes()).decode("utf-8")
    if not typed_here():
        sys.exit("no saved password: the user runs `uv run tools/android_release.py --save-password` once, in their own terminal")
    return getpass.getpass("Release key's password: ")


def main() -> int:
    background()
    ap = argparse.ArgumentParser()
    ap.add_argument("version", nargs="?")
    ap.add_argument("--debug-key", action="store_true")
    ap.add_argument("--save-password", action="store_true", help="ask for the release key's password once and keep it, encrypted")
    ap.add_argument("--forget-password", action="store_true", help="delete the saved password")
    a = ap.parse_args()
    env = dict(os.environ)
    if a.save_password or a.forget_password:
        key = Path(env.get("XMEN2_ANDROID_KEYSTORE") or Path.home() / ".android" / "xmen2-release.jks")
        if a.forget_password:
            saved(key).unlink(missing_ok=True)
            print("no password is saved")
        else:
            save_password(key, getpass.getpass("Release key's password: "))
        return 0
    if not a.version:
        ap.error("which version?")
    if a.debug_key:
        env.update(XMEN2_ANDROID_KEYSTORE=str(Path.home() / ".android" / "debug.keystore"),
                   XMEN2_ANDROID_KEYSTORE_PASSWORD="android", XMEN2_ANDROID_KEY_ALIAS="androiddebugkey")
    else:
        key = Path(env.setdefault("XMEN2_ANDROID_KEYSTORE", str(Path.home() / ".android" / "xmen2-release.jks")))
        if not key.is_file():
            sys.exit(f"no release key at {key} (docs/RELEASING.md), or pass --debug-key to try the build")
        if not env.get("XMEN2_ANDROID_KEYSTORE_PASSWORD"):
            env["XMEN2_ANDROID_KEYSTORE_PASSWORD"] = key_password(key)
    r = subprocess.run([sys.executable, str(ROOT / "tools/android_build.py"), "--app", "--release", "--version", a.version],
                       env=env, capture_output=True, text=True)
    if r.returncode:
        said = r.stdout + r.stderr
        sys.exit(said if a.debug_key else said.replace(env["XMEN2_ANDROID_KEYSTORE_PASSWORD"], "***"))
    apk = Path(json.loads(r.stdout.strip().splitlines()[-1])["out"])

    rom = android_game.rom().read_bytes()
    with tempfile.TemporaryDirectory() as t:
        with zipfile.ZipFile(apk) as z:
            z.extractall(t)
        files = [p for p in Path(t).rglob("*") if p.is_file()]
        scan = android_game.rom_windows(files, Path(t), rom)
        counted = {n: [h for h in hs if not sdl_table(n, h, rom)] for n, hs in scan.items()}
        excused = sum(len(hs) for hs in scan.values()) - sum(len(hs) for hs in counted.values())
        # the scan must be able to find it: the game's own bytes planted in a file here
        plant = Path(t) / "planted.bin"
        plant.write_bytes(rom[0x40000:0x48000])
        control = sum(map(len, android_game.rom_windows([plant], Path(t), rom).values()))
        libs = sorted(p.relative_to(t).as_posix() for p in files if p.suffix == ".so")
        licenses = sum("licenses" in p.parts for p in files)
        # the app says which commit it is (its log, crash reports), and so isn't a dev build, which records sessions
        built = commit()
        names_commit = any(p.name == "libmain.so" and built.encode() + b"\0" in p.read_bytes() for p in files)

    sig = subprocess.run([tool("apksigner"), "verify", "--print-certs", str(apk)], capture_output=True, text=True)
    align = subprocess.run([tool("zipalign"), "-c", "-P", "16", "4", str(apk)], capture_output=True, text=True)
    badging = subprocess.run([tool("aapt2"), "dump", "badging", str(apk)], capture_output=True, text=True, encoding="utf-8").stdout
    out = android_game.releases() / f"release-v{a.version}" / f"xmen2-android{'-debugkey' if a.debug_key else ''}.apk"
    out.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(apk, out)
    res = {
        "apk": str(out), "bytes": out.stat().st_size, "sha256": hashlib.sha256(out.read_bytes()).hexdigest(),
        "package": badging.splitlines()[0] if badging else "", "debuggable": "application-debuggable" in badging,
        "signed_by": re.findall(r"certificate (?:DN|SHA-256 digest): (.*)", sig.stdout), "aligned_16k": align.returncode == 0,
        "commit": built, "names_commit": names_commit, "libs": libs, "licenses": licenses, "rom_windows": sum(len(hs) for hs in counted.values()), "sdl_table_windows": excused,
        "hits": {n: hs for n, hs in counted.items() if hs}, "scan_control": control,
    }
    res["ok"] = (names_commit and not built.endswith("-dirty") and sig.returncode == 0 and res["aligned_16k"] and not res["debuggable"] and res["rom_windows"] == 0
                 and control > 0 and licenses > len(LICENSES) and f"versionName='{a.version}'" in res["package"])
    print(json.dumps(res, indent=1))
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
