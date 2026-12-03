#!/usr/bin/env python3
"""The game renderer's functions for the static recompiler: the main-module offsets of every function in gr's table (gr_hooks.inc, both stages) for one game,
one a line, for the lifter's --gr (D:/recomp/lifter/gen.py). Each of those functions' C then asks the host once (dm/host/recomp.c api_gr_fn) which host function
replaces it under the running DM_GR stage and calls it directly; the game's own code stays below it for DM_GR=0.

  python3 dm/gfx/gr/gr_recomp_list.py shield|sword|arceus|paldea > gr_<game>.txt
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
GAMES = {'shield': (1, False), 'sword': (1, True), 'arceus': (3, False), 'paldea': (4, False)}   # (gr_hooks.inc's game field; Sword = Shield's entry + its shift)


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in GAMES:
        sys.exit(__doc__)
    game, sword = GAMES[sys.argv[1]]
    ent = re.compile(r'\{\s*(\d+),\s*(\d+),\s*\{\s*(0x[0-9a-f]+),\s*(-?\d+),\s*0x[0-9a-f]+,\s*\(void \*\)(\w+),')
    offs = {}
    for line in open(os.path.join(HERE, 'gr_hooks.inc')):
        m = ent.search(line)
        if not m or int(m.group(2)) != game:
            continue
        off = int(m.group(3), 16) + (int(m.group(4)) if sword else 0)
        offs.setdefault(off, set()).add(f'{m.group(5)} (stage {m.group(1)})')
    sys.stdout.write(f'# gr_recomp_list.py {sys.argv[1]}: {len(offs)} functions\n')
    for off in sorted(offs):
        sys.stdout.write(f'{off:#x}  # {", ".join(sorted(offs[off]))}\n')


if __name__ == '__main__':
    main()
