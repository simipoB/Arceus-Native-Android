// Lighter versions of the games' heaviest shaders, made from the game's own translated SPIR-V when it is loaded (nr_shader.c spv_get), never from a copy of it.
//   A patch points some of a shader's loads at other variables of the same type: the values a shader sums from many texture taps then come from fewer taps, the
//   others' results are no longer read, and the driver's compiler drops their samples and compares as dead code. Nothing else of the shader changes (bindings,
//   inputs, outputs, the reflection).
//   A patch is checked against the shader before it is applied, and the shader stays as it is when anything is off: each "from" is a Function variable loaded
//   exactly once; each "to" is a Function variable of the same type, stored exactly once, and that store comes earlier in the same block as the load it replaces.
//   A different translator (another DMSH_CHAIN) gives other ids, so a patch names the chain it was made for.
// On with DM_NR_LIGHT_SHADERS=1 (quality_tier.h: the mid and low tiers). Test: dm/gfx/tests/t_spv_light.c
#ifndef NR_SPV_LIGHT_H
#define NR_SPV_LIGHT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { const char *key, *chain, *what; int n; uint32_t from[16], to[16]; } spv_light;

static const spv_light g_spv_light[] = {
    // Legends: Arceus, the field's shadow mask (R8, full resolution: 3.07 ms of the S25+'s 18 ms a frame, the costliest pass, 12-05). Its filter takes 16 taps
    //   of the shadow map and averages the 16 compares (x 0.0625); every second tap's compare is read in place of its neighbour's: 8 taps, each counted twice,
    //   the same average of fewer samples. PC golden (field p5401): 0.013 % of pixels change by more than 8 of 255, at most 39 (shadow edges a little coarser)
    { "3be95ee5087724c5", "ba40200b20b8", "Legends: Arceus shadow mask, 8 of its 16 shadow-map taps", 8,
      { 1550, 1568, 1598, 1638, 1648, 1662, 1674, 1686 },
      { 1554, 1562, 1574, 1634, 1644, 1656, 1668, 1680 } },
    // Legends: Arceus, three full-resolution passes (RGBA16F, one draw each) with the same 16-tap sun-shadow filter; every second offset's compare read in place
    //   of its neighbour's as above (pairs made by tools/spv_light_pcf8.py; a pair need not be neighbours: each kept tap is counted twice either way)
    { "1e85083046d14416", "ba40200b20b8", "Legends: Arceus lit pass (1e85), 8 of its 16 shadow-map taps", 8,
      { 1337, 1351, 1365, 1409, 1417, 1497, 1509, 1521 },
      { 1345, 1341, 1357, 1433, 1405, 1455, 1501, 1513 } },
    { "a4e51172e7c5e42a", "ba40200b20b8", "Legends: Arceus lit pass (a4e5), 8 of its 16 shadow-map taps", 8,
      { 1114, 1134, 1190, 1202, 1234, 1288, 1296, 1306 },
      { 1124, 1118, 1140, 1196, 1230, 1246, 1292, 1302 } },
    { "fa3842a1714385d7", "ba40200b20b8", "Legends: Arceus lit pass (fa38), 8 of its 16 shadow-map taps", 8,
      { 1032, 1102, 1114, 1162, 1194, 1210, 1246, 1338 },
      { 1074, 1098, 1080, 1134, 1176, 1108, 1218, 1330 } },
};

enum { SPV_OP_FUNCTION = 54, SPV_OP_VARIABLE = 59, SPV_OP_LOAD = 61, SPV_OP_STORE = 62, SPV_OP_LABEL = 248, SPV_SC_FUNCTION = 7 };

// The patch for a shader key (hex) and translator chain, or NULL
static const spv_light *spv_light_find(const char *hex, const char *chain) {
    for (size_t i = 0; i < sizeof g_spv_light / sizeof *g_spv_light; i++)
        if (!strcmp(g_spv_light[i].key, hex) && !strcmp(g_spv_light[i].chain, chain)) return &g_spv_light[i];
    return NULL;
}

// Applies p to the SPIR-V (nw words). 1: applied; 0: the shader is not the one the patch was made for, left unchanged; why (when not NULL): what did not match
static int spv_light_apply(uint32_t *w, size_t nw, const spv_light *p, const char **why) {
    const char *dummy; if (!why) why = &dummy; *why = "";
    if (nw < 5 || w[0] != 0x07230203u || p->n < 1 || p->n > 16) { *why = "not SPIR-V"; return 0; }
    // for each from / to: its variable's type, where its loads and stores are, and the block (OpLabel count) each lies in
    struct { uint32_t type; int vars, loads, stores; size_t load_at, store_at; int load_blk, store_blk; } f[16], t[16];
    memset(f, 0, sizeof f); memset(t, 0, sizeof t);
    int blk = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (wc == 0 || i + wc > nw) { *why = "malformed instruction stream"; return 0; }
        if (op == SPV_OP_LABEL || op == SPV_OP_FUNCTION) blk++;
        for (int k = 0; k < p->n; k++) {
            if (op == SPV_OP_VARIABLE && wc >= 4 && w[i + 3] == SPV_SC_FUNCTION) {
                if (w[i + 2] == p->from[k]) { f[k].vars++; f[k].type = w[i + 1]; }
                if (w[i + 2] == p->to[k]) { t[k].vars++; t[k].type = w[i + 1]; }
            }
            if (op == SPV_OP_LOAD && wc >= 4) {
                if (w[i + 3] == p->from[k]) { f[k].loads++; f[k].load_at = i; f[k].load_blk = blk; }
            }
            if (op == SPV_OP_STORE && wc >= 3) {
                if (w[i + 1] == p->from[k]) f[k].stores++;
                if (w[i + 1] == p->to[k]) { t[k].stores++; t[k].store_at = i; t[k].store_blk = blk; }
            }
        }
        i += wc;
    }
    for (int k = 0; k < p->n; k++) {
        if (f[k].vars != 1 || t[k].vars != 1) { *why = "a variable is missing"; return 0; }
        if (f[k].type != t[k].type) { *why = "a variable's type differs"; return 0; }
        if (f[k].loads != 1) { *why = "a replaced variable is not loaded exactly once"; return 0; }
        if (t[k].stores != 1) { *why = "a kept variable is not stored exactly once"; return 0; }
        if (t[k].store_at >= f[k].load_at || t[k].store_blk != f[k].load_blk) { *why = "a kept variable is not stored before the load, in its block"; return 0; }
    }
    for (int k = 0; k < p->n; k++) w[f[k].load_at + 3] = p->to[k];
    return 1;
}
#endif
