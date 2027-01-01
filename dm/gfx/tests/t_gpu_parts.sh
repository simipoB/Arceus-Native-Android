#!/bin/bash
# t_gpu_parts.c on lavapipe, with fences and with timestamps.   GAME=<title id> bash t_gpu_parts.sh    (after the PC renderer of that game was built in dm/pc: make GAME=<title id> gr)
set -u; cd "$(dirname "$0")/../../pc" || exit 1; GAME=${GAME:-$(ls -d out/pc-*/grobj 2>/dev/null | head -1 | sed 's|out/pc-\(.*\)/grobj|\1|')}; O=out/pc-$GAME; W=$(mktemp -d)
[ -d "$O/grobj" ] || { echo "no PC renderer: make GAME=... gr in dm/pc first"; exit 1; }
export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
GD=$(python3 ../games/game.py dirs $GAME | tr ' ' '\n' | sed 's/^/-I/' | tr '\n' ' ')
gcc -O1 -g -fPIC -w ${SAN:-} ${DEF:-} -include compat/pc_compat.h -Icompat -Iout/vkinc -I../gfx/nvn -I../gfx/nvn/include -I$O/gen $GD -I../gfx/native -I../gfx/golden ../gfx/tests/t_gpu_parts.c -o "$W/t" \
    $O/grobj/*.o $(ls $O/nobj/*.o | grep -v 'nr_shim\|nr_core.o') $(ls $O/obj/*.o | grep -v 'golden\|_frames\|nvn_vk.o') -lz -lm -ldl -lpthread -lstdc++ || exit 1
rc=0
for m in "DM_VK_GPU_TIME=0" "DM_VK_GPU_TIME=1" "DM_VK_GPU_TIME=0 DM_NR_GPUTIME_PARTS=0" "DM_VK_GPU_TIME=0 DM_NR_GPUTIME_MARK=0"; do
    env $m timeout ${T:-120} "$W/t" 2> "$W/log" || rc=1; grep -h "gpu time from\|RED\|ThreadSan\|VUID" "$W/log" | sort | uniq -c | cut -c1-260 | head -${LOG:-8}; done
rm -rf "$W"; [ $rc = 0 ] && echo "ALL RIGHT" || echo "FAILED"; exit $rc
