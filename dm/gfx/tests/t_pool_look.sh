#!/bin/bash
# t_pool_look.c: the counting of nr_pool_buf's lookups.   bash t_pool_look.sh    (after `bash build.sh GAME=$GAME gr` in dm/pc)   SAN="-fsanitize=thread": the counters between threads
set -u; GAME=${GAME:-01001F5010DFA000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d)
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O2 -g -fPIC -w ${SAN:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_pool_look.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_core.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ -Wl,-z,muldefs || exit 1
r=0; timeout 80 "$W/t" ${SAN:+quick} || r=1; DM_NR_POOL_COUNT=0 timeout 80 "$W/t" quick | grep 'POOL_COUNT\|FAIL\|SUMMARY' || r=1; [ ${PIPESTATUS[0]} = 0 ] || r=1; rm -rf "$W"; exit $r
