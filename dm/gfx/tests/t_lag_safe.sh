#!/bin/bash
# t_lag_safe.c on lag_step as it is in nvn_frame.c; run from dm/gfx/tests
o=$(mktemp -d); awk '/^static int lag_step\(/{p=1} p{print} p&&/^}/{exit}' ../nvn/nvn_frame.c > $o/cut.inc
${CC:-gcc} -O1 -Wall -DCUT="\"$o/cut.inc\"" t_lag_safe.c -o $o/t && $o/t; r=$?; rm -r $o; exit $r
