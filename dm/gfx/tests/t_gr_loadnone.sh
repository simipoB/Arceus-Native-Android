#!/bin/bash
# Load / store op NONE and the shared support blocks of the game renderer (t_gr_loadnone.c) on lavapipe: the same random frames with every tile lever off and on
#   must print the same hashes, a NONE poisoned as a tiler may leave it, with restarts forced (DM_GR_TILE_TEST), as render passes, scaled, and on recording workers.
#   Linux / WSL, after `bash build.sh gr frames` in dm/pc:   NDK=<ndk> [GAME=<title id, Shield>] bash t_gr_loadnone.sh [frames]      (SIMDEV_VENDOR=0x1010 SIMDEV_DRIVER_ID=7 before it: as a PowerVR,
#   which has the load op NONE and the dispatches before the pass by default since 12-31; golden_play.c's nr_test_gpu_ident)
set -u
NDK=${NDK:?set NDK to the Android NDK}; F=${1:-120}; GAME=${GAME:-01008DB008C2C000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d); export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f $O/grobj/gr_vk.o ] || { echo "build dm/pc first: bash build.sh gr frames"; exit 1; }
cat > "$W/supscale.frag" <<'G'
#version 450
layout(location = 1) in vec2 vuv;
layout(location = 2) in vec4 vtint;
layout(set = 0, binding = 0, std140) uniform SUP { uvec4 head[12]; vec4 render_scale[73]; } support_buffer;
layout(set = 0, binding = 1) uniform sampler2D fp_t0;
layout(location = 0) out vec4 o;
void main() { o = vec4(texture(fp_t0, vuv).rg * 0.5 + fract(gl_FragCoord.xy / support_buffer.render_scale[0].x / 64.0) * 0.4, fract(support_buffer.render_scale[1].x * 0.77) * vtint.r, 1.0); }
G
"$NDK"/shader-tools/linux-x86_64/glslc --target-env=vulkan1.0 -o $O/synth/supscale.frag.spv "$W/supscale.frag" || exit 1
{ printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <vulkan/vulkan.h>\n'; sed -n '/^void nr_test_gpu_ident(.*{$/,/^}/p' ../gfx/golden/golden_play.c; } > "$W/ident.c"
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_gr_loadnone.c "$W/ident.c" -o $O/t_gr_loadnone \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v nr_shim) $(ls $O/obj/*.o | grep -v 'golden\|_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
T=$PWD/$O/t_gr_loadnone; cd "$W" || exit 1; bad=0; n=0
run() { tag=$1; shift; mkdir -p w-$tag; env DM_GR_STATS=1 "$@" "$T" "$W/w-$tag" "$F" "$S" > $tag.txt 2> $tag.log; }
for X in "A=1" "T_D32=1" "DM_NR_RES_SCALE=0.7" "DM_NR_RES_SCALE=0.7 DM_NR_SGSR=1 DM_NR_MT=2" "DM_GR_LOADSKIP=1 T_COVER=1" "DM_GR_HOIST=1 DM_GR_LAYERED=1 DM_GR_CBFWD=1"; do for S in 1 5 7; do
    run off $X DM_GR_STORE_NONE=0 DM_GR_AREA=0 DM_GR_LOAD_NONE=0 & run poison $X DM_GR_LOAD_NONE=1 T_POISON=1 & run tile1 $X DM_GR_LOAD_NONE=1 T_POISON=1 DM_GR_TILE_TEST=1 & run tile2 $X DM_GR_LOAD_NONE=1 T_POISON=1 DM_GR_TILE_TEST=2 & run rp $X DM_GR_LOAD_NONE=1 DM_NR_RENDERPASS=1 & wait
    for t in poison tile1 tile2 rp; do n=$((n + 1)); if [ "$(wc -l < $t.txt)" = "$F" ] && cmp -s off.txt $t.txt && ! grep -q "store op [0-9]\|load ops apart\|load op [0-9]\|without loading it" $t.log && ! grep -q "load NONE in 0 passes" <(grep "load NONE in" $t.log | tail -1); then :; else bad=$((bad + 1)); echo "FAIL [$X] seed $S $t"; fi; done; done; done
echo "t_gr_loadnone: $((n - bad)) of $n runs drew what the levers off drew"; rm -rf "$W"; [ $bad = 0 ]
