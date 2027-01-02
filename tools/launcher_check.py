"""The launcher (platform/native/launcher.cpp, GitHub issue #1), headless: each case copies the native
runner into its own folder (so its xmen2.ini is the case's), drives the launcher with a test script
(XMEN2_LAUNCHER_TEST, SDL's dummy video driver) and checks what it hands the game (XMEN2_LAUNCHER_DRYRUN
prints the plan instead of playing) and what it writes to xmen2.ini. Screenshots of its pages land in
OUT/shots for a person to look at.

    uv run tools/launcher_check.py OUT [--exe build/Release/XMen2Native.exe] [--only-updates]

Cases: play (options set, saved, the plan's options), host 4 (hub, seat 0, players=4 set), join (lan, the
default port added to the address, seat 1's port), a wrong ROM (PLAY refused, nothing written), show=0 then
a start without the launcher (the game runs from [rom], no launcher), and --launcher overriding show=0,
the Controls page (a virtual controller's input caught, keyboard layouts, [playerN] written and read back; a key
typed with a controller's button left to the button),
the pad selftest (controllers' slots and bindings), join codes, and RecompLauncher's start (its [rom] path,
the program started bare), and the look (launcher_look.cpp): the game's own art with the right ROM only, and a new release (updates.cpp;
--only-updates runs this alone, ~25 s), with a server of the check's own in GitHub's place: a newer, an equal and an
older one, answers that are none, no network, a refusal; the button on every page and at every size, and its page; no
second look within 10 minutes of a start, one after an hour in an open launcher; off; a dev build; a scripted
launcher asks nobody.
"""
from __future__ import annotations

import argparse
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import common  # noqa: E402

LOOK = "504a4373"   # look_crc() of the launcher's pictures as unpacked from the ROM
EXE_NAME = "XMen2Native.exe" if sys.platform == "win32" else "XMen2Native"
# Every case, whatever its script: a join code's room asks no router (UPnP, NAT-PMP) and no STUN server, and
# binds loopback only (no firewall question on the desktop). A case that forgot `field connection direct`
# once asked this machine's real router to forward a port.
NO_ROUTER = {"RNET_HOST_RELAY_NO_ROUTER": "1", "XMEN2_ROOM_BIND": "127.0.0.1",
             "RNET_HOST_RELAY_ENDPOINT": "127.0.0.1:7000"}


def run_case(exe: Path, d: Path, script: str | None, args: list[str], dry: bool = True, timeout: int = 120):
    d.mkdir(parents=True, exist_ok=True)
    local = d / exe.name
    if not local.exists():
        shutil.copy2(exe, local)
        for dll in exe.parent.glob("*.dll"):
            shutil.copy2(dll, d / dll.name)
    env = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", **NO_ROUTER}
    env.pop("XMEN2_LAUNCHER_TEST", None)
    env.pop("XMEN2_LAUNCHER_DRYRUN", None)
    if script is not None:
        (d / "script.txt").write_text(script)
        env["XMEN2_LAUNCHER_TEST"] = str(d / "script.txt")
    if dry:
        env["XMEN2_LAUNCHER_DRYRUN"] = "1"
    r = subprocess.run([str(local), *args], capture_output=True, text=True, env=env, timeout=timeout, cwd=d)
    m = re.search(r"^\[launcher\] plan (\{.*\})$", r.stdout, re.M)
    plan = json.loads(m.group(1).replace("\\", "\\\\")) if m else None
    ini = (d / "xmen2.ini").read_text() if (d / "xmen2.ini").exists() else ""
    return r, plan, ini


def start_case(exe: Path, d: Path, script: str, extra_env: dict, dry: bool = True) -> subprocess.Popen:
    """run_case's launcher, started in the background (a room's host and joiners play side by side); dry=False
    goes on into the game the launcher plans"""
    d.mkdir(parents=True, exist_ok=True)
    local = d / exe.name
    if not local.exists():
        shutil.copy2(exe, local)
        for dll in exe.parent.glob("*.dll"):
            shutil.copy2(dll, d / dll.name)
    env = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_NO_MESSAGEBOX": "1",
           **({"XMEN2_LAUNCHER_DRYRUN": "1"} if dry else {}), **NO_ROUTER, **extra_env}
    (d / "script.txt").write_text(script)
    env["XMEN2_LAUNCHER_TEST"] = str(d / "script.txt")
    return subprocess.Popen([str(local)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env, cwd=d)


def finish_case(p: subprocess.Popen, d: Path, timeout: int = 90):
    """-> (result with .stdout/.stderr/.returncode, the plan or None, xmen2.ini)"""
    try:
        so, se = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        so, se = p.communicate()
    r = subprocess.CompletedProcess(p.args, p.returncode, so, se)
    m = re.search(r"^\[launcher\] plan (\{.*\})$", so, re.M)
    plan = json.loads(m.group(1).replace("\\", "\\\\")) if m else None
    ini = (d / "xmen2.ini").read_text() if (d / "xmen2.ini").exists() else ""
    return r, plan, ini


class GitHub:
    """A server on this machine that answers as GitHub's API does, and keeps who asked"""

    def __init__(self):
        self.asked: list[tuple[str, str]] = []
        self.status, self.tag, self.body = 200, "v1.9.0", None
        me = self

        class Answer(http.server.BaseHTTPRequestHandler):
            def do_GET(self):  # noqa: N802
                me.asked.append((self.path, self.headers.get("User-Agent", "")))
                # the release's own notes quote the field with another number
                said = me.body if me.body is not None else json.dumps(
                    {"url": "x", "name": "9.9.9", "body": 'notes: "tag_name":"v9.9.9"', "tag_name": me.tag})
                self.send_response(me.status)
                self.send_header("Content-Length", str(len(said)))
                self.end_headers()
                self.wfile.write(said.encode())

            def do_CONNECT(self):  # noqa: N802
                me.asked.append((self.path, "CONNECT"))
                self.send_error(502)

            def log_message(self, *a):
                pass

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Answer)
        self.at = f"http://127.0.0.1:{self.srv.server_address[1]}"
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()


def updates(exe: Path, d: Path, shots: Path, rom: str) -> tuple[bool, str]:
    """a newer release, named on every page (updates.cpp); the program is the version the case says (build.txt)"""
    hub, page, bad = GitHub(), "https://github.com/crabsmack/xmen2-pc/releases/tag/v", []
    url = {"XMEN2_UPDATE_URL": hub.at + "/latest"}
    d.mkdir(parents=True)
    local, ini = d / exe.name, d / "xmen2.ini"
    for f in (exe, *exe.parent.glob("*.dll")):
        shutil.copy2(f, d / f.name)
    # every web request goes through here where the system's client reads these (Linux): one to GitHub itself would be seen
    base = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "XMEN2_LAUNCHER_DRYRUN": "1", **NO_ROUTER,
            "XMEN2_LAUNCHER_TEST": str(d / "script.txt"), "https_proxy": hub.at, "HTTPS_PROXY": hub.at, "no_proxy": "127.0.0.1", "NO_PROXY": "127.0.0.1"}
    for k in ("RECOMPLAUNCHER", "XMEN2_UPDATE_URL"):
        base.pop(k, None)

    def want(what: str, got, wanted) -> None:
        if got != wanted:
            bad.append(f"{what}: {got!r}, not {wanted!r}")

    def version(v: str | None) -> None:
        (d / "build.txt").unlink(missing_ok=True)
        if v is not None:
            (d / "build.txt").write_text(f"{v} (abcdef0)\n")

    def start(script: list[str], **env: str) -> subprocess.CompletedProcess:
        (d / "script.txt").write_text("\n".join([*script, "press quit"]) + "\n")
        return subprocess.run([str(local)], capture_output=True, text=True, env={**base, **env}, timeout=60, cwd=d)

    def notices(r) -> list[str]:
        return re.findall(r"^\[launcher\] test: the notice: (.*?)\r?$", r.stderr, re.M)

    def go(what: str, script: list[str], says: list[str], asks: int, fresh: bool = True, **env: str) -> subprocess.CompletedProcess:
        """a start: what the notice says at each `news`, and how often the server was asked"""
        if fresh:
            ini.unlink(missing_ok=True)
        n = len(hub.asked)
        r = start(script, **env)
        want(f"{what}: the notice", notices(r), says)
        want(f"{what}: asked", len(hub.asked) - n, asks)
        want(f"{what}: exit", r.returncode, 0)
        if other := re.search(r"^\[launcher\] test: (?!the notice).*$", r.stderr, re.M):
            bad.append(f"{what}: {other[0]}")
        return r

    def text() -> str:
        return ini.read_text() if ini.exists() else ""

    def kept(what: str, **wanted: str) -> int:
        """[updates] as kept, and how long until the next look"""
        sec = re.search(r"^\[updates\]\n((?:(?!\[).*\n)*)", text(), re.M)
        got = dict(re.findall(r"^(\w+) = (.*)$", sec[1] if sec else "", re.M))
        left = int(got.pop("not_before", 0)) - int(time.time())
        want(f"{what}: [updates]", got, wanted)
        return left

    look, tell = ["wait updates", "wait sleep 0.1", "news"], ["wait sleep 0.3", "news"]
    out, later = "Version 1.12.0 is out! Download", "Version 1.13.0 is out! Download"
    version("v1.9.0")
    # newer, equal, older, and what is no release's number
    hub.tag = "v1.12.0"
    r = go("newer", [*look, "press download", "wait sleep 0.1"], [out], 1, **url)
    want("who asks", hub.asked[-1:], [("/latest", "xmen2-pc/1.9.0")])
    want("its page", re.findall(r"^\[launcher\] download page (.*?)\r?$", r.stdout, re.M), [page + "1.12.0"])
    if not 590 <= (left := kept("newer", check="1", latest="1.12.0")) <= 600:
        bad.append(f"newer: the next look in {left} s, not 600")
    for tag, says in (("v1.9.0", "none"), ("v1.8.0", "none"), ("v1.9", "none"), ("v1.9.1", "Version 1.9.1 is out! Download"),
                      ("v2.0.0", "Version 2.0.0 is out! Download"), ("nightly", "none"), ("v2", "none"), ("", "none")):
        hub.tag = tag
        go(f"tag {tag!r}", look, [says], 1, **url)
    hub.tag = "v1.12.0"
    for body in ("", "{}", "<html>", '{"tag_name": null, "name": "v9.9.9"}', '{"tag_name": "v9'):
        hub.body = body
        go(f"the answer {body!r}", look, ["none"], 1, **url)
    hub.body = None
    # 10 minutes: what was learned shows at once, and nobody is asked again until they are over
    go("learned", look, [out], 1, **url)
    hub.tag = "v1.13.0"
    go("a second start", tell, [out], 0, fresh=False, **url)
    had = text()
    for ago, asks in ((590, 0), (610, 1)):   # as if the first start had been that long ago
        ini.write_text(re.sub(r"not_before = (\d+)", lambda m, ago=ago: f"not_before = {int(m[1]) - ago}", had))
        go(f"a start {ago} s later", tell, [later if asks else out], asks, fresh=False, **url)
    ini.write_text("[updates]\nnot_before = 99999999999\n")
    go("a clock set back", tell, [later], 1, fresh=False, **url)
    # an open launcher: after an hour, not before
    hub.tag = "v1.9.0"
    go("open for 50 minutes", [*look, "updates_age 3000", *tell], ["none"] * 2, 1, **url)
    go("open for an hour", [*look, "updates_age 3601", *tell, "updates_age 3601", *tell], ["none"] * 3, 3, **url)
    # no network: nothing said, nothing kept, and the next start asks; a refusal is left alone for an hour
    r = go("no network", look, ["none"], 0, XMEN2_UPDATE_URL="http://127.0.0.1:1/latest")
    want("no network: xmen2.ini", text(), "")
    want("no network: tried", "updates: asking http://127.0.0.1:1/latest" in r.stderr and "isn't known" in r.stderr, True)
    for status, least in ((403, 3590), (429, 3590), (500, 590)):
        hub.status = status
        go(f"HTTP {status}", look, ["none"], 1, **url)
        if not least <= (left := kept(f"HTTP {status}", check="1")) <= least + 10:
            bad.append(f"HTTP {status}: the next look in {left} s")
        go(f"HTTP {status}, the next start", tell, ["none"], 0, fresh=False, **url)
    hub.status = 200
    # off: gone at once, kept though only Quit follows; nobody is asked, and on again it asks
    hub.tag = "v1.12.0"
    go("turned off", [*look, "updates 0", *tell], [out, "none"], 1, **url)
    if kept("turned off", check="0", latest="1.12.0") < 590:
        bad.append("turned off: the time was lost")
    ini.write_text("[options]\nlives = inf\n\n[updates]\ncheck = 0\nlatest = 1.12.0\n")
    go("off", ["wait sleep 0.5", "news", "updates_age 3601", *tell], ["none"] * 2, 0, fresh=False, **url)
    go("on again", ["updates 1", *tell], [out], 1, fresh=False, **url)
    want("the rest of xmen2.ini", "[options]\nlives = inf\n" in text(), True)
    # nobody to compare with, or nobody there
    for v in (None, "dev", "1a925e9d"):
        version(v)
        go(f"build {v}", tell, ["none"], 0, **url)
        want(f"build {v}: xmen2.ini", text(), "")
    version("v1.9.0")
    r = go("a scripted launcher", ["wait sleep 1", "news"], ["none"], 0)
    want("a scripted launcher: asking", "updates: asking" in r.stderr, False)
    if sys.platform != "win32":   # the control: that way a request is seen
        go("through the proxy", look, ["none"], 1, XMEN2_UPDATE_URL="https://api.github.example/latest")
    # every page, the smallest window too, in both themes: it is there
    tabs = ("play", "online", "options", "controls", "achievements")
    for theme, first in (("plain", []), ("look", [f"rom {rom}"])):
        ini.unlink(missing_ok=True)
        every = [s for size in ("1100 760", "1000 700", "900 620") for t in tabs
                 for s in (f"size {size}", f"tab {t}", "wait sleep 0.05", "news", f"shot {shots / f'news_{t}-{size.split()[0]}-{theme}.bmp'}")]
        got = notices(start([*first, "focus check_updates", *look, *every], **url))
        want(f"each page, {theme}", (len(got), [g for g in got if "1.12.0 is out!" not in g]), (16, []))
    # the least room: the smallest window while a room is open ("Stop hosting"), by itself and under RecompLauncher
    for theirs in ("", "1"):
        r = start([f"rom {rom}", "size 900 620", *look, "tab online", "wait sleep 0.1", "news", "press host", "wait open", "wait sleep 0.1", "news",
                   f"shot {shots / f'news_hosting{theirs}.bmp'}", "press cancel", "wait idle"], **url, **({"RECOMPLAUNCHER": theirs} if theirs else {}))
        want(f"hosting{theirs}", (len(got := notices(r)), [g for g in got if "1.12.0 is out!" not in g]), (3, []))
    r = go("RecompLauncher's", [*look, "press download", "wait sleep 0.1"], ["1.12.0 is out! In RecompLauncher"], 1, RECOMPLAUNCHER="1", **url)
    want("RecompLauncher's: no page", "download page" in r.stdout, False)
    return not bad, "\n".join(bad) or (
        f"1.12.0 over 1.9.0 named with its page on {len(tabs)} pages, three sizes and both themes; equal, older and odd answers, no network and refusals say "
        f"nothing; 10 minutes, an hour, off, dev builds and a scripted launcher: {len(hub.asked)} requests, each expected")


def pictures(shots: Path) -> None:
    for f in shots.glob("*.bmp"):
        try:
            from PIL import Image
            Image.open(f).save(f.with_suffix(".png"))
            f.unlink()
        except ImportError:
            break


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--exe", default=str(common.BUILD / "Release" / EXE_NAME))
    ap.add_argument("--only-updates", action="store_true")
    a = ap.parse_args()
    common.ensure_rom()
    exe = Path(a.exe).resolve()
    out = Path(a.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    shots = out / "shots"
    shots.mkdir(parents=True)
    rom = str(common.ROM)
    fails = []
    checks = [0]

    def check(name: str, ok: bool, why: str):
        checks[0] += 1
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {why}")
        if not ok:
            fails.append(name)

    check("a new release", *updates(exe, out / "updates", shots, rom))
    if a.only_updates:
        pictures(shots)
        print(f"{checks[0] - len(fails)}/{checks[0]} pass; screenshots in {shots}")
        return 1 if fails else 0

    # 1. play: no ROM known -> chosen; options set; the plan and the file
    r, plan, ini = run_case(exe, out / "play", f"""shot {shots / '1_no_rom.bmp'}
rom {rom}
shot {shots / '2_play.bmp'}
set lives inf
set start_stage avalon_a4
set widescreen 16:9
tab options
focus start_stage
shot {shots / '3_options.bmp'}
tab play
shot {shots / '4_play_changed.bmp'}
press play
""", [])
    ok = plan is not None and plan["rom"].replace("\\", "/") == rom.replace("\\", "/") and plan["netplay"] == [] \
        and plan["options"].get("lives") == "inf" and plan["options"].get("start_stage") == "avalon_a4" \
        and plan["options"].get("full_rate_2p") == "1" and plan["options"].get("unlimited_sprites") == "1"
    ok = ok and "lives = inf" in ini and "start_stage = avalon_a4" in ini and "widescreen = 16:9" in ini \
        and "[rom]" in ini and "show = 1" in ini and "[netplay]" not in ini and "full_rate_2p" not in ini \
        and "unlimited_sprites" not in ini
    check("play", ok, f"plan {plan}, ini {ini.count(chr(10))} lines" + ("" if ok else f"\n{r.stderr[-600:]}\n{ini}"))

    # 2. host four players: hub, seat 0, its port, players=4 into the options
    r, plan, ini = run_case(exe, out / "host", f"""rom {rom}
tab online
mode host
field connection direct
field players 4
shot {shots / '5_host.bmp'}
press host
""", [])
    want = ["--netplay", "hub", "--seat", "0", "--seats", "4", "--bind", "0.0.0.0:7000"]
    ok = plan is not None and plan["netplay"] == want and plan["options"].get("players") == "4" \
        and "mode = host" in ini and "players = 4" in ini
    check("host 4", ok, f"netplay {plan and plan['netplay']}, players {plan and plan['options'].get('players')}")

    # 3. join two players: lan, seat 1, its own port, the host's address with the default port added
    r, plan, ini = run_case(exe, out / "join", f"""rom {rom}
tab online
mode join
field connection direct
field players 2
field host 192.168.1.20
shot {shots / '6_join.bmp'}
press join
""", [])
    want = ["--netplay", "lan", "--seat", "1", "--seats", "2", "--bind", "0.0.0.0:7001", "--peer", "192.168.1.20:7000"]
    ok = plan is not None and plan["netplay"] == want and "mode = join" in ini and "host = 192.168.1.20" in ini
    check("join", ok, f"netplay {plan and plan['netplay']}")

    # 4. a wrong ROM: PLAY refused (no plan), the error shown, nothing written; then quit
    r, plan, ini = run_case(exe, out / "badrom", f"""rom {exe}
press play
shot {shots / '7_bad_rom.bmp'}
press quit
""", [])
    check("wrong ROM", plan is None and r.returncode == 0 and ini == "", f"exit {r.returncode}, plan {plan}, ini {ini!r}")

    # the look: every picture unpacked as it was when this was written, a page of its own for each tab, other window
    # sizes; the plain theme with no ROM, a wrong one, or a wrong one after the right one
    d = out / "look"
    tabs, sizes = ("play", "online", "options", "controls", "achievements"), ("900 620", "1700 1000")
    script = ["size 1100 760", "wait sleep 0.1", f"shot {d / 'none.bmp'}", f"rom {exe}", f"shot {d / 'wrong.bmp'}", f"rom {rom}"]
    for t in tabs:
        script += [f"tab {t}", "wait sleep 0.1", f"shot {d / (t + '.bmp')}"]
    for s in sizes:
        for t in ("play", "controls"):
            script += [f"size {s}", f"tab {t}", "wait sleep 0.1", f"shot {d / (t + '-' + s.replace(' ', 'x') + '.bmp')}"]
    script += ["size 1100 760", "tab play", "wait sleep 0.1", f"rom {exe}", f"shot {d / 'wrong-again.bmp'}", f"rom {rom}", "wait sleep 0.1",
               f"shot {d / 'play-again.bmp'}", "press play"]
    r, plan, ini = run_case(exe, d, "\n".join(script) + "\n", [])
    on = re.findall(r"^\[launcher\] look: (.*?)\r?$", r.stderr, re.M)
    pics = {f.stem: f.read_bytes() for f in d.glob("*.bmp")}
    n = sum(s.startswith("shot ") for s in script)
    whole = len(pics) == n
    ok = whole and plan is not None and on == [f"the game's own art, {LOOK}"] * 2 and pics["wrong-again"] == pics["wrong"] \
        and pics["play-again"] == pics["play"] and len(set(pics.values())) == n - 2
    for s in sizes:
        w, h = map(int, s.split())
        ok = ok and (int.from_bytes(pics[f"play-{w}x{h}"][18:22], "little"), int.from_bytes(pics[f"play-{w}x{h}"][22:26], "little")) == (w, h)
    check("the look", ok, f"{on}, {len(pics)} of {n} pictures, {len(set(pics.values()))} that differ"
          + (f", plain again {pics['wrong-again'] == pics['wrong']}, on again {pics['play-again'] == pics['play']}" if whole else ""))

    # 5. show = 0, then a start without the launcher: the game plays from [rom] (5 frames, dummy video)
    r, plan, ini = run_case(exe, out / "noshow", f"""rom {rom}
show 0
press play
""", [])
    ok = plan is not None and "show = 0" in ini
    r2, plan2, _ = run_case(exe, out / "noshow", None, ["--quit-after", "5"], dry=False, timeout=300)
    ok2 = r2.returncode == 0 and plan2 is None and "[launcher]" not in r2.stdout + r2.stderr
    check("show = 0", ok and ok2, f"ini has show = 0: {'show = 0' in ini}; the next start ran the game without it: exit "
          f"{r2.returncode}" + ("" if ok2 else f"\n{r2.stderr[-600:]}"))

    # 6. --launcher shows it anyway (its script runs and presses play: a plan)
    r, plan, ini = run_case(exe, out / "noshow", "press play\n", ["--launcher"])
    check("--launcher", plan is not None, f"plan {plan is not None}")

    # 7. scripted and headless starts never see it: --benchmark with no ROM argument and no ini
    r, plan, ini = run_case(exe, out / "bench", "press quit\n", ["--benchmark", "3"], dry=True)
    check("--benchmark skips it", plan is None and "[launcher]" not in r.stderr, f"exit {r.returncode}")

    # 7a. RecompLauncher (platform/native/recomplauncher.json, issue #6): it writes the player's ROM into
    # xmen2.ini's [rom] path (its game_path "rom/path", the path as is) and starts the program bare, so this
    # launcher opens with that ROM. First a new file as it writes one, with the ROM in a folder with spaces and
    # .md (not beside the program, so only [rom] can find it); then the file our launcher has saved since,
    # with that line changed in place, as its INI editor does
    d = out / "recomplauncher"
    picked = d / "My Games" / "X-Men 2 (USA, Europe).md"
    picked.parent.mkdir(parents=True)
    shutil.copy2(rom, picked)
    (d / "xmen2.ini").write_text(f"[rom]\npath={picked}\n")
    r, plan, ini = run_case(exe, d, "press play\n", [])
    same = lambda a, b: a.replace("\\", "/").lower() == str(b).replace("\\", "/").lower()
    ok = plan is not None and same(plan["rom"], picked) and "[launcher]" in ini
    edited = re.sub(r"(?m)^(\s*path\s*=\s*).*$", lambda m: m.group(1) + rom, ini, count=1) if ok else ""
    if ok:
        (d / "xmen2.ini").write_text(edited)
    r2, plan2, ini2 = run_case(exe, d, "press play\n", []) if ok else (r, None, "")
    ok2 = plan2 is not None and same(plan2["rom"], rom)
    check("RecompLauncher's [rom] path", ok and ok2, f"new file: plan rom {plan and plan['rom']}; changed in place: "
          f"{plan2 and plan2['rom']}" + ("" if ok and ok2 else f"\n{r.stderr[-400:]}\n{ini}"))

    # 7a'. Continue (diskstate.cpp): two saves made by the game itself, listed (the shot) and one picked: the plan's slot
    d = out / "continue"
    d.mkdir(parents=True)
    env = {**os.environ, "SDL_AUDIODRIVER": "dummy", "SDL_VIDEODRIVER": "dummy", "XMEN2_SAVE_DIR": str(d / "saves"), "XMEN2_NO_MESSAGEBOX": "1",
           "XMEN2_HOTKEYS": "200:slot1,200:save,300:slot3,300:save"}
    (d / "idle.input").write_text("PADS 0 0\nWAIT 400\n")
    w = subprocess.run([str(exe), rom, "--benchmark", "320", "--session", "1", "--input-script", str(d / "idle.input")], capture_output=True, text=True,
                       env=env, timeout=120)
    r, plan, ini = run_case(exe, d, f"rom {rom}\nwait sleep 0.2\nshot {shots / '12_continue.bmp'}\npress continue 3\n", [])
    r2, plan2, _ = run_case(exe, d, "press play\n", [])
    got = (len(list((d / "saves").glob("*.x2save"))), plan and plan["continue"], plan2 and plan2["continue"])
    check("Continue", w.returncode == 0 and got == (2, 3, 0) and not plan["netplay"], f"files, Continue's slot, PLAY's: {got}"
          + ("" if got == (2, 3, 0) else f"\n{w.stderr[-300:]}\n{r.stderr[-400:]}"))

    # 7b. the Controls page (controls.cpp): a virtual controller's stick press caught for player 1's Z, player 2
    # on W A S D (A S D move from player 1's X Y Z), a second key, player 3 with no controller, a dead zone; all
    # in xmen2.ini, and read back by the next start unchanged
    r, plan, ini = run_case(exe, out / "controls", f"""rom {rom}
vpad
tab controls
wait sleep 0.3
shot {shots / '13_controls.bmp'}
capture 1 z pad
wait sleep 0.2
vpress rightstick 1
wait sleep 0.3
vpress rightstick 0
deadzone 1 50
player 2
keys 2 wasd
bind 2 start key2 key:Left Shift
controller 3 none
wait sleep 0.2
shot {shots / '14_controls_p2.bmp'}
press play
""", [])
    want = ["[player1]", "z = pad:rightstick", "x = pad:leftshoulder", "deadzone = 50", "[player2]",
            "up = key:W, pad:dpup, pad:-lefty", "start = key:Space, key:Left Shift, pad:start", "[player3]",
            "controller = none"]
    missing = [w for w in want if w not in ini]
    r2, plan2, ini2 = run_case(exe, out / "controls", "tab controls\npress play\n", [])
    check("controls", plan is not None and not missing and "[player4]" not in ini and ini2 == ini,
          f"missing {missing}, player 4 written {'[player4]' in ini}, read back unchanged {ini2 == ini}"
          + ("" if not missing else f"\n{r.stderr[-600:]}\n{ini}"))

    # 7b'. a box waiting for a controller's button, and Esc typed just before it, as Steam's desktop layout does
    # (controls_poll): the button goes in the box. The control: with keyboard_with_pad = 1 the Esc cancels it
    typed = {}
    for name, both in (("typed", 0), ("typed_control", 1)):
        d = out / name
        d.mkdir(parents=True, exist_ok=True)
        (d / "xmen2.ini").write_text(f"[controls]\nkeyboard_with_pad = {both}\n")
        r, plan, ini = run_case(exe, d, f"""rom {rom}
vpad
tab controls
wait sleep 0.3
vpress rightstick 1
vpress rightstick 0
capture 1 z pad
wait sleep 0.2
vkey Escape 1
vpress leftstick 1
wait sleep 0.3
vpress leftstick 0
vkey Escape 0
wait sleep 0.1
press play
""", [])
        typed[name] = plan and re.search(r"^z = (.*)$", ini + "\nz = the default", re.M).group(1)
        typed[name + "_kept"] = f"[controls]\nkeyboard_with_pad = {both}" in ini
    check("a typed Esc", typed == {"typed": "key:D, pad:leftstick", "typed_kept": True, "typed_control": "the default", "typed_control_kept": True}, str(typed))

    # 7c. the controllers' slots and the bindings with SDL's virtual controllers (host_pad_selftest)
    env = {**os.environ, "SDL_VIDEODRIVER": "dummy", "XMEN2_PAD_SELFTEST": "1"}
    r = subprocess.run([str(exe)], capture_output=True, text=True, env=env, timeout=60)
    m = re.search(r"pad selftest: (\d+) of (\d+) steps ok", r.stderr)
    check("pad selftest", r.returncode == 0 and m is not None, m.group(0) if m else r.stderr[-600:])

    # 8-11. join codes (room.cpp): host and joiners on loopback, side by side (XMEN2_ROOM_BIND: no router, no
    # firewall question; RNET_HOST_RELAY_ENDPOINT: the code's "public" address)
    def room_env(port: int, **more: str) -> dict:
        return {"XMEN2_ROOM_BIND": "127.0.0.1", "RNET_HOST_RELAY_ENDPOINT": f"127.0.0.1:{port}", **more}

    def code_game(name: str, players: int, joiners: int, port: int, host_extra: str = "", join_env: dict | None = None,
                  join_wait: str = "seated", shot: bool = False):
        """the host gets a code; `joiners` launchers paste it. -> (host result, [joiner results], code)"""
        hd = out / name / "host"
        code_file = out / name / "code.txt"
        sh = (lambda n: f"shot {shots / n}\n") if shot else (lambda n: "")
        host_script = f"""rom {rom}
tab online
mode host
field players {players}
field port {port}
{sh(f'{name}_1_host_before.bmp')}press host
wait open
code-to {code_file}
{sh(f'{name}_2_host_open.bmp')}{host_extra}"""
        h = start_case(exe, hd, host_script, room_env(port))
        t0 = time.time()
        while not code_file.exists() and h.poll() is None and time.time() - t0 < 30:
            time.sleep(0.05)
        code = code_file.read_text().strip() if code_file.exists() else ""
        js = []
        for k in range(joiners):
            jd = out / name / f"join{k + 1}"
            script = f"""rom {rom}
tab online
mode join
field code {code}
{sh(f'{name}_3_join_pasted.bmp') if k == 0 else ''}press join
wait {join_wait}
{sh(f'{name}_4_join_{join_wait}.bmp') if k == 0 else ''}"""
            js.append(start_case(exe, jd, script, room_env(port, **(join_env or {}))))
            if k + 1 < joiners:
                time.sleep(0.4)   # arrival order = seats
        return finish_case(h, hd), [finish_case(j, out / name / f"join{k + 1}") for k, j in enumerate(js)], code

    # 8. two players: the joiner gets seat 1, the host's game starts by itself once full
    hr, (jr,), code = code_game("code2", 2, 1, 7110, "wait guests1\nshot " + str(shots / "code2_2b_host_full.bmp") + "\n",
                                shot=True)
    hp, jp = hr[1], jr[1]
    ok = hp is not None and hp["netplay"] == ["--netplay", "lan", "--seat", "0", "--seats", "2", "--bind", "127.0.0.1:7110"]
    ok = ok and jp is not None and jp["netplay"][:8] == ["--netplay", "lan", "--seat", "1", "--seats", "2", "--bind", "127.0.0.1:7001"] \
        and jp["netplay"][8] == "--peer" and jp["netplay"][9].endswith(":7110")
    ok = ok and re.fullmatch(r"XM2(-[0-9A-HJKMNP-TV-Z]{1,4})+", code) is not None and "connection = code" in hr[2] \
        and f"code = {code}" in jr[2]
    check("code 2", ok, f"code {code}; host {hp and hp['netplay']}; joiner {jp and jp['netplay']}"
          + ("" if ok else f"\n{hr[0].stderr[-500:]}\n{jr[0].stderr[-500:]}"))

    # 9. four players, three in: the host's START NOW after two joined -> three seats, the seats in arrival order
    hr, jrs, code = code_game("code4", 4, 2, 7120, "wait guests2\npress host\n")
    hp = hr[1]
    jps = [j[1] for j in jrs]
    ok = hp is not None and hp["netplay"] == ["--netplay", "hub", "--seat", "0", "--seats", "3", "--bind", "127.0.0.1:7120"] \
        and hp["options"].get("players") == "3"
    ok = ok and all(p is not None for p in jps) and [p["netplay"][3] for p in jps] == ["1", "2"] \
        and all(p["netplay"][1] == "hub" and p["netplay"][5] == "3" for p in jps)
    check("code 4, start now with 3", ok, f"host {hp and hp['netplay']}; joiners {[p and p['netplay'][:6] for p in jps]}")

    # 10. mistyped codes (a character in the middle; the last one's spare bits; one left off): refused at once
    # with a reason, nothing tried
    flip = lambda c: "A" if c != "A" else "B"  # noqa: E731
    typos = [code[:9] + flip(code[9]) + code[10:], code[:-1] + ("1" if code[-1] == "0" else "0"), code[:-1]]
    bad_ok = []
    for k, bad in enumerate(typos):
        r, plan, ini = run_case(exe, out / f"badcode{k}", f"""rom {rom}
tab online
mode join
field code {bad}
press join
wait error 5
{f"shot {shots / 'code_typo.bmp'}" if k == 0 else ""}
press quit
""", [])
        bad_ok.append(plan is None and "timed out" not in r.stderr)
    check("mistyped code", all(bad_ok), f"{typos} refused: {bad_ok}")

    # 11. another version: the host refuses the joiner, which says so (XMEN2_ROOM_VERSION stands in for it)
    hr, (jr,), code = code_game("codever", 2, 1, 7130, "wait guests1 6\npress quit\n",
                                join_env={"XMEN2_ROOM_VERSION": "xmen2-native-netplay-0"}, join_wait="error")
    ok = jr[1] is None and "timed out" not in jr[0].stderr and hr[1] is None
    check("another version refused", ok, f"joiner plan {jr[1]}, host plan {hr[1]}" + ("" if ok else f"\n{jr[0].stderr[-400:]}"))

    # 12. the hand-off: two launchers settle a room, then their games (played, dummy video) connect and agree
    # on the session ("[netplay] seat I of 2 ... sealed"); then each is stopped by its own PID
    d12 = out / "handoff"
    code_file = d12 / "code.txt"
    # ... and the joiner, on a 4:3 view of its own, is told what the host's settings give it as its game starts
    h = start_case(exe, d12 / "host", f"rom {rom}\nset widescreen 20:9-gameplay\nset lives inf\ntab online\nmode host\nfield players 2\nfield port 7150\n"
                   f"shot {shots / '14_host_settings.bmp'}\npress host\n"
                   f"wait open\ncode-to {code_file}\n", room_env(7150), dry=False)
    t0 = time.time()
    while not code_file.exists() and h.poll() is None and time.time() - t0 < 30:
        time.sleep(0.05)
    code = code_file.read_text().strip() if code_file.exists() else ""
    j = start_case(exe, d12 / "join", f"rom {rom}\ntab online\nmode join\nfield code {code}\nshot {shots / '15_join_settings.bmp'}\npress join\n",
                   room_env(7150), dry=False)
    logs = {}
    time.sleep(25)   # the room (a second once full), both games' boot, the session's handshake
    sealed = {}
    for name, p in (("host", h), ("join", j)):
        if p.poll() is None:
            p.kill()   # this PID only
        so, se = p.communicate()
        logs[name] = se
        sealed[name] = re.search(r"^\[netplay\] seat \d of 2 \(lan\), sealed", se, re.M) is not None
    shown = re.findall(r"^\[netplay\] the host's settings, shown: (.*)$", logs["join"], re.M)
    check("the host's settings shown to the joiner", shown == ["20:9 WIDE GAMEPLAY, INFINITE LIVES"]
          and "settings, shown" not in logs["host"] and "widescreen=20:9-gameplay" in logs["join"], f"{shown}")
    check("code hand-off: the games connect", all(sealed.values()), f"sealed {sealed}"
          + ("" if all(sealed.values()) else f"\nhost: {logs['host'][-400:]}\njoin: {logs['join'][-400:]}"))

    pictures(shots)
    print(f"{checks[0] - len(fails)}/{checks[0]} pass; screenshots in {shots}")
    return 1 if fails else 0


if __name__ == "__main__":
    raise SystemExit(main())
