#!/bin/bash
# t_pool_bare.c against the real code: MemoryPoolInitialize as the game renderer has it (gr_nvn_pure.inc, which answers first under DM_GR=2) and as hle_nvn.c has it (the
#   older engine, and what gr_nvn_gen.py copies from), nr_core.c's list of pools left bare, nr_api.c's nr_pool_add_ex, the selector's wrappers.     bash t_pool_bare.sh
set -e; cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -r "$T"' EXIT; bad=0
block() { awk -v n="$2" 'index($0,n)==1{on=1} on{print} on&&/^}/{exit}' "$1"; }
{ sed -n '/^#define NBARE/,/^static int bare_has/p' ../native/nr_core.c; } > "$T/bare_cut.h"
{ grep -E '^void (vk_mtl|nr)_pool_(add|add_ex|flags)\(.*;' ../rsel/rsel_select.c; for n in add add_ex flags; do block ../rsel/rsel_select.c "void mtl_pool_$n("; done; grep '^void nr_pool_add_ex(.*{' ../native/nr_api.c; } > "$T/rsel_cut.h"
grep -q 'mtl_pool_add_ex' "$T/rsel_cut.h" && grep -q '^void mtl_pool_add_ex(' "$T/rsel_cut.h" || { grep -q '^void mtl_pool_add_ex(' ../nvn/nvn_vk.c && echo '#define OLD_ENGINES_OWN_EX' >> "$T/rsel_cut.h"; }   # (no such name in this tree's selector: hle_nvn.c would reach the older engine's own function)
for f in gr/gr_nvn_pure.inc nvn/hle_nvn.c; do
  block "../$f" "$(grep -oE '^(GRN|NVN)\(nvnMemoryPoolInitialize,' "../$f")" > "$T/init_cut.h"; echo "$f:"
  ${CC:-gcc} -O1 -g -w ${SAN:-} -I"$T" -I../nvn -I../nvn/include t_pool_bare.c -o "$T/t" -lpthread
  for a in on off; do DM_NR_RTPOOL_BARE=$([ $a = on ] && echo 1 || echo 0) "$T/t" $a || bad=1; done; done
exit $bad
