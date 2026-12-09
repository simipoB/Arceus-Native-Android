#!/bin/bash
# nvn_spv.c's rewrites over whole shader packs (t_spv_chain.c): every module that comes out must be valid SPIR-V (spirv-val), and with REF=<another nvn_spv.c> the
# chain's output must be byte for byte the one the reference gives (for a change meant to leave the output as it is: a speed-up, a clean-up). A module the translator
# already gave invalid is counted apart, not as a failure, unless the chain is what broke it. Packs stay where they are: nothing of the game's is copied into the tree.
#   bash t_spv_chain.sh <shaders.pak | folder of .spv> ...
#   env: REF=<nvn_spv.c>  SAMPLE=<every Nth shader gets the per-GPU rewrites too, 16; 0 none>  JOBS=<spirv-val in parallel, nproc>  ENV=<spirv-val target, vulkan1.3>
#        NDK=<ndk> (its shader tools' spirv-val, else the one on PATH)
set -u
here=$(cd "$(dirname "$0")" && pwd); D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
SAMPLE=${SAMPLE:-16}; JOBS=${JOBS:-$(nproc)}; ENV=${ENV:-vulkan1.3}
VAL=spirv-val; [ -n "${NDK:-}" ] && VAL=$NDK/shader-tools/linux-x86_64/spirv-val
command -v "$VAL" > /dev/null || { echo "no spirv-val (set NDK or put it on PATH)"; exit 2; }
[ $# -ge 1 ] || { echo "usage: t_spv_chain.sh <shaders.pak | folder> ..."; exit 2; }
cc -O2 -I"$here/../nvn" -o "$D/t" "$here/t_spv_chain.c" "$here/../nvn/nvn_spv.c" || exit 1
[ -n "${REF:-}" ] && { cc -O2 -I"$here/../nvn" -o "$D/r" "$here/t_spv_chain.c" "$REF" || exit 1; }

unpak() {   # $1 a shaders.pak (DMSH: an index of 8-byte keys and offsets, zlib'd entries in v2 / v4), $2 the folder: one <key>.spv per distinct shader
python3 - "$1" "$2" <<'EOF'
import struct, sys, zlib, os
pak, out = sys.argv[1], sys.argv[2]; f = open(pak, 'rb'); h = f.read(28); ver, n = struct.unpack('<II', h[4:12]); stride = 44 if ver in (3, 4) else 32
idx = f.read(stride * n); comp = ver in (2, 4); os.makedirs(out, exist_ok=True); seen = set()
for i in range(n):
    e = idx[stride * i:stride * (i + 1)]; so, sl = struct.unpack('<QI', e[8:20])
    if not sl or so in seen: continue
    seen.add(so); f.seek(so); b = f.read(sl); b = zlib.decompress(b[4:]) if comp else b
    open(f'{out}/{e[:8][::-1].hex()}.spv', 'wb').write(b)
EOF
}

val() {   # spirv-val over every .spv of folder $1; prints the names that fail
    find "$1" -name '*.spv' -print0 | xargs -0 -P "$JOBS" -n 64 sh -c 'v=$0 e=$1; shift; for f; do "$v" --target-env "$e" "$f" > /dev/null 2>&1 || echo "$f"; done' "$VAL" "$ENV" 2>/dev/null
}

fails=0; k=0
for src in "$@"; do
    k=$((k + 1)); in=$D/in$k; out=$D/out$k; mkdir -p "$out"
    if [ -d "$src" ]; then in=$src; else unpak "$src" "$in" || { echo "✗ $src: not a pack"; fails=$((fails + 1)); continue; }; fi
    echo "== $src"; "$D/t" "$in" "$out" "$SAMPLE" | sed 's/^/   /'
    bad=$(val "$out"); nbad=0; broke=0; before=0
    for f in $bad; do b=$(basename "$f"); orig=$in/${b%%.spv*}.spv
        nbad=$((nbad + 1)); if [ ! -f "$orig" ] || "$VAL" --target-env "$ENV" "$orig" > /dev/null 2>&1; then broke=$((broke + 1)); [ $broke -le 5 ] && echo "   made invalid: $b: $("$VAL" --target-env "$ENV" "$f" 2>&1 | head -1 | cut -c1-150)"; else before=$((before + 1)); fi
    done
    total=$(find "$out" -name '*.spv' | wc -l)
    if [ $broke -eq 0 ]; then echo "✓ $total modules out, none made invalid ($before already invalid as translated)"; else echo "✗ $broke of $total modules made invalid by the rewrites"; fails=$((fails + 1)); fi
    if [ -n "${REF:-}" ]; then
        ref=$D/ref$k; mkdir -p "$ref"; "$D/r" "$in" "$ref" 0 | tail -1 | sed 's/^/   reference: /'
        diff=0; nref=0; for f in "$ref"/*.spv; do nref=$((nref + 1)); cmp -s "$f" "$out/$(basename "$f")" || { diff=$((diff + 1)); [ $diff -le 5 ] && echo "   differs: $(basename "$f")"; }; done
        if [ $diff -eq 0 ]; then echo "✓ the chain's output is byte-identical to the reference's ($nref shaders)"; else echo "✗ $diff of $nref shaders differ from the reference"; fails=$((fails + 1)); fi
    fi
    rm -rf "$out" "$D/ref$k"; [ "$in" != "$src" ] && rm -rf "$in"
done
[ $fails -eq 0 ] && echo "all passed" || echo "$fails failed"
exit $((fails > 0))
