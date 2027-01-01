#!/bin/bash
# t_astc8.c on the simulated phones (simdev/) under the validation layer: ASTC in linear formats decoded to 8 bits on every Mali whose driver lists VK_EXT_astc_decode_mode, nothing changed anywhere
#   else; DM_NR_ASTC_RGBA8=0 and 1.   Linux / WSL, after `make GAME=<title id> gr` in dm/pc and simdev/setup_layers.sh:   GAME=<title id> bash t_astc8.sh
set -u; H=$(cd "$(dirname "$0")" && pwd); cd "$H/../../pc" || exit 1; GAME=${GAME:-$(ls -d out/pc-*/grobj 2>/dev/null | head -1 | sed 's|out/pc-\(.*\)/grobj|\1|')}; O=out/pc-$GAME; W=$(mktemp -d)
[ -d "$O/grobj" ] || { echo "no PC renderer: make GAME=... gr in dm/pc first"; exit 1; }
{ printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <dlfcn.h>\n#include <vulkan/vulkan.h>\n'; sed -n '/^void nr_test_device_info/,/^}/p;/^void nr_test_gpu_ident(.*{$/,/^}/p' ../gfx/golden/golden_play.c; } > "$W/ident.c"   # (who the simulated GPU is, and the features lavapipe has not)
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_astc8.c "$W/ident.c" -o "$W/t_astc8" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_tex.o') $(ls $O/obj/*.o | grep -v 'golden\|_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ -Wl,-z,muldefs || exit 1
export VK_KHRONOS_VALIDATION_MESSAGE_ID_FILTER=VUID-VkImageCreateInfo-imageCreateMaxMipLevels-02251   # (lavapipe has no ASTC, so its limits refuse every such image, whatever the profile says; the views are what counts here)
MALI=$(cd "$H/simdev/profiles" && ls mali-*.json | sed 's/\.json//' | tr '\n' ' '); rc=0
sim() { local l=$1 p=$2; shift 2; env OUT="$W/$l" PROFILES="$p" JOBS=${JOBS:-4} TIMEOUT=100 DM_SIMGAP=1 "$@" bash "$H/simdev/run_simdev.sh" "$W/t_astc8" > "$W/$l.txt" 2>&1 || rc=1
    echo "== $l"; grep -h "^FAIL\|: the driver " "$W/$l"/*.log | sort | uniq -c | cut -c1-200 | head -${LOG:-40}; grep -h "ASTC textures in linear" "$W/$l"/*.log | sort | uniq -c | cut -c1-200; sed -n '/^Summary/,$p' "$W/$l.txt" | tail -n +3 | awk '$3 != "PASS" || $5 > 0' | cut -c1-240; }
sim default "$MALI adreno-650 adreno-740 adreno-830 powervr-dxt-48-1536 xclipse-940" A=1
sim DM_NR_ASTC_RGBA8=0 "mali-g720-r49p1 mali-g57-r32p1" DM_NR_ASTC_RGBA8=0; sim DM_NR_ASTC_RGBA8=1 "adreno-740 mali-g720-r49p1 mali-g72-r26p0" DM_NR_ASTC_RGBA8=1
rm -rf "$W"; [ $rc = 0 ] && echo "ALL RIGHT" || echo "FAILED"; exit $rc
