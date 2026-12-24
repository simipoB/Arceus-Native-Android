#!/usr/bin/env python3
# Sword / Shield: every field area's pipelines, made offline from the game's own files (nr_shader.c "The areas' pipelines"): a model's materials name their shaders
#   (<material>.bnsh_vsh / .bnsh_fsh in archive/field/area/shader/<area>.gfpak, by FNV-1a of the file name) and their state (CullMode, BlendMode, DepthTest,
#   DepthWrite, TextureAlphaTestEnable, CastShadow); its meshes give the vertex layout. Checked against the pipelines recorded in play (12-23): 457 of 464 the same.
# Passes: three pixel shaders = a depth pre-pass (1, or 2 under the alpha test) and the colour pass at equal depth (0); two = the colour pass alone; the shadow map
#   runs without a pixel shader, or with number 1 under the alpha test. Depth passes read the position alone, or (second choice) every input.
# Characters and Pokemon (one pixel shader): the group "common"; cutscenes, objects and the camp: a group per archive, named by its path below archive/.
# Particles (battle effects, cutscene effects, the field's): a pair of shaders and the draw's state per emitter, in the particle file: a group per file.
# File (little endian): "NRAR", version 6, areas, records, indices, layouts, links, passes, blends (u32 each); layouts of 68 bytes { stride u32, 16 x { offset u16,
#   VkFormat u16 } }; passes of 40 bytes { 5 colour formats, depth format, channel mask u32; stencil, depth clamp, alpha to coverage, front face | depth 0 to 1 << 1 u8, 2 x 4 stencil operations }; blends { 2 targets'
#   words u64, targets blended u32, spare u32 }; areas { name[92], first, count, first link, links u32 }; indices u32; links u32 (the areas a door leads to, the battle
#   backdrops first); records { vs[8], ps[8], pass, cull, dt, dw, cmp, blend, mesh (0 as the layout, 1 position only, 2-4 a particle's, 5 skinned: position, normal and
#   tangent in streams of their own), layout }. Pokémon Legends: Arceus: area_pipelines_arceus.py writes the same file.
# Usage: area_pipelines.py <RomFS> <output>    (needs lz4)
import collections, glob, hashlib, os, re, struct, sys
import lz4.block
def members(d):
    nf, ft = struct.unpack_from('<i', d, 0x10)[0], struct.unpack_from('<Q', d, 0x18)[0]
    for i in range(nf):
        l, t, u, c, p, o = struct.unpack_from('<HHIIIQ', d, ft + 24 * i); raw = d[o:o + c]
        yield i, raw if t == 0 else lz4.block.decompress(raw, uncompressed_size=u)
def folder(d):   # file name hash -> member
    nd = struct.unpack_from('<i', d, 0x14)[0]; out = {}
    for k in range(nd):
        o = struct.unpack_from('<Q', d, 0x28 + 8 * k)[0]; n = struct.unpack_from('<I', d, o + 8)[0]
        for j in range(n): h, i, _ = struct.unpack_from('<QII', d, o + 16 + 16 * j); out[h] = i
    return out
def fnv(s):
    h = 0xcbf29ce484222645
    for c in s.encode(): h = ((h ^ c) * 0x100000001b3) & 0xffffffffffffffff
    return h
def key(d, stage):   # each variation's shader key (shader_split.py skey)
    out = []; nv, pv = struct.unpack_from('<IQ', d, 0x7c)
    for v in range(nv):
        g = struct.unpack_from('<Q', d, pv + 0x40 * v + 0x10)[0]; sc = struct.unpack_from('<Q', d, g + 8 + 8 * stage)[0] if g else 0
        if not sc: out.append(None); continue
        pc, pk, nk, nc = struct.unpack_from('<QQII', d, sc + 8); c = d[pc:pc + nc]; n = struct.unpack_from('<I', c, 0x20)[0]
        out.append(hashlib.sha256(c[:n if 0x760 <= n < 0x880 else 0x880] + d[pk:pk + nk]).digest()[:8])
    return out
class T:   # a flatbuffer table
    def __init__(s, d, o):
        s.d, s.o = d, o; v = o - struct.unpack_from('<i', d, o)[0]; s.n = struct.unpack_from('<H', d, v)[0] // 2 - 2; s.f = struct.unpack_from('<%dH' % s.n, d, v + 4)
    def at(s, i): return s.o + s.f[i] if i < s.n and s.f[i] else None
    def u(s, i, f='<I'): a = s.at(i); return struct.unpack_from(f, s.d, a)[0] if a else 0
    def ref(s, i): a = s.at(i); return a + struct.unpack_from('<I', s.d, a)[0] if a else None
    def st(s, i): r = s.ref(i); n = struct.unpack_from('<I', s.d, r)[0]; return s.d[r + 4:r + 4 + n].decode()
    def tabs(s, i):
        r = s.ref(i)
        return [T(s.d, r + 4 + 4 * j + struct.unpack_from('<I', s.d, r + 4 + 4 * j)[0]) for j in range(struct.unpack_from('<I', s.d, r)[0])] if r else []
FMT = {(0, 3): (106, 12), (0, 2): (103, 8), (1, 4): (97, 8), (1, 2): (83, 4), (5, 4): (95, 8), (3, 4): (41, 4), (8, 4): (37, 4)}   # (type, components) -> VkFormat, bytes
CULL = {0: 2, 1: 1, 2: 0}; ZERO = bytes(8)
BLEND = [struct.unpack('<Q', bytes.fromhex(h))[0] for h in ('00' * 8, '2818048104000000', '1008048104000000', '00' * 8, '080c048104000000', '1018048104000000', '00' * 8, '00' * 8,
    '28180a8604000000', '28080a8204000000', '28080a820d000000', '00' * 8, '00' * 8, '1018028604000000', '00' * 8, '00' * 8)]   # (8 on: the particles')
def models(b):   # a model's materials with the vertex layouts of their meshes
    r = T(b, struct.unpack_from('<I', b, 0)[0]); use = collections.defaultdict(dict); bad = 0
    for me in r.tabs(8):
        o, l, ok = 0, [(0, 0)] * 16, 1
        for at in me.tabs(1):
            x = FMT.get((at.u(1), at.u(2)))
            if not x or at.u(0) > 15: ok = 0; break
            l[at.u(0)] = (o, x[0]); o += x[1]
        if not ok: bad += 1; continue
        for p in me.tabs(0): use[p.u(0)][(o, tuple(l))] = 1
    out = []
    for i, m in enumerate(r.tabs(6)):
        c = T(b, m.ref(20)); out.append((m.st(0), m.st(1), {t.st(0): t.u(1, '<B') for t in c.tabs(0)}, {t.st(0): t.u(1, '<i') for t in c.tabs(1)}, list(use[i])))
    return out, bad
def is_model(m):   # (the packs' other members are textures, motions, shaders)
    try: r = T(m, struct.unpack_from('<I', m, 0)[0]); return 16 <= r.o < 200 and 9 <= r.n < 32 and bool(r.f[6] and r.f[8]) and r.u(0) >> 16 in (0x1709, 0x1806, 0x1808, 0x1810, 0x1811)
    except Exception: return False
def passes(shader, sw, va, ps, skipped):   # one material's draws: [(pixel shader, pass, cull, depth test, depth write, compare, blend, position only)], and those made after them
    cu, bm, al = CULL.get(va.get('CullMode', 0), 2), va.get('BlendMode', 0), sw.get('TextureAlphaTestEnable', 0)
    dt = int(bool(sw.get('DepthTest', 1))); dw = int(bool(dt and sw.get('DepthWrite', 1))); cmp = 1 if dt else 7
    if not (0 <= bm < 8 and (not bm or BLEND[bm])): skipped['blend mode %d' % bm] += 1; return [], []
    if len(ps) == 1:
        if shader == 'SkyDomeShader': return [(ps[0], 0, cu, dt, dw, cmp, bm, 0)], []
        if not shader.startswith(('Chara', 'Poke')): skipped['one pixel shader, ' + shader] += 1; return [], []
        # characters and Pokemon: the colour pass with all three targets, now and then marked in the stencil; the shadow map skinned, so with every input
        q = [(ps[0], 1, cu, dt, dw, cmp, bm, 0)] + ([(ZERO, 3, cu, 1, 1, 1, 0, 0)] if sw.get('CastShadow') and not al else []); return q, [] if bm else [(ps[0], 6) + q[0][2:]]
    if len(ps) == 3: q = [(ps[0], 0, cu, 1, 0, 2, 0, 0), (ps[1], 2, cu, 1, 1, 1, 0, 0 if al else 1)] + ([(ps[2], 2, cu, 1, 1, 1, 0, 0)] if al else [])
    else: q = [(ps[0], 1 if bm else 0, cu, dt, dw, cmp, bm, 0)]
    if sw.get('CastShadow'): q.append((ps[1] if al else ZERO, 3, cu, 1, 1, 1, 0, 0 if al else 1))
    return q, [x[:7] + (0,) for x in q if x[7]]
QUAD, TRIM, MESH = 2, 3, 4   # (in place of "position only") a particle's mesh: a strip of four corners from the instance's data alone, a trimmed quad, a model
def secs(d, o, depth=0):   # a particle file's (VFXB) section tree: (offset, magic, size, first child, binary, children)
    while 0 <= o < len(d) - 32:
        size, ch, nx, _, bi, _, n = struct.unpack_from('<6IH', d, o + 4); yield o, d[o:o + 4], size, ch, bi, n
        if ch != 0xffffffff and depth < 6: yield from secs(d, o + ch, depth + 1)
        if nx in (0, 0xffffffff): return
        o += nx
UV = {0x1205: (83, 97), 0x1201: (77, 91), 0x0901: (16, 37), 0x1202: (78, 92), 0x0902: (17, 38), 0x1705: (103, 109)}; VF = {0x1805: 106, 0x1505: 97, 0x0e02: 65, 0x0b01: 37, 0x0b02: 38, **{k: v[0] for k, v in UV.items()}}
def particle_meshes(d, S):   # the models in the file (G3PR: a bfres and its id table) -> their layout as the particle shaders read it: position, both UVs in one, normal, colour
    U, Q, H, out = (lambda o: struct.unpack_from('<I', d, o)[0]), (lambda o: struct.unpack_from('<Q', d, o)[0]), (lambda o: struct.unpack_from('<H', d, o)[0]), {}
    for o0, m, size, ch, bi, _ in S:
        if m != b'G3PR' or not size: continue
        b = o0 + bi; c = o0 + ch; o = c + U(c + 0x14); end = c + 0x20 + U(c + 4); k = 0
        while o + 16 <= end:
            f = b + Q(b + 0x28) + k * 0x78; k += 1
            if d[f:f + 4] != b'FMDL': break
            v = b + Q(f + 0x20); at = {}
            for j in range(d[v + 0x4c]):
                a = b + Q(v + 8) + 16 * j; n = b + Q(a); at[d[n + 2:n + 2 + H(n)].decode()] = (H(a + 8), H(a + 12), H(a + 14))
            l = [(0, 0)] * 16
            for name, loc in (('_p0', 0), ('_u0', 1), ('_n0', 2), ('_c0', 3)):
                if name in at and at[name][0] in VF and not at[name][2]: l[loc] = (at[name][1], VF[at[name][0]])
            if '_u0' in at and '_u1' in at and at['_u0'][0] in UV: l[1] = (at['_u0'][1], UV[at['_u0'][0]][1])
            out[Q(o)] = (U(b + Q(v + 0x38)), tuple(l)); n = U(o + 8)
            if not n: break
            o += n
    return out
TRIMMED = (64, ((0, 109), (48, 109)) + ((0, 0),) * 14); NONE = (16, ((0, 0),) * 16)
def particles(d, skipped, arceus=False):   # a particle file's draws (its emitters' data, checked against 133 recorded pipelines): [(vs, ps, pass, ..., mesh), layout], and those over the finished picture
    S = list(secs(d, struct.unpack_from('<H', d, 0x16)[0])); g = [s for s in S if s[1] == b'GRSN']; first, second = [], []
    if not g or d[g[0][0] + g[0][4]:][:4] != b'BNSH': return first if arceus else (first, second)
    b = d[g[0][0] + g[0][4]:]; vs, ps, me = key(b, 0), key(b, 4), particle_meshes(d, S)
    for o, m, _, _, bi, _ in S:
        if m != b'EMTR': continue
        a = o + bi; v = struct.unpack_from('<I', d, a + 0x914)[0]; q = d[a + 0x898:a + 0x8a0]; model = struct.unpack_from('<Q', d, a + 0x8c8)[0]; where = d[a + 0x764]
        if v >= len(vs) or not vs[v] or not ps[v]: skipped['particle shader'] += 1; continue
        if q[0] and not BLEND[8 + (q[6] & 7)]: skipped['particle blend %d' % q[6]] += 1; continue
        if model != 2 ** 64 - 1: kind, l = MESH, me.get(model)
        elif d[a + 0x8a9]: kind, l = TRIM, TRIMMED
        else: kind, l = QUAD, NONE
        if not l: skipped['particle model'] += 1; continue
        if arceus:   # (greater depth is nearer; the forward pass 6 or the haze's 7)
            if where > 3: skipped['particle target %d' % where] += 1; continue
            first.append(((vs[v], ps[v], 7 if where in (1, 2) else 6, {0: 0, 1: 2, 2: 1}.get(q[7], 0), q[1], int(bool(q[1] and q[3])), {3: 6, 1: 4}.get(q[2], 6) if q[1] else 7, (16 if q[6] == 5 and where in (0, 3) else 8 + q[6]) if q[0] else 0, kind), l)); continue
        x = (vs[v], ps[v], {2: 1, 5: 4}.get(where, 0), {0: 0, 1: 2, 2: 1}.get(q[7], 0), q[1], int(bool(q[1] and q[3])), min(q[2], 7) if q[1] else 7, 8 + q[6] if q[0] else 0, kind)
        first.append((x, l))
        if where == 2: second.append((x[:2] + (5,) + x[3:], l))
    return first if arceus else (first, second)
def links(arc, areas):   # which areas a door, a road or a battle leads to: placement.gfpak names every object by the hash of <zone>_<object> (its AHTB tables hold
    # the names); a zone belongs to the area whose file has most of its objects, and an area's ZoneChange objects are the ones of the zones it leads to
    d = open(os.path.join(arc, 'field/resident/placement.gfpak'), 'rb').read(); mem = dict(members(d)); names = {}
    for m in mem.values():
        if m[:4] != b'AHTB': continue
        o = 8
        for _ in range(struct.unpack_from('<I', m, 4)[0]): h, l = struct.unpack_from('<QH', m, o); names[h] = m[o + 10:o + 9 + l].decode(); o += 10 + l
    zones = {s for s in names.values() if re.fullmatch(r'z_[a-z]*\d+(_[a-z]+\d+)?(onload)?', s)}
    def zone(s):
        p = s.split('_')
        for n in range(len(p), 1, -1):
            if '_'.join(p[:n]) in zones: return '_'.join(p[:n])
    of = {i: a for a in areas for i in [folder(d).get(fnv(a + '.bin'))] if i is not None}; has = {}
    for i, a in of.items(): m = mem[i]; has[a] = {names[h] for o in range(0, len(m) - 7, 4) for h in struct.unpack_from('<Q', m, o) if h in names}
    count = collections.defaultdict(collections.Counter)
    for a, v in has.items():
        for s in v:
            z = zone(s)
            if z and 'ZoneChange' not in s: count[z][a] += 1 + (s != z)
    own = {z: c.most_common(1)[0][0] for z, c in count.items()}; g = collections.defaultdict(collections.Counter)
    for a, v in has.items():
        for s in v:
            o = own.get(zone(s)) if 'ZoneChange' in s else None
            if o and o != a: g[a][o] += 1; g[o][a] += 1
    for a in areas:   # a battle's backdrop is named after its zone
        m = re.match(r'a_btl\d+_(\w+)$', a)
        for z, o in own.items() if m else ():
            if z == 'z_' + m[1] or (re.fullmatch(r'wr\d\d', m[1]) and re.fullmatch('z_' + m[1] + r'\d\d', z) and '_i' not in o): g[o][a] += 1000
    return {a: [o for o, _ in c.most_common()] for a, c in g.items()}
def write(out, areas, recs, idx, lays, lk, passes, blends, front=1, zero=0):   # (front face: 1 clockwise; zero: depth 0 to 1; as the game sets the device)
    with open(out, 'wb') as o:
        o.write(struct.pack('<4s8I', b'NRAR', 6, len(areas), len(recs), len(idx), len(lays), len(lk), len(passes), len(blends)))
        for st, l in lays: o.write(struct.pack('<I', st) + b''.join(struct.pack('<HH', *e) for e in l))
        for cf, df, st, clamp, a2c in passes: o.write(struct.pack('<7I4B', *(cf + (0,) * (5 - len(cf))), df, 0xffffffff if cf else 0xfffffff0, int(st != ''), clamp, a2c, front | zero << 1) + bytes.fromhex(st or '0000000700000007'))
        for b in blends: o.write(struct.pack('<QQII', *b, 0))
        for a in areas: o.write(struct.pack('<92s4I', a[0].encode(), *a[1:]))
        o.write(struct.pack('<%dI' % (len(idx) + len(lk)), *idx, *lk))
        for x in recs: o.write(x[0] + x[1] + bytes(x[2:]))
# (colour formats, depth format, the stencil's operations or '', depth clamp, alpha to coverage): 0 opaque, 1 blended and characters, 2 depth pre-pass, 3 shadow map, 4 heat haze, 5 over the
#   finished picture, 6 characters marked in the stencil
PASSES = [((122,), 129, '', 0, 0), ((122, 95, 37), 129, '', 0, 0), ((), 129, '', 0, 0), ((), 126, '', 0, 0), ((97,), 129, '', 0, 0), ((43,), 129, '', 0, 0), ((122, 95, 37), 129, '0002000700000007', 0, 0)]
def main(romfs, out):
    lays, recs, areas, idx = {}, {}, [], []; skipped = collections.Counter(); arc = os.path.join(romfs, 'bin', 'archive')
    def pack(f, bodies=None):   # one archive's pipelines, by how many materials ask for them
        d = open(f, 'rb').read(); F = folder(d); mem = dict(members(d)); first, second = collections.Counter(), collections.Counter(); keys = {}
        for b in bodies if bodies is not None else [m for m in mem.values() if is_model(m)]:
            ms, bad = models(b); skipped['mesh format'] += bad
            for name, shader, sw, va, use in ms:
                v, p = F.get(fnv(name + '.bnsh_vsh')), F.get(fnv(name + '.bnsh_fsh'))
                if v is None or p is None: skipped['no shader file'] += 1; continue
                if (v, p) not in keys: keys[v, p] = key(mem[v], 0)[0], key(mem[p], 4)
                vs, ps = keys[v, p]
                if not vs or None in ps or len(ps) not in (1, 2, 3): skipped['%d pixel shaders' % len(ps)] += 1; continue
                a, b2 = passes(shader, sw, va, ps, skipped)
                for l in use:
                    li = lays.setdefault(l, len(lays))
                    for q, to in ((a, first), (b2, second)):
                        for x in q: to[(vs,) + x + (li,)] += 1
        return first, second
    def group(name, first, second, by_use=False):
        k = [x for x, _ in first.most_common()] if by_use else list(first); k += [x for x in ([x for x, _ in second.most_common()] if by_use else second) if x not in first]
        if k: assert len(name) < 92; areas.append((name, len(idx), len(k))); idx.extend(recs.setdefault(x, len(recs)) for x in k)
    def effect(name, blobs):
        c = collections.Counter(), collections.Counter()
        for d in blobs:
            for q, to in zip(particles(d, skipped), c):
                for x, l in q: to[x + (lays.setdefault(l, len(lays)),)] += 1
        group(name, *c)
    files = lambda g: sorted(glob.glob(os.path.join(arc, g), recursive=True))
    rel = lambda f: os.path.relpath(f, arc).replace(os.sep, '/')[:-6]
    # every Pokemon and character: 2,100 archives, few pipelines, all of them wanted anywhere: one group, made at the start, the most shared ones first
    a, b = collections.Counter(), collections.Counter()
    for f in files('pokemon/*.gfpak') + files('chara/**/*.gfpak'): x, y = pack(f); a.update(x); b.update(y)
    group('common', a, b, True)
    for f in files('field/area/shader/*.gfpak'):
        group(rel(f), *pack(f, [open(m, 'rb').read() for m in sorted(glob.glob(os.path.join(romfs, 'bin/field/model', os.path.basename(f)[:-6], '*.gfbmdl')))]))
    for f in files('battle/effect/*.gfpak') + files('demo/res/**/*.gfpak'): effect(rel(f), [m for _, m in members(open(f, 'rb').read()) if m[:4] == b'VFXB'])
    for f in sorted(glob.glob(os.path.join(romfs, 'bin/field/effect/**/*.ptcl'), recursive=True)): effect(os.path.relpath(f, os.path.join(romfs, 'bin')).replace(os.sep, '/')[:-5], [open(f, 'rb').read()])
    com = set(idx[:areas[0][2]]) if areas and areas[0][0] == 'common' else set()
    for f in files('demo/*.gfpak') + files('field/**/*.gfpak') + files('app/**/*.gfpak') + files('battle/battle_common*.gfpak'):   # cutscenes, objects, the camp
        if '/field/area/' in f.replace(os.sep, '/'): continue
        x, y = pack(f); group(rel(f), *(collections.Counter({k: n for k, n in c.items() if recs.get(k) not in com}) for c in (x, y)))
    at = {a[0]: i for i, a in enumerate(areas)}; F = 'field/area/shader/'; near = {F + a: [at[F + x] for x in v if F + x in at] for a, v in links(arc, [a[0][len(F):] for a in areas if a[0].startswith(F)]).items()}; lk = []
    for i, a in enumerate(areas): v = near.get(a[0], []); areas[i] = a + (len(lk), len(v)); lk += v
    write(out, areas, recs, idx, lays, lk, PASSES, [(b, 0, int(b != 0)) for b in BLEND])
    print(f'{len(areas)} groups (common: {areas[0][2]}), {len(recs)} pipelines, {len(idx)} uses, {len(lk)} links between areas, {len(lays)} vertex layouts, {os.path.getsize(out)} bytes; left out: {dict(skipped)}')
if __name__ == '__main__': main(*sys.argv[1:3])
