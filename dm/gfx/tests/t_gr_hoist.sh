#!/bin/bash
# The tile levers that hang on the GPU's maker (gr_vk.c DM_GR_HOIST, DM_GR_LOAD_NONE) on the simulated phones (simdev/) under the validation layer, with frames that need them (t_gr_hoist.c):
#   which phones have them by default (since 12-31 the PowerVR ones that list a load / store op NONE extension too), the switches, and the same pictures with and without them.
#   Linux / WSL, after `make GAME=<title id> gr` in dm/pc and simdev/setup_layers.sh:   GAME=<title id> bash t_gr_hoist.sh [frames]
set -u; F=${1:-16}; H=$(cd "$(dirname "$0")" && pwd); cd "$H/../../pc" || exit 1; GAME=${GAME:-$(ls -d out/pc-*/grobj 2>/dev/null | head -1 | sed 's|out/pc-\(.*\)/grobj|\1|')}; O=$PWD/out/pc-$GAME; W=$(mktemp -d)
[ -d "$O/grobj" ] || { echo "no PC renderer: make GAME=... gr in dm/pc first"; exit 1; }
GLSLC=${GLSLC:-$(command -v glslc || echo "${NDK:-}/shader-tools/linux-x86_64/glslc")}; [ -x "$GLSLC" ] || { echo "no glslc: set GLSLC or NDK"; exit 1; }
cp "$O"/synth/*.spv "$W/"; cat > "$W/hoist.comp" <<'G'
#version 450
layout(local_size_x = 16) in;
layout(set = 0, binding = 0, std140) uniform CB { vec4 n; vec4 s[16]; } cp_c1;
layout(set = 0, binding = 1, std430) buffer SB { vec4 d[]; } cp_s0;
void main() { uint i = gl_GlobalInvocationID.x; if (i < uint(cp_c1.n.x)) cp_s0.d[i] = cp_c1.s[i] * cp_c1.n.y; }
G
"$GLSLC" --target-env=vulkan1.0 -o "$W/hoist.comp.spv" "$W/hoist.comp" || exit 1
{ printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <dlfcn.h>\n#include <vulkan/vulkan.h>\n'; sed -n '/^void nr_test_device_info/,/^}/p;/^void nr_test_gpu_ident(.*{$/,/^}/p' ../gfx/golden/golden_play.c; } > "$W/ident.c"   # (who the simulated GPU is, and the features lavapipe has not)
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_gr_hoist.c "$W/ident.c" -o "$W/t_gr_hoist" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v nr_shim) $(ls $O/obj/*.o | grep -v 'golden\|_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
printf '#!/bin/bash\nd=$(mktemp -d %s/f-XXXX); T_SYNTH=%s %s/t_gr_hoist $d %s; r=$?; rm -rf $d; exit $r\n' "$W" "$W" "$W" "$F" > "$W/run.sh"
LN=$(grep -c "DM_GR_LOAD_NONE" ../gfx/native/nr_core.c)   # (0: a tree without the load op NONE)
# phone: dispatches before the pass by default, load op NONE by default, whether the driver has a load op NONE at all
ROWS=${ROWS:-"powervr-dxt-48-1536 1 1 1|powervr-ge8322-vk13 1 1 1|powervr-bxm-8-256 0 0 0|powervr-ge8320 0 0 0|mali-g57-r32p1 1 0 ?|mali-g720-r49p1 1 0 ?|mali-g925-r49p1 1 0 ?|adreno-740 0 1 1|adreno-830 0 1 1|xclipse-940 0 0 ?"}; ALL=$(echo "$ROWS" | tr '|' '\n' | cut -d' ' -f1 | tr '\n' ' ')
bad=0; say() { echo "$1: $2"; [ "$1" = ok ] || bad=$((bad + 1)); }
sim() { local l=$1 p=$2; shift 2; env OUT="$W/$l" PROFILES="$p" JOBS=${JOBS:-4} TIMEOUT=100 DM_SIMGAP=1 DM_VK_ASYNC_PSO=0 "$@" bash "$H/simdev/run_simdev.sh" bash "$W/run.sh" > "$W/$l.txt" 2>&1
    local e; e=$(cat "$W/$l"/*.vvl 2>/dev/null | grep '^Validation Error' | grep -vc "${KNOWN:-NONE_KNOWN}"); [ "$e" = 0 ] && ! grep -qE "FAIL |CRASH|TIMEOUT" <(sed -n '/^Summary/,$p' "$W/$l.txt" | tail -n +3) && say ok "$l: no validation error" || say FAIL "$l: $e validation errors, $(sed -n '/^Summary/,$p' "$W/$l.txt" | grep -E "FAIL |CRASH|TIMEOUT" | head -3) $(cat "$W/$l"/*.vvl | grep -oE '\[ VUID[^] ]*' | sort | uniq -c | sort -rn | head -3 | tr '\n' ' ')"; }
log() { ls "$W/$1"/*."$2".log; }; hash_of() { grep -E '^[0-9]+ [0-9a-f]{16} ' "$(log $1 $2)" | md5sum | cut -c1-12; }
num() { sed -n "s/.*the last frame: \([0-9]*\) passes, .* \([0-9]*\) with a load NONE.*/\\$3/p" "$(log $1 $2)"; }   # (3: 1 the passes, 2 the loads left out)
sim off "$ALL" DM_GR_HOIST=0 DM_GR_LOAD_NONE=0; sim on "$ALL" DM_GR_HOIST=1 DM_GR_LOAD_NONE=1; sim default "$ALL" A=1
P2="powervr-dxt-48-1536 mali-g720-r49p1"; sim parts "$P2" DM_GR_SPLIT=1; sim passes "$P2" DM_NR_RENDERPASS=1; sim threads "$P2" DM_NR_MT=2; sim layers "$P2" DM_GR_LAYERED=1 DM_GR_CBFWD=1; sim scaled0 "$P2" DM_NR_RES_SCALE=0.7 DM_GR_HOIST=0 DM_GR_LOAD_NONE=0; sim scaled "$P2" DM_NR_RES_SCALE=0.7
while read -r p h l x; do
    a=$(num off $p 1); b=$(num on $p 1); d=$(num default $p 1); [ "${a:-0}" -gt "${b:-0}" ] && [ "${b:-0}" -gt 0 ] || say FAIL "$p: ${a:-?} passes with DM_GR_HOIST=0, ${b:-?} with 1"
    w=$([ $h = 1 ] && echo "$b" || echo "$a"); [ "$d" = "$w" ] && say ok "$p: $d passes ($a with the dispatches where the game has them, $b with them before the pass)" || say FAIL "$p: $d passes by default, not $w"
    [ "$(num off $p 2)" = 0 ] || say FAIL "$p: a load NONE with DM_GR_LOAD_NONE=0"
    if [ "$LN" -gt 0 ]; then n=$(num default $p 2); [ $(( ${n:-0} > 0 )) = $l ] && say ok "$p: $n loads left out" || say FAIL "$p: ${n:-?} loads left out by default, $([ $l = 1 ] && echo some || echo none) expected"; [ $x = "?" ] || [ $(( $(num on $p 2) > 0 )) = $x ] || say FAIL "$p: $(num on $p 2) loads left out with DM_GR_LOAD_NONE=1"; fi
    o=$(hash_of off $p); [ "$(grep -cE '^[0-9]+ [0-9a-f]{16} ' "$(log off $p)")" = $F ] || say FAIL "$p: not every frame"; for k in on default; do [ "$(hash_of $k $p)" = "$o" ] || say FAIL "$p $k: other pictures"; done
done < <(echo "$ROWS" | tr '|' '\n')
for p in $P2; do for k in parts passes threads layers; do [ "$(hash_of $k $p)" = "$(hash_of off $p)" ] || say FAIL "$p $k: other pictures"; done; [ "$(hash_of scaled $p)" = "$(hash_of scaled0 $p)" ] || say FAIL "$p at 70 %: other pictures"; done
L=$(log default powervr-dxt-48-1536); grep -h "tile: dispatches\|tile: load op" "$L" | cut -c1-200; grep -h "\[RED\]" "$W"/*/*.log | grep -v "GL depth\|shading rate" | sort | uniq -c | cut -c1-200 | head -5
echo "$(grep -hE '^[0-9]+ [0-9a-f]{16} ' "$L" | cut -d' ' -f2- | tr ' ' '\n' | sort -u | wc -l) different pictures in the $F frames, compared"
[ $bad = 0 ] && { rm -rf "$W"; echo "SUMMARY: all right"; } || echo "SUMMARY: $bad FAILED ($W)"; [ $bad = 0 ]
