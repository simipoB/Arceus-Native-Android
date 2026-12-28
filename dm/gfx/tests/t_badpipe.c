// nr_badpipe.h: which form a pipeline that crashed the driver is made in. cc -Wall -Werror -o t t_badpipe.c && ./t
#include <stdio.h>
#include "../native/nr_badpipe.h"
static int bad; static void ck(int ok, const char *w) { if (!ok) { bad++; printf("FAIL %s\n", w); } }
static void add(bp_list *L, const char *s) { char b[80]; snprintf(b, sizeof b, "%s", s); bp_add(L, b); }
int main(void) {
    const char *V = "f0a3bbd30b24412e", *F = "d2f8e7dcec6dfdb7", *C = "eb4efa2c0ba49f2e"; bp_list L = { 0 };
    ck(bp_form_n(bp_crashes(&L, V, F), 0) == BP_FULL, "an empty list: as every pipeline");
    add(&L, "f0a3bbd30b24412e d2f8e7dcec6dfdb7\n"); add(&L, "eb4efa2c0ba49f2e -\n"); add(&L, "\n");
    ck(bp_form_n(bp_crashes(&L, V, F), 0) == BP_PLAIN && bp_form_n(bp_crashes(&L, C, NULL), 0) == BP_PLAIN, "the list of #48 (one crash each): tried again, plain");
    ck(bp_form_n(bp_crashes(&L, V, F), 1) == BP_SKIP, "Arm: left out at once, as before");
    ck(!bp_crashes(&L, V, NULL) && !bp_crashes(&L, V, C) && !bp_crashes(&L, F, V) && !bp_crashes(&L, "f0a3", F), "another pair with one of its shaders: untouched");
    add(&L, "f0a3bbd30b24412e d2f8e7dcec6dfdb7\r\n"); ck(bp_form_n(bp_crashes(&L, V, F), 0) == BP_NOOPT, "a second crash: without the optimizer");
    ck(bp_form_n(bp_crashes(&L, C, NULL), 0) == BP_PLAIN, "the other one stays where it was");
    add(&L, "f0a3bbd30b24412e d2f8e7dcec6dfdb7"); ck(bp_form_n(bp_crashes(&L, V, F), 0) == BP_SKIP, "a third: left out");
    add(&L, "f0a3bbd30b24412e d2f8e7dcec6dfdb7"); ck(bp_form_n(bp_crashes(&L, V, F), 0) == BP_SKIP, "and stays out");
    add(&L, "this line is far too long to be the names of two shaders at all"); ck(L.n == 2, "a damaged line is no name");
    for (int i = 0; i < 5000; i++) { char b[40]; snprintf(b, sizeof b, "%016x -", i); bp_add(&L, b); }
    ck(L.n == BP_MAX && bp_crashes(&L, "0000000000000005", NULL) == 1 && bp_crashes(&L, V, F) == 4, "a very long list: read up to its limit");
    printf("%s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
