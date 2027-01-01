#!/bin/bash
# t_lag_gpu.c on the fence lag's part of nvn_frame.c as it is.   PORT=PALDEA | ARCEUS: another game's cases than this tree's
cd "$(dirname "$0")" || exit 1; F=../nvn/nvn_frame.c; P=${PORT:-$(grep -q 'static int lag_pal_job' $F && echo PALDEA || echo ARCEUS)}; o=$(mktemp -d)
awk '/^\/\/ -+ .*the fence lag without the overwrite/{p=1} p{print} p&&/^static NVNsyncWaitResult sync_wait_\(const sync_t \*o, uint64_t timeout\) \{/{q=1} q&&/^}/{exit}' $F > $o/cut.inc
[ -s $o/cut.inc ] || { echo "FAIL: the fence lag's part was not found in $F"; rm -r $o; exit 1; }
${CC:-gcc} -O1 -Wall -Wno-unused-function -Wno-unused-variable -Wno-address -DDM_PORT_ARCEUS=$([ $P = ARCEUS ]; echo $((1 - $?))) -DDM_PORT_PALDEA=$([ $P = PALDEA ]; echo $((1 - $?))) -DDM_PORT_LUMIOSE=0 -DCUT="\"$o/cut.inc\"" t_lag_gpu.c -o $o/t && $o/t
r=$?; rm -r $o; exit $r
