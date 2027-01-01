#!/bin/bash
# The game renderer's frame in parts (t_gr_split.c) on lavapipe posing as each maker's GPU: every phone gets its frame in parts by default (Mali too since 12-31), DM_GR_SPLIT=0 is
#   one submission, and whatever the parts the same frames print the same hashes, with the other levers of the renderer on as well. A Mali-G615 on Arm's r44 stays at one
#   (uniform snapshots: what they hold must not hang on how far the GPU has got).
#   Linux / WSL, after `make GAME=<title id> gr frames` in dm/pc:   GAME=<title id> bash t_gr_split.sh [frames] [draws]
set -u; F=${1:-24}; D=${2:-300}; cd "$(dirname "$0")/../../pc" || exit 1; GAME=${GAME:-$(ls -d out/pc-*/gr_frames 2>/dev/null | head -1 | sed 's|out/pc-\(.*\)/gr_frames|\1|')}; O=$PWD/out/pc-$GAME; W=$(mktemp -d)
[ -f "$O/gr_frames" ] || { echo "no gr_frames: make GAME=... gr frames in dm/pc first"; exit 1; }
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
{ printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <dlfcn.h>\n#include <vulkan/vulkan.h>\n'; sed -n '/^void nr_test_device_info/,/^}/p;/^void nr_test_gpu_ident(.*{$/,/^}/p' ../gfx/golden/golden_play.c; } > "$W/ident.c"
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_gr_split.c "$W/ident.c" -o $O/t_gr_split \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v nr_shim) $(ls $O/obj/*.o | grep -v 'golden\|_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
bad=0; say() { echo "$1: $2"; [ "$1" = ok ] || bad=$((bad + 1)); }
run() { local tag=$1 id=$2; shift 2; mkdir -p "$W/w-$tag"; env $id DM_VK_ASYNC_PSO=0 "$@" timeout ${T:-100} "$O/t_gr_split" "$W/w-$tag" $F "${SC:-step}" $D > "$W/$tag.txt" 2> "$W/$tag.log" || echo "rc $?" >> "$W/$tag.txt"; }
parts() { sed -n 's/^submissions a frame: \([0-9]*\) to \([0-9]*\)$/\1 \2/p' "$W/$1.log"; }
for m in "Mali 0x13b5 9" "Adreno 0x5143 8" "PowerVR 0x1010 7" "Xclipse 0x144d 21"; do set -- $m; n=$1; id="SIMDEV_VENDOR=$2 SIMDEV_DRIVER_ID=$3 SIMDEV_DRIVER_VERSION=0 SIMDEV_DEVICE_NAME=$1 SIMDEV_DEVICE_TYPE=1"
    run one "$id" DM_GR_SPLIT=0 & run def "$id" A=1 & run p1 "$id" DM_GR_SPLIT=1 & run p7 "$id" DM_GR_SPLIT=7 DM_GR_LAYERED=1 DM_GR_CBFWD=1 & wait
    run h0 "$id" DM_GR_HOIST=0 DM_GR_SPLIT=20 & run h1 "$id" DM_GR_HOIST=1 DM_GR_SPLIT=20 & run rp "$id" DM_NR_RENDERPASS=1 DM_GR_SPLIT=20 & run sc "$id" DM_NR_RES_SCALE=0.7 & run sc0 "$id" DM_NR_RES_SCALE=0.7 DM_GR_SPLIT=0 & wait
    [ "$(wc -l < "$W/one.txt")" = $F ] && ! grep -q rc "$W/one.txt" && say ok "$n: $F frames of $D draws, one submission each (DM_GR_SPLIT=0): $(parts one)" || say FAIL "$n: the plain run (see $W)"
    [ "$(parts one)" = "1 1" ] || say FAIL "$n: DM_GR_SPLIT=0 gave $(parts one) submissions"
    set -- $(parts def); [ "${1:-0}" -ge 3 ] && say ok "$n by default: $1 to $2 submissions a frame" || say FAIL "$n by default: ${1:-?} to ${2:-?} submission a frame of $D draws and more"
    for t in def p1 p7 h0 h1 rp; do cmp -s "$W/one.txt" "$W/$t.txt" || say FAIL "$n $t: other pictures ($(cmp "$W/one.txt" "$W/$t.txt" 2>&1 | head -1))"; done; cmp -s "$W/sc0.txt" "$W/sc.txt" || say FAIL "$n at 70 %: other pictures"
    for t in one def p1 p7 h0 h1 rp sc sc0; do grep -q "\[RED\]" "$W/$t.log" && say FAIL "$n $t: $(grep -m1 '\[RED\]' "$W/$t.log" | cut -c1-200)"; done
    say ok "$n: $(parts p1) submissions with DM_GR_SPLIT=1; $(cut -d' ' -f3 "$W/one.txt" | sort -u | wc -l) different pictures in the $F frames, compared"; done
id="SIMDEV_VENDOR=0x13b5 SIMDEV_DRIVER_ID=9 SIMDEV_DRIVER_VERSION=0xb001000 SIMDEV_DEVICE_NAME=Mali-G615-MC2 SIMDEV_DEVICE_TYPE=1"; run g1 "$id" DM_GR_SPLIT=0 & run gd "$id" A=1 & wait
[ "$(parts gd)" = "1 1" ] && grep -q "uniform buffers: copied" "$W/gd.log" && cmp -s "$W/g1.txt" "$W/gd.txt" && say ok "Mali-G615 MC2 on r44p1: one submission, the same pictures" || say FAIL "Mali-G615 MC2 on r44p1: $(parts gd) submissions, $(cmp "$W/g1.txt" "$W/gd.txt" 2>&1 | head -1)"
[ $bad = 0 ] && { rm -rf "$W"; echo "SUMMARY: all right"; } || echo "SUMMARY: $bad FAILED ($W)"; [ $bad = 0 ]
