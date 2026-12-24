#!/usr/bin/env python3
"""One play session measured: frame rate, watts and heat over time, from the game's own log (written while playing, off the charger, no cable needed).

  python play_report.py log.txt [--fps 60] [--block 5]
  python play_report.py --pull com.nxnative.pokemonshield --serial <phone>      (the session's log from the phone, after playing)

Per block of minutes: frames shown, the share of 10 s windows that held the rate (97 % of the frames, no pause, under 2 % uneven), GPU time, watts, battery
temperature, Android's heat status. Then the first against the last block (what heat took away), and against the targets: 60 or 30 held in 95 % of the windows,
the last block no slower than the first, heat status never past 2 (moderate). Under 20 minutes off the charger the report says it is too short to judge.
"""
import argparse, re, subprocess, sys
PACE = re.compile(r"frame pacing: (\d+) frames shown in 10 s, (\d+) uneven, (\d+) pauses, mean interval ([\d.]+) ms \(target ([\d.]+) ms")
POWER = re.compile(r"\[power\] ([\d.]+) W, target -?\d+ %, rate (\d+), GPU (-?[\d.]+) ms, minute ([\d.]+), battery (-?[\d.]+) % (-?[\d.]+) C, heat (-?\d+)(.*)")
AREA = re.compile(r"area (?!next door)(\S+): (\d+) of its (\d+) pipelines made ahead in (\d+) ms")
def mean(v): return sum(v) / len(v) if v else float('nan')
def read(text):   # the windows with the [power] line that closed each: a window without one (the charger, the menu) is left out
    wins, pace, areas = [], None, 0
    for ln in text.splitlines():
        m = PACE.search(ln)
        if m: pace = (int(m[1]), int(m[2]), int(m[3]), float(m[5])); continue
        if AREA.search(ln): areas += 1
        m = POWER.search(ln)
        if m:
            if pace: wins.append(dict(shown=pace[0], uneven=pace[1], pauses=pace[2], want=10000 / pace[3], w=float(m[1]), rate=int(m[2]), gpu=float(m[3]), min=float(m[4]), pct=float(m[5]), c=float(m[6]), heat=int(m[7])))
            pace = None
    return wins, areas
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); ap.add_argument('log', nargs='?'); ap.add_argument('--pull'); ap.add_argument('--serial', default=''); ap.add_argument('--adb', default='adb')
    ap.add_argument('--fps', type=int, default=0, help="the rate to hold (default: the log's own target)"); ap.add_argument('--block', type=float, default=5); a = ap.parse_args()
    if a.pull:
        r = subprocess.run([a.adb] + (['-s', a.serial] if a.serial else []) + ['exec-out', 'cat', f'/sdcard/Android/data/{a.pull}/files/log.txt'], capture_output=True); text = r.stdout.decode('utf8', 'replace')
        if r.returncode or not text: sys.exit('no log from the phone: ' + r.stderr.decode(errors='replace'))
    elif a.log: text = open(a.log, encoding='utf8', errors='replace').read()
    else: ap.error('a log, or --pull <package>')
    wins, areas = read(text)
    if not wins: sys.exit("no measured windows: play off the charger (this build's log has one [power] line every 10 s)")
    for w in wins:
        want = a.fps * 10 if a.fps else w['want']; w['held'] = w['shown'] >= 0.97 * want and not w['pauses'] and w['uneven'] <= 0.02 * w['shown']
    blocks = {}
    for w in wins: blocks.setdefault(int(w['min'] // a.block), []).append(w)
    print(f"{'minutes':>9} {'fps':>6} {'held':>6} {'pauses':>7} {'GPU ms':>7} {'watts':>6} {'battery':>8} {'deg C':>6} {'heat':>5}"); rows = []
    for b, v in sorted(blocks.items()):
        r = (mean([w['shown'] for w in v]) / 10, 100 * mean([w['held'] for w in v]), sum(w['pauses'] for w in v), mean([w['gpu'] for w in v if w['gpu'] >= 0]), mean([w['w'] for w in v]), v[-1]['pct'], max(w['c'] for w in v), max(w['heat'] for w in v)); rows.append(r)
        print(f"{b * a.block:4.0f}-{(b + 1) * a.block:<4.0f} {r[0]:6.1f} {r[1]:5.0f}% {r[2]:7d} {r[3]:7.1f} {r[4]:6.2f} {r[5]:7.0f}% {r[6]:6.1f} {r[7]:5d}")
    mins = len(wins) / 6; held = 100 * mean([w['held'] for w in wins]); print(f"\n{mins:.0f} minutes measured, {mean([w['w'] for w in wins]):.2f} W on average, rate held in {held:.0f}% of the 10 s windows, pipelines made ahead for {areas} places")
    if mins < 20: print('too short to judge: 20 to 30 minutes off the charger are needed'); return
    f, l = rows[0], rows[-1] if len(blocks[max(blocks)]) >= 6 or len(rows) < 2 else rows[-2]
    for ok, t in ((held >= 95, f'rate held in {held:.0f}% of the time (target 95%)'), (l[0] >= f[0] * 0.98, f'last block {l[0]:.1f} fps, first {f[0]:.1f}'), (max(r[7] for r in rows) <= 2, f'highest heat status {max(r[7] for r in rows)} (target at most 2)')): print('  ok ' if ok else 'MISS ', t)
if __name__ == '__main__': main()
