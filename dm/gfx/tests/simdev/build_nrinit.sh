#!/bin/bash
# Builds t_nrinit (the native renderer as dm/pc builds it, the setup's tex_prefill and the simulated GPU's identity from golden_play.c) for this PC: Linux x86-64 (WSL is fine),
# gcc, zlib, python3.   bash build_nrinit.sh [out dir, default /tmp/simdev-nrinit]     ->  <out>/t_nrinit        J=<jobs at once, default 4>
# The Vulkan headers are the repository's own, as in build_vkdev.sh. GAME picks the game profile header (default: the game this tree is for).
set -euo pipefail
cd "$(dirname "$0")"
OUT=$(realpath -m "${1:-/tmp/simdev-nrinit}"); GAME=${GAME:-01001F5010DFA000}
DM=$(cd ../../.. && pwd); O=$OUT/pc; V="$DM/third_party/vulkan-headers/include/vulkan"
mkdir -p "$OUT/inc/vulkan"; ln -sfn "$DM/third_party/vulkan-headers/include/vk_video" "$OUT/inc/vk_video"; for f in vk_platform.h vulkan_core.h; do ln -sfn "$V/$f" "$OUT/inc/vulkan/$f"; done
printf '#include "vk_platform.h"\n#include "vulkan_core.h"\n' > "$OUT/inc/vulkan/vulkan.h"
printf '#include "%s/vk_linux_shim.h"\n' "$PWD" > "$OUT/inc/vulkan/vulkan_android.h"   # (the few Android types a Linux build lacks)
VULKAN_INC="$OUT/inc" bash "$DM/pc/build.sh" GAME="$GAME" OUT="$O" -j"${J:-4}" "$O/libnr.a" "$O/obj/golden_play.o" > "$OUT/pc.log" 2>&1 || { grep -E "error|Error" "$OUT/pc.log" | head; exit 1; }
objcopy --redefine-sym main=golden_play_main --redefine-sym nr_test_device_info=golden_device_info "$O/obj/golden_play.o" "$OUT/golden_play.o"   # (for its nr_test_gpu_ident and that)
cd "$DM/pc"; INC="-include compat/pc_compat.h -Icompat -I$OUT/inc -I../gfx/nvn -I../gfx/nvn/include -I../gfx/native -I../gfx/tex -I$O/gen"
for d in $(python3 ../games/game.py dirs "$GAME"); do INC="$INC -I$d"; done
grep -q "[^a-z_]vrs[^a-z_]" ../gfx/native/nr.h && INC="$INC -DNRI_VRS"   # (not in every tree)
gcc -O1 -g -Wall -Wno-unused-function -Wno-misleading-indentation -Dmain=tex_prefill_main $INC -c ../gfx/tex/tex_prefill.c -o "$OUT/tex_prefill.o"
gcc -O1 -g -Wall -Wno-unused-function -Wno-misleading-indentation $INC -c ../gfx/tests/simdev/t_nrinit.c -o "$OUT/t_nrinit.o"
gcc -o "$OUT/t_nrinit" "$OUT/t_nrinit.o" "$OUT/tex_prefill.o" "$OUT/golden_play.o" "$O/libnr.a" -Wl,-u,nr_sgsr_up -lz -lm -ldl -lpthread -lstdc++
echo "$OUT/t_nrinit"
