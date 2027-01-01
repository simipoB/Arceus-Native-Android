#!/bin/bash
# t_memory.c on lavapipe.   [KEEP=<file>: the program kept there, for simdev/run_simdev.sh]   bash t_memory.sh    (after `bash build.sh GAME=${GAME:-01008F6008C5E000} gr` in dm/pc)   SAN="-fsanitize=thread": the lists between threads
set -u; GAME=${GAME:-01008F6008C5E000}; cd "$(dirname "$0")/../../pc" || exit 1; O=out/pc-$GAME; W=$(mktemp -d)
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w ${SAN:-} ${DEF:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_memory.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_tex.o') $(ls $O/obj/*.o | grep -v 'golden\|gr_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ -Wl,-z,muldefs || exit 1
[ -n "${KEEP:-}" ] && cp "$W/t" "$KEEP"
for a in on off keep decode packed phone; do timeout ${T:-60} "$W/t" $a 2> "$W/log"; r=$?; grep "\[mem\]\|RED\|Sanitizer\|decoded on this GPU" "$W/log" | head; [ $r = 0 ] || break; done; rm -rf "$W"; exit $r
