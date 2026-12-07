// Lighter shadow filters, found in any game's translated SPIR-V when it is loaded (nr_shader.c spv_get, DM_NR_LIGHT_SHADERS=1); no table of shaders.
//   A filter here: 8 or more depth-compare samples (OpImageSampleDref*) of one shadow map in one block, each result used once, as a or b of an Fma or an
//   operand of an FMul, in that same block. Taps weighted by the same value (the same uniform, the same constant) are paired, and the second of each pair reads
//   its neighbour's compare: the same average of fewer samples; the unread samples are dead code the driver's compiler drops. Only operand words change.
//   Sword / Shield: 109 of route 4's shaders (its forward-lit materials, 10 taps of a 1024 x 1024 map) go from 10 samples to 6, 12-06.
#ifndef NR_SPV_PCF_H
#define NR_SPV_PCF_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PCF_OP_FUNCTION = 54, PCF_OP_LOAD = 61, PCF_OP_ACCESS = 65, PCF_OP_SAMPLED = 86, PCF_OP_DREF_I = 89, PCF_OP_DREF_E = 90, PCF_OP_EXTINST = 12,
       PCF_OP_FMUL = 133, PCF_OP_LABEL = 248, PCF_GLSL_FMA = 50, PCF_MAXT = 64 };

typedef struct { uint32_t at, res, img, blk, use_at, wkey; } pcf_tap;   // (wkey: the weight's id)

// The pointer an id was loaded from (through an OpSampledImage's image), or 0. def[id]: the word index of its defining instruction
static uint32_t pcf_src(const uint32_t *w, const uint32_t *def, uint32_t bound, uint32_t id) {
    for (int k = 0; k < 4 && id && id < bound && def[id]; k++) {
        const uint32_t *in = w + def[id]; uint32_t op = in[0] & 0xffff;
        if (op == PCF_OP_SAMPLED) { id = in[3]; continue; }
        return op == PCF_OP_LOAD ? in[3] : 0;
    }
    return 0;
}
// Two weights the same: one id (a constant), or loads through access chains with the same base and indices (the same uniform)
static int pcf_weq(const uint32_t *w, const uint32_t *def, uint32_t bound, uint32_t a, uint32_t b) {
    if (a == b) return 1;
    if (!a || !b || a >= bound || b >= bound || !def[a] || !def[b]) return 0;
    const uint32_t *la = w + def[a], *lb = w + def[b];
    if ((la[0] & 0xffff) != PCF_OP_LOAD || (lb[0] & 0xffff) != PCF_OP_LOAD || la[1] != lb[1]) return 0;
    if (la[3] == lb[3]) return 1;
    uint32_t pa = la[3], pb = lb[3]; if (pa >= bound || pb >= bound || !def[pa] || !def[pb]) return 0;
    const uint32_t *ca = w + def[pa], *cb = w + def[pb];
    if ((ca[0] & 0xffff) != PCF_OP_ACCESS || (cb[0] & 0xffff) != PCF_OP_ACCESS || ca[0] != cb[0] || ca[1] != cb[1]) return 0;
    for (uint32_t j = 3; j < (ca[0] >> 16); j++) if (ca[j] != cb[j]) return 0;   // (base and every index the same ids: constants as indices)
    return 1;
}
// Applies the pairing to spv (n words) in place; returns the number of samples left out (0: nothing fitted)
static int spv_pcf_apply(uint32_t *w, size_t n) {
    if (n < 6 || w[0] != 0x07230203u) return 0;
    uint32_t bound = w[3]; if (!bound || bound > (1u << 22)) return 0;
    uint32_t *def = calloc(bound, sizeof *def), *nuse = calloc(bound, sizeof *nuse), *usew = calloc(bound, sizeof *usew), *useb = calloc(bound, sizeof *useb);
    pcf_tap *t = calloc(4096, sizeof *t); int nt = 0, left = 0;
    if (!def || !nuse || !usew || !useb || !t) goto out;
    // one pass: definitions (an instruction's result id is word 2 for these opcodes), blocks, taps, and every id's uses inside functions
    int infn = 0; uint32_t blk = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) goto out;
        if (op == PCF_OP_FUNCTION) infn = 1;
        if (op == PCF_OP_LABEL && wc >= 2) blk = w[i + 1];
        if ((op == PCF_OP_LOAD || op == PCF_OP_ACCESS || op == PCF_OP_SAMPLED || op == PCF_OP_DREF_I || op == PCF_OP_DREF_E) && wc >= 4 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (infn && (op == PCF_OP_DREF_I || op == PCF_OP_DREF_E) && wc >= 5 && nt < 4096) t[nt++] = (pcf_tap){ (uint32_t)i, w[i + 2], w[i + 3], blk, 0, 0 };
        if (infn) for (uint32_t j = 1; j < wc; j++) { uint32_t v = w[i + j]; if (v < bound) { nuse[v]++; usew[v] = (uint32_t)(i + j); useb[v] = blk; } }
        i += wc;
    }
    // each tap: one use besides its own definition (its result word), in its block, as a / b of an Fma or an FMul operand; the other factor its weight
    for (int k = 0; k < nt; k++) {
        pcf_tap *p = &t[k]; uint32_t r = p->res; p->use_at = 0;
        if (r >= bound || nuse[r] != 2 || useb[r] != p->blk) continue;   // (2: its definition and the one use; the use is the later)
        uint32_t u = usew[r];
        // the instruction holding word u: walk from the tap forward (the use follows it in the same block)
        size_t i = p->at; uint32_t wc = 0, op = 0;
        while (i < n) { wc = w[i] >> 16; op = w[i] & 0xffff; if (!wc) break; if (u >= i && u < i + wc) break; i += wc; }
        if (i >= n || !wc) continue;
        uint32_t j = u - (uint32_t)i, other;
        if (op == PCF_OP_EXTINST && wc == 8 && w[i + 4] == PCF_GLSL_FMA && (j == 5 || j == 6)) other = w[i + (j == 5 ? 6 : 5)];
        else if (op == PCF_OP_FMUL && wc == 5 && (j == 3 || j == 4)) other = w[i + (j == 3 ? 4 : 3)];
        else continue;
        p->use_at = u; p->wkey = other;
    }
    // groups: one block, one shadow map, 8+ taps all fitting; pairs within each weight
    for (int k = 0; k < nt; k++) {
        if (!t[k].res) continue;
        uint32_t src = pcf_src(w, def, bound, t[k].img); int m = 0, fit = 1; int idx[PCF_MAXT];
        for (int q = k; q < nt; q++) if (t[q].res && t[q].blk == t[k].blk && pcf_src(w, def, bound, t[q].img) == src) { if (m < PCF_MAXT) idx[m++] = q; else fit = 0; }
        for (int q = 0; q < m; q++) { if (!t[idx[q]].use_at) fit = 0; }
        if (src && fit && m >= 8) {
            int done[PCF_MAXT] = { 0 };
            for (int a = 0; a < m; a++) if (!done[a]) { done[a] = 1;
                for (int b = a + 1; b < m; b++) if (!done[b] && pcf_weq(w, def, bound, t[idx[b]].wkey, t[idx[a]].wkey)) { done[b] = 1; w[t[idx[b]].use_at] = t[idx[a]].res; left++; break; } }
        }
        for (int q = 0; q < m; q++) t[idx[q]].res = 0;   // (this group decided)
        t[k].res = 0;
    }
out:
    free(def); free(nuse); free(usew); free(useb); free(t);
    return left;
}
#endif
