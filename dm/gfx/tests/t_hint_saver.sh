#!/bin/bash
# What the phone's clocks are told to aim at with battery saver on (android_main.c hint_target, hint_saver, taken from the file as they are; power_pace.h pp_saver): 85 % of the frame, not all of
#   it: with all of it every picture takes the whole frame, some frames come a refresh late, and the automatic resolution reads that as too slow (t_res_judge.c).   bash t_hint_saver.sh
set -u; cd "$(dirname "$0")/../../android/app/jni" || exit 1; W=$(mktemp -d)
{ cat <<'C'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "power_pace.h"
static int saver_, eco_ = 1, ab_ = -1; static power_pace g_pace;
static int power_saver(void) { return saver_; } static int eco_clocks(void) { return eco_; } static int dm_ab(const char *n) { return strcmp(n, "hint") ? -1 : ab_; }
C
sed -n '/^static int hint_saver(/,/^}/p;/^static int64_t hint_target(/,/^}/p' android_main.c
cat <<'C'
static int bad; static void ck(int64_t got, int pct, uint64_t of, const char *s) { int64_t want = (int64_t)of * pct / 100; int ok = got == want; printf("%s: %s: %.1f ms of %.1f, %d %% wanted\n", ok ? "ok" : "FAIL", s, got / 1e6, of / 1e6, pct); bad += !ok; }
int main(int c, char **v) {
    const uint64_t T30 = 33333333, T60 = 16666667; pp_init(&g_pace); int p = c > 1 ? atoi(v[1]) : 0;
    g_pace.pct = 90; ck(hint_target(T30), 90, T30, "battery saver off: the target it has grown to");
    saver_ = 1; ck(hint_target(T30), p ? p : 85, T30, "battery saver at 30");
    g_pace.pct = 75; ck(hint_target(T30), p ? p : 85, T30, "the same whatever the others aim at"); ck(hint_target(T60), p ? p : 75, T60, "at 60 fps as the others");
    g_pace.pct = 60; ck(hint_target(T60), p ? p : 60, T60, "at 60 fps, more room asked for after late frames"); eco_ = 0; ck(hint_target(T60), p ? p : 85, T60, "at 60 fps with a fixed target");
    ab_ = 0; ck(hint_target(T30), 100, T30, "DM_AB=hint, its first side"); ab_ = 1; ck(hint_target(T30), 75, T30, "and its second"); ab_ = -1; saver_ = 0; ck(hint_target(T30), 75, T30, "off again, fixed");
    printf("t_hint_saver: %s\n", bad ? "WRONG" : "all right"); return bad != 0;
}
C
} > "$W/t.c"; rc=0
gcc -O1 -Wall -Wextra -I. "$W/t.c" -o "$W/t" || exit 1
"$W/t" 2> "$W/log" || rc=1; grep -h battery "$W/log" | sort | uniq -c
echo "== DM_HINT_SAVER=100: as until 12-31"; DM_HINT_SAVER=100 "$W/t" 100 2> "$W/log" || rc=1; grep -h battery "$W/log" | sort | uniq -c
DM_HINT_SAVER=no "$W/t" > /dev/null 2>&1 || { echo "FAIL: DM_HINT_SAVER=no is not a percentage"; rc=1; }
rm -rf "$W"; [ $rc = 0 ] && echo "ALL RIGHT" || echo "FAILED"; exit $rc
