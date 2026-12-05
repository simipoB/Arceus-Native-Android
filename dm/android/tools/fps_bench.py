#!/usr/bin/env python3
"""Locked-frame-rate bench on a phone over adb: one game, from its save into gameplay, A/B legs of env.txt settings, gameplay windows only.

Each leg: wait for the phone to cool (thermal status <= 1), write env.txt (the leg's settings first: env.txt is first-value-wins; the player's own env.txt
after them, kept untouched in env.txt.fpsbench and put back at the end, also after an error or Ctrl-C), start the app, tap through the setup screen and the
game's title / Continue (only while our app is in front: a tap that would land on another app relaunches ours instead), let the field settle, then measure.
Only log lines written after that point count (boot, loading and the title screen never do). Per 10-s window the native renderer's "frame pacing" line
(frames shown, uneven, pauses) and "gpu time per submission"; a window is locked when it showed at least 97 % of the target's frames with no pause and
under 2 % uneven. Legs run interleaved (A B A B ...) so heat and time of day fall on both.

  python fps_bench.py --game shield --legs "base:" "mid:DM_QUALITY_TIER=mid" --reps 2 --out C:/somewhere
  python fps_bench.py --game violet --legs "auto:" "fixed:DM_NR_RES_SCALE=1" --fps 60

Taps are fractions of the screen (landscape), measured on a Galaxy S25+; --dry-run prints the plan without touching the phone. Output: <out>/<game>-<leg>-<rep>.log
(the gameplay part of the log), .full.log (all of it), .png (the screen at the end), summary.json, and a table on stdout.
"""
import argparse, json, os, re, shutil, statistics, subprocess, sys, time

GAMES = {
    # package, files folder (relative to /sdcard/Android/data/<package>/files), setup-screen Play tap, wait after it (s), Continue taps (fraction, count, gap s)
    "shield": dict(pkg="com.nxnative.pokemonshield", sub="", setup=(0.3615, 0.7729), boot=55, cont=((0.8766, 0.6972), 3, 12)),
    "sword":  dict(pkg="com.nxnative.pokemonsword", sub="", setup=(0.3615, 0.7729), boot=55, cont=((0.8766, 0.6972), 3, 12)),
    "arceus": dict(pkg="com.nxnative.arceus", sub="", setup=(0.3615, 0.7729), boot=60, cont=((0.8676, 0.5306), 2, 12)),
    # Scarlet set up inside the Violet app (one build for both: package Violet's, files of the title under its id)
    "scarlet": dict(pkg="com.nxnative.pokemonviolet", sub="0100A3D008C5C000", setup=(0.6372, 0.7729), boot=95, cont=((0.8766, 0.6972), 5, 12)),
    "violet":  dict(pkg="com.nxnative.pokemonviolet", sub="01008F6008C5E000", setup=(0.6372, 0.7729), boot=95, cont=((0.8766, 0.6972), 5, 12)),
}
RE_PACE = re.compile(r"frame pacing: (\d+) frames shown in 10 s, (\d+) uneven, (\d+) pauses, mean interval ([\d.]+) ms \(target ([\d.]+) ms")
RE_GPU = re.compile(r"gpu time per submission: p50 ([\d.]+) / p95 ([\d.]+)")
RE_KEEP = re.compile(r"frame pacing:|gpu time per submission|timing up to|fps guard|heat guard|resolution scale|quality tier|graphics auto|\[RED\]")


class Phone:
    def __init__(self, adb, serial, dry):
        self.base = [adb] + (["-s", serial] if serial else []); self.dry = dry; self.w = self.h = 0

    def sh(self, cmd, check=False):
        if self.dry: print("  adb shell", cmd); return ""
        r = subprocess.run(self.base + ["shell", cmd], capture_output=True)
        if check and r.returncode: raise RuntimeError("adb shell %s: %s" % (cmd, r.stderr.decode(errors="replace").strip()))
        return r.stdout.decode(errors="replace")

    def raw(self, *args):
        if self.dry: print("  adb", *args); return b""
        return subprocess.run(self.base + list(args), capture_output=True).stdout

    def size(self):
        if self.dry: self.w, self.h = 3120, 1440; return
        m = re.findall(r"(\d+)x(\d+)", self.sh("wm size"))
        if not m: raise RuntimeError("wm size gave nothing: is the phone connected?")
        a, b = map(int, m[-1]); self.w, self.h = max(a, b), min(a, b)   # (landscape: the games run in it)

    def front(self, pkg, activity=""):
        if self.dry: return True
        top = self.sh("dumpsys activity activities | grep -m1 topResumedActivity")
        return (pkg + "/") in top and activity in top

    def launch(self, pkg): self.sh("monkey -p %s -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1" % pkg)

    def tap(self, pkg, frac, activity=""):
        for _ in range(3):
            if self.front(pkg, activity): self.sh("input tap %d %d" % (round(frac[0] * self.w), round(frac[1] * self.h))); return True
            if activity and self.front(pkg): return False   # (ours, another screen: not this tap's)
            print("  (our app is not in front: relaunching it)"); self.launch(pkg); time.sleep(8)
        return False

    def thermal(self):
        m = re.search(r"Thermal Status:\s*(\d)", self.sh("dumpsys thermalservice | grep -m1 'Thermal Status'"))
        return int(m.group(1)) if m else -1

    def file_size(self, path):
        s = self.sh("stat -c %%s %s 2>/dev/null" % path).strip()
        return int(s) if s.isdigit() else 0


def parse(text, fps):
    """Windows from the gameplay part of a log: per 10 s, frames shown / uneven / pauses, and the GPU line that came before it"""
    want = 10000.0 / (1000.0 / fps)
    wins, gpu = [], None
    for ln in text.splitlines():
        g = RE_GPU.search(ln)
        if g: gpu = (float(g.group(1)), float(g.group(2))); continue
        p = RE_PACE.search(ln)
        if p:
            shown, uneven, pauses = int(p.group(1)), int(p.group(2)), int(p.group(3))
            locked = shown >= 0.97 * want and pauses == 0 and uneven <= 0.02 * shown
            wins.append(dict(shown=shown, uneven=uneven, pauses=pauses, mean_ms=float(p.group(4)), target_ms=float(p.group(5)),
                             gpu_p50=gpu[0] if gpu else None, gpu_p95=gpu[1] if gpu else None, locked=locked))
    return wins


def summary(wins):
    if not wins: return dict(windows=0)
    med = lambda k: statistics.median([w[k] for w in wins if w[k] is not None]) if any(w[k] is not None for w in wins) else None
    return dict(windows=len(wins), locked=sum(w["locked"] for w in wins), shown_med=med("shown"), uneven=sum(w["uneven"] for w in wins),
                pauses=sum(w["pauses"] for w in wins), gpu_p50_med=med("gpu_p50"), gpu_p95_med=med("gpu_p95"))


def leg_env(spec):
    name, _, rest = spec.partition(":")
    kv = [x for x in rest.replace(",", " ").split() if "=" in x]
    if not name or not re.fullmatch(r"[A-Za-z0-9_.-]+", name): raise SystemExit("leg %r: name:KEY=V KEY=V ... (a name of letters, digits, _ . -)" % spec)
    return name, kv


def run_leg(ph, g, d, name, kv, rep, a, out):
    env, keep = d + "/env.txt", d + "/env.txt.fpsbench"
    log = d + "/log.txt"
    for i in range(30):   # cool first: a hot phone measures the heat, not the setting
        st = ph.thermal()
        if st <= 1 or a.no_cool: break
        if i == 0: print("  cooling (thermal status %d)" % st)
        time.sleep(60)
    keys = "|".join(re.escape(k.split("=", 1)[0]) for k in kv)
    head = "".join("%s\\n" % k for k in kv)
    # the leg's settings first, then the player's own lines (theirs for the same keys left out, so the file stays readable)
    ph.sh("{ printf '%s'; %s %s; } > %s; rm -f %s" % (head, ("grep -vE '^(%s)=' " % keys) if keys else "cat ", keep, env, log), check=True)
    ph.sh("am force-stop %s; svc power stayon true; input keyevent KEYCODE_WAKEUP" % g["pkg"]); time.sleep(2)
    ph.launch(g["pkg"]); time.sleep(8)
    if ph.front(g["pkg"], "SetupActivity"): ph.tap(g["pkg"], g["setup"], "SetupActivity")
    time.sleep(g["boot"])
    (cx, cy), n, gap = g["cont"]
    for _ in range(n):
        if not ph.tap(g["pkg"], (cx, cy)): print("  WARNING: could not tap Continue with our app in front")
        time.sleep(gap)
    time.sleep(a.settle)
    mark = ph.file_size(log)   # gameplay starts here: nothing before it counts
    if a.walk:   # a loop on the left stick (fractions of the screen), as the field runs with the camera moving
        for dx, dy, ms in ((0, -0.17, 9000), (0.08, 0, 4000), (0, -0.17, 9000), (-0.08, 0, 4000), (0, 0.17, 9000)):
            if ph.front(g["pkg"]):
                x0, y0 = 0.1667 * ph.w, 0.7313 * ph.h
                ph.sh("input swipe %d %d %d %d %d" % (x0, y0, x0 + dx * ph.w, y0 + dy * ph.h, ms))
        time.sleep(max(0, a.secs - 35))
    else:
        time.sleep(a.secs)
    if not ph.front(g["pkg"]): print("  WARNING: our app was not in front at the end: this leg may not be gameplay")
    tag = "%s-%s-%d" % (a.game, name, rep)
    if not a.dry_run:
        open(os.path.join(out, tag + ".png"), "wb").write(ph.raw("exec-out", "screencap", "-p"))
        whole = ph.raw("exec-out", "cat", log)
        open(os.path.join(out, tag + ".full.log"), "wb").write(whole)   # (boot lines too: the quality tier, the renderer, the patches applied)
        full = whole[mark:].decode(errors="replace")
        open(os.path.join(out, tag + ".log"), "w", encoding="utf-8").write(full)
        boot = [ln for ln in whole[:mark].decode(errors="replace").splitlines() if "quality tier" in ln or "[rsel]" in ln]
    else:
        full, boot = "", []
    ph.sh("am force-stop %s" % g["pkg"])
    wins = parse(full, a.fps)
    s = summary(wins); s.update(leg=name, rep=rep, env=kv, thermal_end=ph.thermal(), boot=boot, notes=[ln for ln in full.splitlines() if RE_KEEP.search(ln) and "frame pacing" not in ln][-8:])
    return s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, choices=sorted(GAMES))
    ap.add_argument("--legs", nargs="+", default=["base:"], help='name:KEY=V KEY=V ... ("base:" = the player\'s env.txt alone)')
    ap.add_argument("--reps", type=int, default=1)
    ap.add_argument("--secs", type=int, default=90, help="gameplay seconds measured per leg")
    ap.add_argument("--settle", type=int, default=20, help="seconds in the field before measuring")
    ap.add_argument("--fps", type=int, default=30, choices=(30, 60))
    ap.add_argument("--walk", action="store_true", help="walk a loop while measuring (Sword / Shield layout)")
    ap.add_argument("--no-cool", action="store_true")
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", ""))
    ap.add_argument("--adb", default=shutil.which("adb") or os.path.expanduser("~/AppData/Local/Android/Sdk/platform-tools/adb.exe"))
    ap.add_argument("--pkg", help="another package for the game (a personal build)")
    ap.add_argument("--out", default="fps_bench_out")
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    g = dict(GAMES[a.game]); g["pkg"] = a.pkg or g["pkg"]
    legs = [leg_env(s) for s in a.legs]
    if len({n for n, _ in legs}) != len(legs): raise SystemExit("two legs with one name")
    os.makedirs(a.out, exist_ok=True)
    ph = Phone(a.adb, a.serial, a.dry_run); ph.size()
    d = "/sdcard/Android/data/%s/files%s" % (g["pkg"], "/" + g["sub"] if g["sub"] else "")
    env, keep = d + "/env.txt", d + "/env.txt.fpsbench"
    # the player's env.txt kept once: a copy left by a run that died is the original (this run's would be a leg's)
    ph.sh("[ -f %s ] || cp %s %s 2>/dev/null || : > %s" % (keep, env, keep, keep), check=True)
    res = []
    try:
        for rep in range(1, a.reps + 1):
            for name, kv in legs:
                print("== %s %s rep %d: %s" % (a.game, name, rep, " ".join(kv) or "(the player's env.txt)"), flush=True)
                s = run_leg(ph, g, d, name, kv, rep, a, a.out); res.append(s)
                if s["windows"]:
                    print("   %d/%d windows locked at %d; frames shown median %s; uneven %d; pauses %d; GPU p50 %s / p95 %s ms" % (s["locked"], s["windows"], a.fps,
                          s["shown_med"], s["uneven"], s["pauses"], s["gpu_p50_med"], s["gpu_p95_med"]), flush=True)
                else:
                    print("   no frame-pacing lines in gameplay (the native renderer not in use, or not in gameplay)", flush=True)
    finally:
        ph.sh("cp %s %s && rm -f %s; am force-stop %s" % (keep, env, keep, g["pkg"]))
        print("env.txt put back")
        json.dump(dict(game=a.game, fps=a.fps, secs=a.secs, legs=res), open(os.path.join(a.out, "summary.json"), "w"), indent=1)
    print("\n%-14s %8s %8s %8s %7s %8s %8s" % ("leg", "locked", "shown", "uneven", "pauses", "gpu p50", "gpu p95"))
    for name, _ in legs:
        rs = [r for r in res if r["leg"] == name and r["windows"]]
        if not rs: print("%-14s %8s" % (name, "-")); continue
        lk, wn = sum(r["locked"] for r in rs), sum(r["windows"] for r in rs)
        f = lambda k: "%.2f" % statistics.median([r[k] for r in rs if r[k] is not None]) if any(r[k] is not None for r in rs) else "-"
        print("%-14s %8s %8s %8d %7d %8s %8s" % (name, "%d/%d" % (lk, wn), f("shown_med"), sum(r["uneven"] for r in rs), sum(r["pauses"] for r in rs), f("gpu_p50_med"), f("gpu_p95_med")))


if __name__ == "__main__":
    main()
