#!/bin/bash
# t_pool_free.c on lavapipe.   bash t_pool_free.sh    (after `bash build.sh GAME=$GAME gr` in dm/pc)   SAN="-fsanitize=thread": the lists between threads
set -u; GAME=${GAME:-01001F5010DFA000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d)
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w ${SAN:-} ${DEF:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_pool_free.c ../gfx/native/nr_pool_fd.c ../gfx/native/nr_tex.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_core.o\|nr_pool_fd.o\|nr_tex.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
timeout ${T:-120} "$W/t" 2> "$W/log"; r=$?; grep -h "memory pool\|RED\|ThreadSan" "$W/log" | sort | uniq -c | sort -rn | cut -c1-220 | head -${LOG:-14}; [ -n "${KEEP:-}" ] && cp "$W/log" "$KEEP"; rm -rf "$W"; exit $r
