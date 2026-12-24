#!/usr/bin/env python3
# Pokemon Legends: Arceus: the pipelines of every material and particle in the game, made offline (area_pipelines.py has the file and the method; nr_shader.c builds them).
#   The world, the Pokemon and the characters share the shaders of system_resource/gfx2: <shader>.trsha lists a key per variation of its .bnsh, { material options, system
#   options }, and a model's material file (.trmtr) gives the options: 5,574 materials ask for 166 pairs of shaders. They are the group "common", made at the start.
#   Each particle file (.ptcl, as Sword / Shield's) is a group of its own. Checked against the 912 pipelines recorded in play (12-23).
# Usage: area_pipelines_arceus.py <RomFS> <output>    (needs lz4, and pyooz for the packs: an offline tool, nothing of it is in the game)
import collections, glob, os, struct, sys
import lz4.block, ooz
from area_pipelines import T, key, particles, write, BLEND, ZERO
SEM = {(1, 0): 0, (2, 0): 1, (3, 0): 3, (5, 0): 4, (6, 0): 5, (6, 1): 7}; FMT = {51: 106, 43: 97, 48: 103, 20: 37, 54: 109}   # (a mesh's inputs: (semantic, index) -> location; format)
GB, FW, DS = (0, 43, 37, 37, 122), (122, 9), '0002000700020007'
PASSES = [(GB, 129, DS, 1, 0), ((0, 13), 126, '', 1, 0), (FW, 129, DS, 1, 0), (FW, 129, DS, 0, 0), ((), 129, DS, 1, 0), ((0, 43, 37), 129, '', 1, 0), (FW, 129, '', 0, 0), ((97,), 129, '', 0, 0), (GB, 129, DS, 1, 1), ((0, 13), 126, '', 1, 1)]   # (8, 9: 0 and 1 with alpha to coverage, how things fade in and out)
W = lambda h: struct.unpack('<Q', bytes.fromhex(h))[0]; B1 = W('0910048104000000')
BLENDS = [(0, 0, 0), (W('2818028204000000'), 0, 1), (W('1018028204000000'), B1, 3), (W('2808028204000000'), B1, 3), (W('2818028204000000'), B1, 3), (0, 0, 0), (0, 0, 0), (0, 0, 0)] + [(b, 0, int(b != 0)) for b in BLEND[8:]] + [(W('1018048604000000'), 0, 1)]
def root(d): return T(d, struct.unpack_from('<I', d, 0)[0])
def opts(r, i): return [(o.st(0), {x.st(0): j for j, x in enumerate(o.tabs(1))}, o.u(2, '<B'), o.u(5, '<B'), o.u(6)) for o in r.tabs(i)] if r.at(i) else []
def shaders(romfs):
    S = {}
    for f in glob.glob(os.path.join(romfs, 'system_resource/gfx2/shader/env/**/*.trsha'), recursive=True):
        d = open(f, 'rb').read(); r = root(d); b = open(f[:-5] + 'bnsh', 'rb').read(); v, p = key(b, 0), key(b, 4); k = ()
        if r.at(4): a = r.ref(4); k = struct.unpack_from('<%dI' % struct.unpack_from('<I', d, a)[0], d, a + 4)
        if len(k) == 2 * len(v): S[r.st(0)] = (opts(r, 2), opts(r, 3), {(k[2 * i], k[2 * i + 1]): (v[i], p[i]) for i in range(len(v))})
    return S
def value(tab, o):   # a material's options as the key's bits
    k = 0
    for n, vals, dflt, sh, m in tab: k |= (vals.get(o[n], dflt) if n in o else dflt) << sh & m
    return k
def members(d):
    nf, ft = struct.unpack_from('<i', d, 0x10)[0], struct.unpack_from('<Q', d, 0x18)[0]
    for i in range(nf):
        l, t, u, c, p, o = struct.unpack_from('<HHIIIQ', d, ft + 24 * i); b = d[o:o + c]
        if u < 4 << 20: yield b if t == 0 else bytes(ooz.decompress(b, u)) if t == 3 else lz4.block.decompress(b, uncompressed_size=u)   # (a model's own files are small; larger ones are textures and motions)
def models(romfs):   # every folder's or pack's (materials, meshes)
    for at, _, fs in os.walk(os.path.join(romfs, 'bin')):
        loose = [open(os.path.join(at, f), 'rb').read() for f in fs if f.endswith(('.trmtr', '.trmsh'))]
        for blobs in [loose] + [list(members(open(os.path.join(at, f), 'rb').read())) for f in sorted(fs) if f.endswith('.gfpak')]:
            mats, mesh = [], []
            for d in blobs:
                try:
                    if len(d) < 64 or not 4 <= struct.unpack_from('<I', d, 0)[0] < 400: continue
                    ts = root(d).tabs(1); t = ts[0]
                    if t.n >= 10 and t.at(0) and t.at(1) and t.at(4) and t.at(15):
                        mats += [(m.st(0), [(s.st(0), {o.st(0): o.st(1) if o.at(1) else '' for o in s.tabs(1)} if s.at(1) else {}) for s in m.tabs(1)], {o.st(0): o.u(1, '<i') for o in m.tabs(9)} if m.at(9) else {}, m.st(15) if m.at(15) else 'Opaque') for m in ts]
                    elif t.n >= 5 and t.at(0) and t.at(3) and t.at(4):
                        mesh += [([(a.u(1), a.u(2), a.u(3), a.u(4)) for a in v.tabs(0)], v.tabs(1)[0].u(0), [p.st(3) for p in m.tabs(4)]) for m in ts for v in m.tabs(3)[:1]]
                except (struct.error, IndexError, UnicodeDecodeError, TypeError, MemoryError, OverflowError): continue   # (not a model's file)
            if mats: yield mats, mesh
def main(romfs, out):
    S = shaders(romfs); lays, recs, areas, idx, left = {}, {}, [], [], collections.Counter(); first, second = collections.Counter(), collections.Counter(); nmat = 0
    def find(sh, o, extra={}):   # the variations of a material: (vs, ps), the plain one first, then the instanced and grass-trodden ones
        mt, sy, ks = S[sh]; k = value(mt, {**o, **extra}); bit = {n: m for n, _, _, _, m in sy}; y = value(sy, o) | bit.get('EnableDeferredRendering', 0); ctx = sum(bit.get(n, 0) for n in ('InstancingType', 'EnableGrassCollisionMap', 'ReceiveShadow'))
        return [ks[q] for q in sorted((q for q in ks if q[0] == k and q[1] & ~ctx == y & ~ctx), key=lambda q: (q[1] ^ y) & ctx)]
    for mats, mesh in models(romfs):
        use = collections.defaultdict(dict)
        for at, stride, parts in mesh:
            l = [(0, 0)] * 16
            for sem, i, f, o in at:
                if (sem, i) in SEM and f in FMT: l[SEM[sem, i]] = (o, FMT[f])
            for p in parts: use[p][(stride, tuple(l)), 5 if any(a[0] == 7 for a in at) else 0] = 1
        for name, shs, ints, mode in mats:
            nmat += 1
            for sh, o in shs:
                n = {'Standard': 'haStandard'}.get(sh, sh)
                if n not in S: left['shader ' + sh] += 1; continue
                al = o.get('EnableAlphaTest') == 'True'; q = []   # (shaders, pass, cull, dt, dw, cmp, blend), greater depth is nearer
                v = find(n, o)
                if not v: left['variation ' + sh] += 1; continue
                if n == 'Water': q = [(x, p, 2, 1, 1, 4, 0 if mode == 'Opaque' else 1) for x in v[:1] for p in (2, 3)]
                elif n == 'Transparent': q = [(x, 2, 2, 1, int(mode != 'Add'), 4, {'BlendPreMultiAlpha': 2, 'Add': 3}.get(mode, 4)) for x in v[:2]]
                elif n == 'Terrain': q = [(x, 5, 2, 1, 0, 6, 0) for x in v] + [(x, 4, 2, 1, 1, 4, 0) for x in find('TerrainZPrePass', o)]
                elif mode == 'Opaque': q = [(x, 0, c, 1, 1, 4, 0) for c in ((2, 0) if al else (2,)) for x in v]
                else: left['mode %s %s' % (sh, mode)] += 1; continue
                if ints.get('CastShadow') and n not in ('Water', 'Transparent', 'Terrain'): q += [(x, 1, c, 1, 1, 4, 0) for c in ((2, 0) if al else (2,)) for x in find('Shadow', o)]
                q += [(x[0], x[1] + 8) + x[2:] for x in q if x[1] < 2]
                for l, kind in use[name]:
                    li = lays.setdefault(l, len(lays))
                    for j, x in enumerate(q): (first if x[0] == q[0][0] or x[1] in (1, 9) else second)[x[0] + x[1:] + (kind, li)] += 1
    def group(name, k):
        if k: assert len(name) < 92; areas.append((name, len(idx), len(k), 0, 0)); idx.extend(recs.setdefault(x, len(recs)) for x in k)
    group('common', [x for x, _ in first.most_common()] + [x for x, _ in second.most_common() if x not in first])
    b = os.path.join(romfs, 'bin')
    for f in sorted(glob.glob(os.path.join(b, '**/*.ptcl'), recursive=True)):
        c = collections.Counter()
        for x, l in particles(open(f, 'rb').read(), left, True): c[x + (lays.setdefault(l, len(lays)),)] += 1
        group(os.path.relpath(f, b).replace(os.sep, '/')[:-5], list(c))
    write(out, areas, recs, idx, lays, [], PASSES, BLENDS, 0, 1)
    print(f'{nmat} materials, {len(areas)} groups (common: {areas[0][2]}), {len(recs)} pipelines, {len(idx)} uses, {len(lays)} vertex layouts, {os.path.getsize(out)} bytes; left out: {dict(left)}')
if __name__ == '__main__': main(*sys.argv[1:3])
