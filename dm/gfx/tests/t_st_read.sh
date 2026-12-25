#!/bin/bash
# t_st_read.c on the functions as they are in nr_exec.c; run from dm/gfx/tests
o=$(mktemp -d); f=../native/nr_exec.c
awk '/^enum \{ ST_P = 1024/{p=1} /^static int g_end_line;/{p=0} p{print}' $f > $o/cut.inc
awk '/^static int storeskip_on/{p=1} /^int g_nr_sgsr_bind;/{p=0} p{print}' $f >> $o/cut.inc
awk '/^int nr_st_pass_next/{p=1} /^static int st_skip\(/{p=0} p{print}' $f >> $o/cut.inc
grep "^static int st_place" $f > $o/a; cat $o/cut.inc >> $o/a; awk "!(/^static int st_place/ && n++)" $o/a > $o/cut.inc
${CC:-gcc} -O1 -w -DCUT="\"$o/cut.inc\"" t_st_read.c -o $o/t && { DM_NR_ST_PLACE=1 $o/t; a=$?; $o/t; b=$?; }; rm -r $o; exit $((a + b))
