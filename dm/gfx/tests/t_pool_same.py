#!/usr/bin/env python3
# The memory-pool functions exist twice: hle_nvn.c's, and the game renderer's own in gr/gr_nvn_pure.inc, which gr_impl gives the game first (DM_GR=2). A fix made in one of them only
#   looks done and never runs: the render-target pools without GPU memory (nr_pool_bare) and the freeing without waiting for the GPU (nr_pool_del_late) were both in hle_nvn.c alone
#   until 12-30 / 12-31. So: whatever helper one of the two asks in a function, the other must ask in the same function, or be named below with the reason.
#   python3 t_pool_same.py [gr_nvn_pure.inc hle_nvn.c]     (no files given: this tree's; no compiler needed)
import os, re, sys
HERE = os.path.dirname(os.path.abspath(__file__))
PREFIX = 'nvnMemoryPool'
# two names for one question: Arceus's and Shield's lines ask nr_pool_bare through the selector's mtl_pool_add_ex (nr_api.c nr_pool_add_ex)
SAME = {'mtl_pool_add_ex': 'nr_pool_bare'}
# asked by hle_nvn.c only, and why that is right
HLE_ONLY = {'rsel_native': 'which renderer draws: under the game renderer always the native one'}
PURE_ONLY = {}
NOT_CALLS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', '__attribute__', 'defined'}


def plain(s):
    """the code without comments, strings and character constants"""
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', lambda m: ' ' if m.group(0)[0] == '/' else '0', s, flags=re.S)


def functions(path, macro):
    """name -> the helpers it calls"""
    s = plain(open(path, encoding='utf-8').read()); out = {}
    for m in re.finditer(r'^%s(?:_NOPROTO)?\((%s\w*)\s*,' % (macro, PREFIX), s, re.M):
        i = s.index('{', m.end()); depth = 0; j = i
        while True:
            depth += {'{': 1, '}': -1}.get(s[j], 0); j += 1
            if not depth: break
        body = re.sub(r'\bextern\b[^;]*;', ' ', s[i:j])   # (a declaration is no call)
        out[m.group(1)] = {SAME.get(n, n) for n in re.findall(r'\b([A-Za-z_]\w*)\s*\(', body)} - NOT_CALLS
    return out


def main():
    files = sys.argv[1:3] if len(sys.argv) > 2 else [os.path.join(HERE, '..', 'gr', 'gr_nvn_pure.inc'), os.path.join(HERE, '..', 'nvn', 'hle_nvn.c')]
    pure, hle = functions(files[0], 'GRN'), functions(files[1], 'NVN'); bad = 0
    both = sorted(set(pure) & set(hle))
    if 'nvnMemoryPoolInitialize' not in both or 'nvnMemoryPoolFinalize' not in both:
        print('FAIL: the memory pools\' functions were not found: %d in gr_nvn_pure.inc, %d in hle_nvn.c' % (len(pure), len(hle))); return 1
    for f in both:
        for names, where, other, ok in ((hle[f] - pure[f], 'hle_nvn.c', 'gr_nvn_pure.inc', HLE_ONLY), (pure[f] - hle[f], 'gr_nvn_pure.inc', 'hle_nvn.c', PURE_ONLY)):
            for n in sorted(names):
                if n in ok: print('ok: %s asks %s in %s only: %s' % (f, n, where, ok[n])); continue
                bad += 1; print('FAIL: %s asks %s in %s, not in %s%s' % (f, n, where, other, ': the game renderer never runs it' if where == 'hle_nvn.c' else ''))
    print('SUMMARY: %s (%d functions in both files, %d more in hle_nvn.c alone)' % ('FAILED' if bad else 'all right', len(both), len(set(hle) - set(pure))))
    return 1 if bad else 0


sys.exit(main())
