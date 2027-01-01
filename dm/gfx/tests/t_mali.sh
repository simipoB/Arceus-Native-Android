#!/bin/bash
# t_mali.c on lavapipe.   bash t_mali.sh    (after `bash build.sh GAME=<a game of this tree> gr` in dm/pc; the newest one is taken)
set -u; cd "$(dirname "$0")/../../pc" || exit 1; GAME=${GAME:-$(ls -td out/pc-* 2>/dev/null | head -1 | sed 's/.*pc-//')}; O=out/pc-$GAME; W=$(mktemp -d)
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w ${SAN:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_mali.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_tex.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ -Wl,-z,muldefs || exit 1
timeout ${T:-90} "$W/t" 2> "$W/log"; r=$?; grep "on this Mali\|RED\|Sanitizer" "$W/log" | sort | uniq -c | head -20; rm -rf "$W"; exit $r
