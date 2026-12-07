// nr_spv_light.h: a patch is applied only to the shader it was made for. cc -O1 -o t_spv_light t_spv_light.c && ./t_spv_light
//   ./t_spv_light <key>.spv <out.spv> [chain]: applies the key's patch to a real shader and writes it (then: spirv-val out.spv)
#include "../native/nr_spv_light.h"
#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint32_t m[256]; static size_t nm;
static void op(uint32_t code, int n, const uint32_t *a) { m[nm++] = (uint32_t)(n + 1) << 16 | code; for (int i = 0; i < n; i++) m[nm++] = a[i]; }
#define OP(code, ...) do { const uint32_t a_[] = { __VA_ARGS__ }; op(code, (int)(sizeof a_ / 4), a_); } while (0)
// a function: variables 10 and 11 (float, type 2) and 12 (int, type 3); 11 stored, then 10 stored, then 10 loaded into 20 and 11 loaded into 21.
//   swap_order: 10's load before 11's store. split: an OpLabel between 11's store and 10's load. twice: 10 loaded a second time
static void build(int swap_order, int split, int twice) {
    nm = 0; m[nm++] = 0x07230203u; m[nm++] = 0x10000; m[nm++] = 0; m[nm++] = 100; m[nm++] = 0;
    OP(SPV_OP_FUNCTION, 1, 50, 0, 51); OP(SPV_OP_LABEL, 52);
    OP(SPV_OP_VARIABLE, 2, 10, SPV_SC_FUNCTION); OP(SPV_OP_VARIABLE, 2, 11, SPV_SC_FUNCTION); OP(SPV_OP_VARIABLE, 3, 12, SPV_SC_FUNCTION);
    if (swap_order) { OP(SPV_OP_STORE, 10, 30); OP(SPV_OP_LOAD, 4, 20, 10); OP(SPV_OP_STORE, 11, 31); }
    else { OP(SPV_OP_STORE, 11, 31); OP(SPV_OP_STORE, 10, 30); if (split) OP(SPV_OP_LABEL, 53); OP(SPV_OP_LOAD, 4, 20, 10); }
    if (twice) OP(SPV_OP_LOAD, 4, 22, 10);
    OP(SPV_OP_LOAD, 4, 21, 11);
}
static int load_ptr(uint32_t result) { for (size_t i = 5; i < nm; i += m[i] >> 16) if ((m[i] & 0xffff) == SPV_OP_LOAD && m[i + 2] == result) return (int)m[i + 3]; return -1; }

int main(int argc, char **argv) {
    if (argc >= 3) {
        const char *hex = strrchr(argv[1], '/'); hex = hex ? hex + 1 : argv[1]; char key[17] = {0}; memcpy(key, hex, 16);
        const spv_light *p = spv_light_find(key, argc > 3 ? argv[3] : g_spv_light[0].chain); if (!p) { printf("no patch for %s\n", key); return 1; }
        FILE *f = fopen(argv[1], "rb"); if (!f) return 1; fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint32_t *w = malloc((size_t)n); if (fread(w, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
        const char *why; int ok = spv_light_apply(w, (size_t)n / 4, p, &why); printf("%s: %s %s\n", key, ok ? "applied" : "not applied:", why);
        f = fopen(argv[2], "wb"); fwrite(w, 1, (size_t)n, f); fclose(f); return !ok;
    }
    spv_light p = { "k", "c", "test", 1, { 10 }, { 11 } };
    const char *why;
    build(0, 0, 0); CHECK(spv_light_apply(m, nm, &p, &why) == 1); CHECK(load_ptr(20) == 11); CHECK(load_ptr(21) == 11);
    build(1, 0, 0); CHECK(spv_light_apply(m, nm, &p, &why) == 0); CHECK(load_ptr(20) == 10);    // the kept one stored after the load
    build(0, 1, 0); CHECK(spv_light_apply(m, nm, &p, &why) == 0); CHECK(load_ptr(20) == 10);    // another block
    build(0, 0, 1); CHECK(spv_light_apply(m, nm, &p, &why) == 0); CHECK(load_ptr(20) == 10);    // loaded twice
    spv_light q = { "k", "c", "test", 1, { 10 }, { 12 } };                                         // another type
    build(0, 0, 0); CHECK(spv_light_apply(m, nm, &q, &why) == 0); CHECK(load_ptr(20) == 10);
    spv_light r = { "k", "c", "test", 1, { 10 }, { 99 } };                                         // no such variable
    build(0, 0, 0); CHECK(spv_light_apply(m, nm, &r, &why) == 0);
    spv_light s = { "k", "c", "test", 2, { 10, 10 }, { 11, 12 } };                                 // one bad pair: nothing changes
    build(0, 0, 0); CHECK(spv_light_apply(m, nm, &s, &why) == 0); CHECK(load_ptr(20) == 10);
    build(0, 0, 0); m[0] = 0; CHECK(spv_light_apply(m, nm, &p, &why) == 0);                      // not SPIR-V
    build(0, 0, 0); m[nm - 4] = 99u << 16 | SPV_OP_LOAD; CHECK(spv_light_apply(m, nm, &p, &why) == 0);   // an instruction past the end
    CHECK(spv_light_find("3be95ee5087724c5", "ba40200b20b8") != NULL); CHECK(spv_light_find("3be95ee5087724c5", "000000000000") == NULL);
    printf(fails ? "t_spv_light: %d failed\n" : "t_spv_light: all passed\n", fails);
    return fails != 0;
}
