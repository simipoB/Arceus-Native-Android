#!/bin/bash
# t_pool_free.c on lavapipe, with the game renderer's own gr_nvn.c.   bash t_pool_free.sh [late wait import own]    (after `bash build.sh GAME=$GAME gr` in dm/pc)   SAN="-fsanitize=thread": the lists between threads
set -u; GAME=${GAME:-01001F5010DFA000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d)
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
INC="-include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden"
gcc -O1 -g -fPIC -w ${SAN:-} ${DEF:-} $INC -I../gfx/gr -idirafter ../android/compat -c ../gfx/gr/gr_nvn.c -o "$W/gr_nvn.o" || exit 1
gcc -O1 -g -fPIC -w ${SAN:-} ${DEF:-} $INC ../gfx/tests/t_pool_free.c ../gfx/native/nr_pool_fd.c ../gfx/native/nr_tex.c "$W/gr_nvn.o" -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_core.o\|nr_pool_fd.o\|nr_tex.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ -Wl,-z,muldefs || exit 1   # (muldefs: the player's gr_shim.o has empty gr_impl; the real one is before it)
printf 'race:gw_main\nrace:own_reap\n' > "$W/supp"; export TSAN_OPTIONS="suppressions=$W/supp ${TSAN_OPTIONS:-}"   # (not the pools' lists: the thread that watches for a hung GPU looks at the submissions without their lock, once a second; DM_NR_POOL_OWN, off by default, waits for the GPU outside it)
r=0; for a in ${@:-late wait import own}; do timeout ${T:-120} "$W/t" $([ $a = late ] || echo $a) 2> "$W/log" || r=1; [ $a = late ] || L=4; grep -h "memory pool\|RED\|Sanitizer" "$W/log" | sort | uniq -c | sort -rn | cut -c1-220 | head -${LOG:-${L:-14}}; [ -n "${KEEP:-}" ] && cp "$W/log" "$KEEP-$a"; done; rm -rf "$W"; exit $r
