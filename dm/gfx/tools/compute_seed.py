#!/usr/bin/env python3
# Every compute shader of a game's shader pack as records of the shipped pipeline list (nr_pipelines_seed.bin; nr_shader.c plist_rec: the compute stage alone, no
#   state): the native renderer makes them at the start. Only the shaders' keys (hashes) go in. Records already there are left out, so it can be run again.
# Usage: compute_seed.py <shaders.pak> <nr_pipelines_seed.bin>
import re, struct, sys, zlib
def main(pak, seed):
    d = open(pak, 'rb').read(); s = open(seed, 'rb').read(); ver, n = struct.unpack_from('<II', d, 4); es = 44 if ver >= 3 else 32
    if d[:4] != b'NXSP' or s[:4] != b'NRPL': sys.exit('not a shader pack / a pipeline list')
    kv = struct.unpack_from('<I', s, 4)[0]; rec = 8 + 48 + 8 + kv
    if len(s) % rec: sys.exit('the list is not of %d-byte records' % rec)
    have = {s[i:i + rec] for i in range(0, len(s), rec)}; new = []
    for i in range(n):
        e = 28 + es * i; ro, rl = struct.unpack_from('<QI', d, e + 20); r = d[ro:ro + rl]; r = zlib.decompress(r[4:]) if ver in (2, 4) else r
        if not re.search(rb'(?m)^stage cs\b', r): continue
        q = struct.pack('<4sI', b'NRPL', kv) + bytes(40) + d[e:e + 8] + bytes([32]) + bytes(7) + bytes(kv)
        if q not in have: new.append(q)
    open(seed, 'ab').write(b''.join(new)); print('%s: %d compute shaders added to %d records' % (seed, len(new), len(have)))
main(*sys.argv[1:3])
