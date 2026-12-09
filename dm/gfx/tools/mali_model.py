#!/usr/bin/env python3
# mali_model.py <DM_NR_MM folder> [--gpu G57MC2,G615MC6,G720MC7] [--top 25] [--json out.json]
#   What a frame captured by DM_NR_MM=<folder> (nr_mm.c, PC golden players) would cost on Arm's Mali GPUs, without a Mali phone:
#   - each shader through Arm's Mali Offline Compiler (malioc, Arm Performance Studio; MALIOC=<path> or ~/arm-ps/*/mali_offline_compiler/malioc), cycles per thread;
#   - per draw: fragment shader runs x fragment cycles, vertex shader runs x (position + varying) cycles (counts from the capture's pipeline-statistics queries);
#   - per pass: attachment traffic to memory (loads, stores, resolves), the tile buffer's colour bits per pixel;
#   - then the tile-memory candidates: stores nothing reads again, a load right after a store of the same image, an image a pass samples that the pass before
#     wrote at the same size (kept in tile memory: subpass / input attachment), draws with no primitive left (vertex work for nothing).
# Times are an ESTIMATE for ranking (GPU clocks, bandwidth and tile budgets below are assumptions, marked so); the shader cycles are Arm's own numbers.
# Not modelled: texture fetch bandwidth, hidden surface removal (FPK: overdraw is counted in full), depth-only fragments (no fragment shader: counted 0 on the PC).
import os, sys, json, glob, subprocess, argparse, collections
from concurrent.futures import ThreadPoolExecutor

GPUS = {   # cores, clock MHz, memory GB/s actually reached, tile buffer colour bits per pixel at full tile size, pixels per clock per core (ASSUMPTIONS, see the header)
    'G57MC2':  dict(core='Mali-G57',  cores=2, mhz=950,  gbs=10.0, tile_bpp=128, ppc=1, pass_us=30),   # Helio G99 / Dimensity 700 class
    'G615MC6': dict(core='Mali-G615', cores=6, mhz=1400, gbs=25.0, tile_bpp=256, ppc=2, pass_us=20),   # Dimensity 8300 class (players' white-screen phones)
    'G720MC7': dict(core='Mali-G720', cores=7, mhz=1300, gbs=30.0, tile_bpp=256, ppc=2, pass_us=20),   # Dimensity 8400 class
    'G720MC12': dict(core='Immortalis-G720', cores=12, mhz=1300, gbs=40.0, tile_bpp=256, ppc=2, pass_us=20),   # Dimensity 9300 class
}
# Per-pass fixed costs (ASSUMPTIONS, not measured on a Mali): pass_us above, each render pass's fragment job start and the drain between a pass and the next that
#   reads it (the GPU idles between dependent jobs); TILE_CYC clocks per 16x16 tile (tile list read, write-back setup) even for an empty tile; a pass of fewer
#   tiles than cores keeps only that many cores busy (a 64x64 cube face: 16 tiles). Off with --no-fixed (the older model)
TILE_CYC = 64
FIXED = True
LOAD, CLEAR, DONTCARE = 0, 1, 2
AFBC = 0.6   # (ASSUMPTION) Arm frame buffer compression: bytes moved for formats of 4 bytes a texel or less, as a share of the raw size
STORE, ST_DONTCARE, ST_NONE = 0, 1, 1000301000

def fmt_bytes(f):
    if 9 <= f <= 15 or f == 127: return 1
    if 16 <= f <= 22 or 70 <= f <= 76 or f in (2, 3, 4, 5, 6, 7, 8, 124): return 2
    if 84 <= f <= 90: return 6
    if 91 <= f <= 97 or 101 <= f <= 103 or f == 130: return 8
    if 104 <= f <= 106: return 12
    if 107 <= f <= 109: return 16
    if f == 128: return 3
    return 4
def is_depth(f): return 124 <= f <= 130

def parse(path, frame=None):   # frame: None all; -1 the last (after the last "frame" line, golden_play DM_GOLDEN_REPEAT); k the k-th
    passes, draws, disps, xfers = collections.OrderedDict(), [], [], collections.Counter()
    lines = open(path).read().split("\n")
    if frame is not None:
        marks = [i for i, l in enumerate(lines) if l == "frame"]
        if marks: k = marks[frame] if frame < 0 else marks[frame - 1] if frame > 0 else -1; nxt = [m for m in marks if m > k]; seg = lines[k + 1:nxt[0] if nxt else len(lines)]; ids = {l.split()[1] for l in seg if l.startswith("pass ")}; lines = [l for l in seg if not l.startswith("draw ")] + [l for l in lines if l.startswith("draw ") and l.split()[1] in ids]   # (draw counts are written at the submission end, maybe after the next mark: by their pass)
    for ln in lines:
        t = ln.split()
        if not t: continue
        if t[0] == 'pass':
            passes[int(t[1])] = dict(id=int(t[1]), kind=t[3], area=(int(t[5]), int(t[6]), int(t[7]), int(t[8])), att=[], samp={}, draws=[])
        elif t[0] == 'att':
            p = passes.get(int(t[1]))
            if p is not None: p['att'].append(dict(role=t[2], fmt=int(t[3]), w=int(t[4]), h=int(t[5]), s=int(t[6]), ld=int(t[7]), st=int(t[8]), img=t[9], resolve='resolve' in t[10:],
                                                   layers=next((int(x[1:]) for x in t[10:] if x[:1] == 'L'), 1)))   # (L<n>: a layered view, nr_mm.c)
        elif t[0] == 'samp':
            p = passes.get(int(t[1]))
            if p is not None: p['samp'][t[2]] = int(t[3])
        elif t[0] == 'draw':
            d = dict(pass_=int(t[1]), vs=t[2], fs=t[3], vsinv=int(t[4]), prims=int(t[5]), fsinv=int(t[6])); draws.append(d)
            p = passes.get(d['pass_'])
            if p is not None: p['draws'].append(d)
        elif t[0] == 'disp': disps.append(dict(x=int(t[1]), y=int(t[2]), z=int(t[3]), cs=t[4]))
        elif t[0] == 'xfer': xfers[t[1]] += int(t[2])
    return passes, draws, disps, xfers

def find_malioc():
    m = os.environ.get('MALIOC')
    if m: return m
    c = sorted(glob.glob(os.path.expanduser('~/arm-ps/*/mali_offline_compiler/malioc')))
    if not c: sys.exit('no malioc: set MALIOC (Arm Performance Studio, mali_offline_compiler/malioc)')
    return c[-1]

def malioc_one(mo, core, spv, stage, out):
    if not os.path.exists(out):
        r = subprocess.run([mo, '-c', core, '--vulkan', '--' + stage, '--spirv', '--format', 'json', spv], capture_output=True, text=True)
        txt = r.stdout if r.returncode == 0 and r.stdout.strip().startswith('{') else json.dumps({'error': (r.stderr or r.stdout)[-400:]})
        with open(out, 'w') as f: f.write(txt)
    with open(out) as f: d = json.load(f)
    if 'error' in d: return None
    s = d['shaders'][0]; names = [p['name'] for p in s['hardware']['pipelines']]
    def bound(perf, alt=None, nm=None):   # the busiest pipe; arithmetic as its total (a path malioc can not bound, loops: None, the total instead)
        cc = dict(zip(nm or names, perf['cycle_count']))   # (the variant's own pipeline order: it differs from the hardware list's)
        if alt is not None and any(v is None for k, v in cc.items() if k in ('arith_total', 'load_store', 'varying', 'texture')): return bound(alt, None, nm)
        return max((v or 0) for k, v in cc.items() if k in ('arith_total', 'load_store', 'varying', 'texture')), cc
    cyc, tex, ls, ar, h16 = 0.0, 0.0, 0.0, 0.0, None
    for v in s['variants']:
        pf = v['performance']; nm = pf.get('pipelines'); lo, cl = bound(pf['longest_path_cycles'], pf['total_cycles'], nm); sh, _ = bound(pf['shortest_path_cycles'], pf['total_cycles'], nm)
        cyc += (lo + sh) / 2; tex += cl.get('texture', 0); ls += cl.get('load_store', 0); ar += cl.get('arith_total', 0)
        for p in v.get('properties', []):
            if p['name'] == 'fp16_arithmetic': h16 = p['value']
    props = {p['name']: p['value'] for p in s.get('properties', [])}
    return dict(cyc=cyc, tex=tex, ls=ls, arith=ar, fp16=h16, late_zs=props.get('uses_late_zs_test', False) or props.get('uses_late_zs_update', False),
                discard=props.get('modifies_coverage', False), variants=[v['name'] for v in s['variants']])

def shader_costs(folder, core, need):
    mo = find_malioc(); od = os.path.join(folder, 'malioc', core); os.makedirs(od, exist_ok=True)
    jobs = {(h, st): (os.path.join(folder, h + '.spv'), os.path.join(od, '%s.%s.json' % (h, st))) for h, st in need if os.path.exists(os.path.join(folder, h + '.spv'))}
    res = {}
    with ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        futs = {k: ex.submit(malioc_one, mo, core, spv, k[1], out) for k, (spv, out) in jobs.items()}
        for k, f in futs.items(): res[k] = f.result()
    return res

def spv_local_size(path):   # OpExecutionMode %main LocalSize x y z
    try: w = open(path, 'rb').read()
    except OSError: return 64
    import struct
    n = len(w) // 4; a = struct.unpack('<%dI' % n, w[:n * 4]); i = 5
    while i < n:
        op, wc = a[i] & 0xffff, a[i] >> 16
        if wc == 0: break
        if op == 16 and wc >= 6 and a[i + 2] == 17: return a[i + 3] * a[i + 4] * a[i + 5]
        i += wc
    return 64

def model(folder, gpu, top, jout, frame=None):
    G = GPUS[gpu]; passes, draws, disps, xfers = parse(os.path.join(folder, 'frame.txt'), frame)
    need = set()
    for d in draws:
        if d['vs'] != '0' * 16: need.add((d['vs'], 'vertex'))
        if d['fs'] != '0' * 16: need.add((d['fs'], 'fragment'))
    for d in disps:
        if d['cs'] != '0' * 16: need.add((d['cs'], 'compute'))
    sc = shader_costs(folder, G['core'], need)
    failed = sorted({k for k, v in sc.items() if v is None})
    hz = G['mhz'] * 1e6; cores = G['cores']; bw = G['gbs'] * 1e9
    ms = lambda cyc: 1e3 * cyc / (cores * hz)
    msb = lambda b: 1e3 * b / bw

    # which images later passes load or sample (stores nobody reads: candidates); the last pass's targets count as used (shown)
    order = list(passes.values())
    later_use = {}   # image -> index of the first later use, per pass index computed on the fly
    uses = collections.defaultdict(list)   # image -> [(pass index, 'load' | 'samp')]
    for i, p in enumerate(order):
        for a in p['att']:
            if a['ld'] == LOAD: uses[a['img']].append((i, 'load'))
        for im in p['samp']: uses[im].append((i, 'samp'))
    def used_after(img, i): return any(j > i for j, _ in uses.get(img, ()))

    rows, tot = [], collections.Counter()
    cand = collections.defaultdict(list)
    shader_tot = collections.Counter()
    for i, p in enumerate(order):
        aw, ah = p['area'][2], p['area'][3]; px = aw * ah
        fcyc = vcyc = 0.0; fsinv = vsinv = 0; dead_v = 0.0; ndead = 0
        for d in p['draws']:
            f = sc.get((d['fs'], 'fragment')); v = sc.get((d['vs'], 'vertex'))
            fc = d['fsinv'] * (f['cyc'] if f else 0); vc = d['vsinv'] * (v['cyc'] if v else 0)
            fcyc += fc; vcyc += vc; fsinv += d['fsinv']; vsinv += d['vsinv']
            if f: shader_tot[('fs', d['fs'])] += fc
            if v: shader_tot[('vs', d['vs'])] += vc
            if d['prims'] == 0 and d['vsinv'] > 0: dead_v += vc; ndead += 1
        rb = wb = 0; cbits = 0
        dimg = {a['img'] for a in p['att'] if a['role'] == 'd'}
        def nbytes(a):   # bytes one load or store of it moves (a stencil aspect of a combined depth / stencil image: counted with the depth)
            if a['role'] == 's' and a['img'] in dimg: return 0
            return px * a['layers'] * fmt_bytes(a['fmt']) * max(a['s'], 1) * (AFBC if fmt_bytes(a['fmt']) <= 4 else 1.0)
        for a in p['att']:
            b = nbytes(a)
            if not a['resolve'] and a['role'] != 's': cbits += 0 if is_depth(a['fmt']) else fmt_bytes(a['fmt']) * 8 * max(a['s'], 1)
            if a['ld'] == LOAD and not a['resolve']: rb += b
            if a['st'] == STORE or a['resolve']: wb += b
            if b and a['st'] == STORE and not a['resolve'] and not used_after(a['img'], i) and i != len(order) - 1:
                cand['store_unused'].append((msb(b), p['id'], '%s %s %dx%d fmt %d: stored, never loaded or sampled again this frame' % (a['role'], a['img'], aw, ah, a['fmt'])))
        # a load right after the pass before stored the same image (77's pass merging covers same-target splits: listed for the count)
        if i > 0:
            prev = order[i - 1]; pst = {a['img'] for a in prev['att'] if a['st'] == STORE}
            same = sorted((a['role'], a['img']) for a in p['att']) == sorted((a['role'], a['img']) for a in prev['att'])
            self_read = [a for a in p['att'] if a['img'] in p['samp']]
            pb = sum(2 * nbytes(a) for a in p['att'] if a['ld'] == LOAD and a['img'] in pst)
            if pb:
                fr = sum(d['fsinv'] for d in p['draws'])
                if same and self_read:   # same targets again, and its draws sample them (12-08 Arceus: the splits were particle dispatches, fixed by DM_GR_HOIST, not the reads)
                    cand['hazard_split'].append((msb(pb), p['id'], '%d draws, %d fragments: samples its own %s, so a new pass on the same targets (store + load)' %
                                                 (len(p['draws']), fr, '/'.join(sorted({a['role'] for a in self_read})))))
                else:
                    cand['store_then_load'].append((msb(pb), p['id'], 'stored by pass %d, loaded again here%s (%d draws, %d fragments)' % (prev['id'], ' (same targets)' if same else '', len(p['draws']), fr)))
        # tile-local reads: this pass samples an image the pass before drew at this pass's size (G-buffer -> lighting): keep it in tile memory
        if i > 0:
            prev = order[i - 1]
            for a in prev['att']:
                if a['img'] in p['samp'] and (a['w'], a['h']) == (aw, ah) and p['area'][:2] == (0, 0):
                    b = nbytes(a) if a['role'] != 's' else 0; save = b + (b if not used_after(a['img'], i) else 0)   # its texture read, and its store when nothing later reads it
                    cand['tile_local'].append((msb(save), p['id'], '%s %s %dx%d fmt %d: drawn by pass %d, sampled here (%d draws)%s' % (a['role'], a['img'], aw, ah, a['fmt'], prev['id'], len(p['draws']),
                                              '' if used_after(a['img'], i) else '; nothing reads it after: its store goes too')))
        if cbits > G['tile_bpp']: cand['tile_over'].append((0.0, p['id'], '%d colour bits per pixel > %d: Mali halves the tile size (more tiles, more per-tile cost)' % (cbits, G['tile_bpp'])))
        if ndead: cand['dead_vertex'].append((ms(dead_v), p['id'], '%d draws with no primitive left after clipping / culling still run their vertex shaders' % ndead))
        tiles = max(1, -(-aw // 16) * -(-ah // 16)) * (2 if cbits > G['tile_bpp'] else 1) * max([a['layers'] for a in p['att']] or [1])   # (over the tile budget: half-size tiles, twice as many; a layered pass: each layer's tiles)
        ec = min(cores, tiles) if FIXED else cores
        floor = fsinv / (G['ppc'] * ec * hz) * 1e3
        core_ms = max(1e3 * fcyc / (ec * hz), floor); bw_ms = msb(rb + wb)
        fixed = (G['pass_us'] / 1e3 + 1e3 * tiles * TILE_CYC / (ec * hz)) if FIXED else 0.0
        t = max(core_ms, bw_ms) + fixed
        rows.append(dict(id=p['id'], area='%dx%d' % (aw, ah), draws=len(p['draws']), frag_ms=ms(fcyc), vert_ms=ms(vcyc), bw_ms=bw_ms, rb=rb, wb=wb, cbits=cbits, t=t, fixed=fixed, tiles=tiles,
                         bound='bandwidth' if bw_ms > core_ms else 'shader'))
        tot['fixed_ms'] += fixed; tot['frag_ms'] += ms(fcyc); tot['pass_ms'] += t; tot['vert_ms'] += ms(vcyc); tot['rb'] += rb; tot['wb'] += wb; tot['fsinv'] += fsinv; tot['vsinv'] += vsinv
    # runs of small passes back to back (a cube map's faces and mips, a blur chain: each pays the fixed costs; one pass with several views / layers, or a compute
    #   dispatch, pays them once): 3+ consecutive passes of at most 256x256, their fixed costs past the first as the saving
    run = []
    def run_end():
        if len(run) >= 3:
            f = sum(r['fixed'] for r in run[1:]); tt = sum(r['t'] + r['vert_ms'] for r in run)
            cand['small_runs'].append((f, run[0]['id'], '%d passes %d..%d (%s): %.2f ms in all, %.2f of it fixed costs; %d draws' % (len(run), run[0]['id'], run[-1]['id'],
                                       ', '.join(sorted({r['area'] for r in run}, key=lambda a: -int(a.split('x')[0]))[:4]), tt, sum(r['fixed'] for r in run), sum(r['draws'] for r in run))))
        run.clear()
    for r in rows:
        w_, h_ = (int(v) for v in r['area'].split('x'))
        if w_ <= 256 and h_ <= 256: run.append(r)
        else: run_end()
    run_end()
    comp = 0.0
    for d in disps:
        c = sc.get((d['cs'], 'compute'))
        if c: comp += d['x'] * d['y'] * d['z'] * spv_local_size(os.path.join(folder, d['cs'] + '.spv')) * c['cyc']
    xb = sum(xfers.values())
    total = tot['pass_ms'] + tot['vert_ms'] + ms(comp)   # (transfers apart: the golden frame uploads its whole scene first)

    out = []
    P = out.append
    P('## %s (%s, %d cores at %d MHz, %.0f GB/s, tile %d bpp, frame buffer compression %.0f %%: assumptions)\n' % (gpu, G['core'], cores, G['mhz'], G['gbs'], G['tile_bpp'], AFBC * 100))
    P('Estimated GPU time per frame: **%.1f ms** = passes %.1f (fragment shading in them %.1f, fixed per-pass costs %.1f) + vertex %.1f + compute %.1f; transfers apart: %.1f ms (%.0f MB, the golden\'s uploads included)' %
      (total, tot['pass_ms'], tot['frag_ms'], tot['fixed_ms'], tot['vert_ms'], ms(comp), msb(xb), xb / 1e6))
    P('Attachment traffic: %.0f MB read, %.0f MB written; fragment shader runs %.1f M, vertex %.2f M; %d passes, %d draws, %d dispatches' %
      (tot['rb'] / 1e6, tot['wb'] / 1e6, tot['fsinv'] / 1e6, tot['vsinv'] / 1e6, len(order), len(draws), len(disps)))
    if failed: P('malioc could not compile %d shaders (counted as free): %s' % (len(failed), ', '.join('%s.%s' % k for k in failed[:8])))
    P('\n| pass | area | draws | frag ms | vert ms | memory ms | fixed ms | read MB | write MB | colour bpp | est ms | bound |\n|---|---|---|---|---|---|---|---|---|---|---|---|')
    for r in sorted(rows, key=lambda r: -(r['t'] + r['vert_ms']))[:top]:
        P('| %d | %s | %d | %.2f | %.2f | %.2f | %.2f | %.1f | %.1f | %d | %.2f | %s |' % (r['id'], r['area'], r['draws'], r['frag_ms'], r['vert_ms'], r['bw_ms'], r['fixed'], r['rb'] / 1e6, r['wb'] / 1e6, r['cbits'], r['t'], r['bound']))
    P('\n### Costliest shaders (frame total)\n| stage | shader | ms | cycles/thread | fp16 % | late ZS / discard |\n|---|---|---|---|---|---|')
    for (st, h), c in shader_tot.most_common(12):
        s = sc[(h, 'fragment' if st == 'fs' else 'vertex')]
        P('| %s | %s | %.2f | %.2f | %s | %s |' % (st, h, ms(c), s['cyc'], s['fp16'], 'yes' if s['late_zs'] or s['discard'] else ''))
    P('\n### Tile-memory candidates')
    names = dict(hazard_split='Same-target splits whose draws then sample those targets (the split may come from a dispatch or barrier: DM_NR_LOGPASS says which)', store_unused='Stores nothing reads again (store op DONT_CARE / NONE)', store_then_load='Store then load of the same image by the next pass (merge)',
                 tile_local='Sampled by the next pass at the same size (keep in tile memory: subpass / input attachment)', tile_over='Tile buffer over budget',
                 dead_vertex='Vertex work for draws with nothing left to draw', small_runs='Runs of small passes (fixed costs past the first: one multi-view / layered pass or a dispatch)')
    for k in ('hazard_split', 'store_then_load', 'tile_local', 'small_runs', 'store_unused', 'dead_vertex', 'tile_over'):
        v = cand.get(k, [])
        P('\n**%s**: %d, about %.2f ms' % (names[k], len(v), sum(x[0] for x in v)))
        for s, pid, txt in sorted(v, key=lambda x: -x[0])[:8]: P('- pass %d (%.2f ms): %s' % (pid, s, txt))
    if jout:
        json.dump(dict(gpu=gpu, total_ms=total, passes=rows, cand={k: [list(x) for x in v] for k, v in cand.items()}), open(jout + '.' + gpu + '.json', 'w'), indent=1)
    return '\n'.join(out)

if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('folder'); ap.add_argument('--gpu', default='G57MC2,G615MC6,G720MC7'); ap.add_argument('--top', type=int, default=20); ap.add_argument('--json'); ap.add_argument('--frame', type=int, help='-1: the last repeated frame (DM_GOLDEN_REPEAT)'); ap.add_argument('--no-fixed', action='store_true', help='no per-pass fixed costs (the older model)')
    a = ap.parse_args(); FIXED = not a.no_fixed
    for g in a.gpu.split(','): print(model(a.folder, g, a.top, a.json, a.frame)); print()
