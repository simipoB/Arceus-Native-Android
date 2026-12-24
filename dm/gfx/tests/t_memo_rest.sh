#!/bin/sh
# t_memo_rest.c on gr_vk.c's own mm_resting; $1 = gr_vk.c (default: this tree's), BAD=3 puts the old value back (must fail)
set -e; cd "$(dirname "$0")"; F=${1:-../gr/gr_vk.c}; T=$(mktemp -d)
{ grep -E '^(enum|#define|typedef struct|static).*(MM_IMGS|mm_img\b)' "$F" | grep -v 'mm_resting'; sed -n '/^static int mm_resting(/,/^}/p' "$F"; } > "$T/mm_rest.inc"
[ -n "$BAD" ] && sed -i "s/m->bad = 2;/m->bad = $BAD;/" "$T/mm_rest.inc"
cc -O1 -w -I"$T" t_memo_rest.c -o "$T/t" && "$T/t"
