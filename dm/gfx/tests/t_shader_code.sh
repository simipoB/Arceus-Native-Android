#!/bin/bash
# t_shader_code.c on lavapipe.   GAME=<id> bash t_shader_code.sh <shaders.pak> <nr_area_pipelines.bin> <data.trpfs> [off]    (after `bash build.sh GAME=$GAME gr` in dm/pc)   SAN="-fsanitize=thread"
#                                          bash t_shader_code.sh <shaders.pak> <nr_pipelines.bin> - [off]    (a list as the phone keeps it: every tree)
set -u; PAK=$(realpath "$1"); LIST=$(realpath "$2"); FS=-; L=DM_NR_PLIST_SEED; [ "$3" = - ] || { FS=$(realpath "$3"); L=DM_NR_AREA_LIST; }; export GAME=${GAME:-01008F6008C5E000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d)
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
AR=; grep -q '^void nr_area_fd' ../gfx/native/nr_shader.c && AR=-DAREA_FD
gcc -O1 -g -fPIC -w $AR ${SAN:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_shader_code.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_shader.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|temporal_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
env DM_SPV_PAK=$PAK $L=$LIST DM_VK_PCACHE=$W/pcache.bin DM_NR_LEAN=1 timeout ${T:-110} "$W/t" "$FS" ${4:-} 2> "$W/log"; r=$?; grep "RED\|Sanitizer\|shaders' code" "$W/log" | sort | uniq -c | head -${LOG:-8}; grep -A12 "WARNING: Thread\|ERROR: Addr" "$W/log" | head -30; rm -rf "$W"; exit $r
