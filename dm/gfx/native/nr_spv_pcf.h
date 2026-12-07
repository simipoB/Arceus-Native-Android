// Lighter filters, found in any game's translated SPIR-V when it is loaded (nr_shader.c spv_get, DM_NR_LIGHT_SHADERS=1); no table of shaders.
//   A filter here: a chain of 8 or more links acc' = Fma(x, w, acc) with one weight w for every link (the same id, or loads of the same uniform), each link's
//   acc the link before's result, directly or through a Function variable stored once. Every second link's x then reads the x of the link before it: the same
//   average of half the taps; what only fed the unread x (its samples, compares, the per-tap tests) is dead code the driver's compiler drops. Two ways, both
//   checked by dominance in the function's control-flow graph: x direct (its id written in, used nowhere else, the neighbour's definition dominating the Fma),
//   or x loaded from a Function variable stored once (the load's pointer becomes the neighbour's variable, whose one store dominates the load).
//   Sword / Shield: 109 of route 4's shaders, 4 of their 10 shadow compares (19 samples -> 15 after optimisation); Scarlet / Violet: the shadow mask and two of
//   the heaviest materials, 7 of 16 taps each (40 -> 26 samples, 20-25 % fewer instructions after optimisation), 12-06. Only operand words change.
#ifndef NR_SPV_PCF_H
#define NR_SPV_PCF_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PCF_OP_FUNCTION = 54, PCF_OP_FEND = 56, PCF_OP_VARIABLE = 59, PCF_OP_LOAD = 61, PCF_OP_STORE = 62, PCF_OP_ACCESS = 65, PCF_OP_EXTINST = 12,
       PCF_OP_LABEL = 248, PCF_OP_BRANCH = 249, PCF_OP_BRANCHC = 250, PCF_OP_SWITCH = 251, PCF_GLSL_FMA = 50, PCF_SC_FUNCTION = 7, PCF_MAXB = 4096 };

static int pcf_nores(uint32_t op) {   // opcodes without a result id at word 2
    switch (op) { case 62: case 249: case 250: case 247: case 246: case 253: case 254: case 252: case 251: case 99: case 224: case 225: case 63: case 8: case 317:
                  case 56: case 248: case 5: case 6: case 71: case 72: case 15: case 16: case 17: case 10: case 14: case 3: case 4: case 54: case 55: return 1; }
    return 0;
}
typedef struct {
    uint32_t *w; size_t n; uint32_t bound;
    uint32_t *defn, *uses, *nst, *stw, *nld, *fma, *nxt, *ibk, *ipos;   // by id: definition word, uses, stores / last store word, loads, Fma word; by word: block, order
    uint8_t *fvar;
    int nb; uint32_t *blab; uint64_t *dom; int dw;                // the current function's blocks (label ids) and their dominator sets
} pcf_m;
static int pcf_bidx(const pcf_m *m, uint32_t lab) { for (int i = 0; i < m->nb; i++) if (m->blab[i] == lab) return i; return -1; }
static int pcf_dominates(const pcf_m *m, uint32_t ia, uint32_t ib) {   // the instruction at word ia dominates the one at word ib (one function)
    int ba = (int)m->ibk[ia] - 1, bb = (int)m->ibk[ib] - 1;
    if (ba < 0 || bb < 0) return 0;
    if (ba == bb) return m->ipos[ia] < m->ipos[ib];
    return (int)(m->dom[(size_t)bb * m->dw + ba / 64] >> (ba % 64) & 1);
}
static uint32_t pcf_var(const pcf_m *m, uint32_t x) {   // x loaded from a Function variable stored exactly once: that variable
    if (!x || x >= m->bound || !m->defn[x]) return 0;
    const uint32_t *in = m->w + m->defn[x];
    if ((in[0] & 0xffff) != PCF_OP_LOAD) return 0;
    uint32_t v = in[3]; return v < m->bound && m->fvar[v] && m->nst[v] == 1 ? v : 0;
}
static uint32_t pcf_value(const pcf_m *m, uint32_t x) { uint32_t v = pcf_var(m, x); return v ? m->w[m->stw[v] + 2] : x; }
static int pcf_weq(const pcf_m *m, uint32_t a, uint32_t b) {   // two weights the same: one id (a constant), or loads of the same uniform (same base and index ids)
    a = pcf_value(m, a); b = pcf_value(m, b);
    if (a == b) return 1;
    if (!a || !b || a >= m->bound || b >= m->bound || !m->defn[a] || !m->defn[b]) return 0;
    const uint32_t *la = m->w + m->defn[a], *lb = m->w + m->defn[b];
    if ((la[0] & 0xffff) != PCF_OP_LOAD || (lb[0] & 0xffff) != PCF_OP_LOAD || la[1] != lb[1]) return 0;
    if (la[3] == lb[3]) return !m->fvar[la[3]];
    uint32_t pa = la[3], pb = lb[3]; if (pa >= m->bound || pb >= m->bound || !m->defn[pa] || !m->defn[pb]) return 0;
    const uint32_t *ca = m->w + m->defn[pa], *cb = m->w + m->defn[pb];
    if ((ca[0] & 0xffff) != PCF_OP_ACCESS || (cb[0] & 0xffff) != PCF_OP_ACCESS || ca[0] != cb[0] || ca[1] != cb[1] || m->fvar[ca[3]]) return 0;
    for (uint32_t j = 3; j < (ca[0] >> 16); j++) if (ca[j] != cb[j]) return 0;
    return 1;
}
// One function's blocks (words f0..f1): labels, edges, dominator sets (iterative, bit sets). 0: too many blocks
static int pcf_doms(pcf_m *m, size_t f0, size_t f1) {
    m->nb = 0;
    for (size_t i = f0; i < f1; i += m->w[i] >> 16) if ((m->w[i] & 0xffff) == PCF_OP_LABEL) { if (m->nb >= PCF_MAXB) return 0; m->blab[m->nb++] = m->w[i + 1]; }
    if (!m->nb) return 1;
    m->dw = (m->nb + 63) / 64;
    uint32_t *ps = calloc((size_t)m->nb * 8, sizeof *ps); int *np = calloc((size_t)m->nb, sizeof *np); uint64_t *t = calloc((size_t)m->dw, 8);
    free(m->dom); m->dom = calloc((size_t)m->nb * m->dw, 8);
    if (!ps || !np || !t || !m->dom) { free(ps); free(np); free(t); return 0; }
    int b = -1, ok = 1;
    for (size_t i = f0; i < f1; i += m->w[i] >> 16) {   // predecessors (up to 8 each; a block with more: give up on this function)
        uint32_t op = m->w[i] & 0xffff, wc = m->w[i] >> 16;
        if (op == PCF_OP_LABEL) b++;
        uint32_t s[64]; int ns = 0;
        if (op == PCF_OP_BRANCH) s[ns++] = m->w[i + 1];
        else if (op == PCF_OP_BRANCHC) { s[ns++] = m->w[i + 2]; s[ns++] = m->w[i + 3]; }
        else if (op == PCF_OP_SWITCH) { s[ns++] = m->w[i + 2]; for (uint32_t j = 4; j < wc && ns < 64; j += 2) s[ns++] = m->w[i + j]; }
        for (int k = 0; k < ns; k++) { int d = pcf_bidx(m, s[k]); if (d < 0 || b < 0) continue; if (np[d] >= 8) { ok = 0; continue; } ps[(size_t)d * 8 + np[d]++] = (uint32_t)b; }
    }
    for (int i = 0; i < m->nb; i++) for (int k = 0; k < m->dw; k++) m->dom[(size_t)i * m->dw + k] = i ? ~0ull : 0;
    m->dom[0] = 1;
    for (int ch = 1; ok && ch; ) { ch = 0;
        for (int i = 1; i < m->nb; i++) {
            if (!np[i]) { for (int k = 0; k < m->dw; k++) t[k] = 0; }
            else { memcpy(t, m->dom + (size_t)ps[(size_t)i * 8] * m->dw, (size_t)m->dw * 8); for (int p = 1; p < np[i]; p++) for (int k = 0; k < m->dw; k++) t[k] &= m->dom[(size_t)ps[(size_t)i * 8 + p] * m->dw + k]; }
            t[i / 64] |= 1ull << (i % 64);
            if (memcmp(t, m->dom + (size_t)i * m->dw, (size_t)m->dw * 8)) { memcpy(m->dom + (size_t)i * m->dw, t, (size_t)m->dw * 8); ch = 1; } } }
    free(ps); free(np); free(t); return ok;
}
// Applies the pairing to spv (n words) in place; returns how many links now read their neighbour's x (0: nothing fitted)
static int spv_pcf_apply(uint32_t *w, size_t n) {
    if (n < 6 || w[0] != 0x07230203u) return 0;
    pcf_m m; memset(&m, 0, sizeof m); m.w = w; m.n = n; m.bound = w[3]; if (!m.bound || m.bound > (1u << 22)) return 0;
    int done = 0; uint32_t *rw = NULL, *rv = NULL; int nr = 0;   // the rewrites (word, value), made at the end
    m.defn = calloc(m.bound, 4); m.uses = calloc(m.bound, 4); m.nst = calloc(m.bound, 4); m.stw = calloc(m.bound, 4); m.nld = calloc(m.bound, 4); m.fma = calloc(m.bound, 4); m.nxt = calloc(m.bound, 4);
    m.fvar = calloc(m.bound, 1); m.ibk = calloc(n, 4); m.ipos = calloc(n, 4); m.blab = calloc(PCF_MAXB, 4);
    rw = calloc(4096, 4); rv = calloc(4096, 4);
    if (!m.nxt || !m.defn || !m.uses || !m.nst || !m.stw || !m.nld || !m.fma || !m.fvar || !m.ibk || !m.ipos || !m.blab || !rw || !rv) goto out;
    for (size_t f0 = 5; f0 < n; ) {   // each function on its own (ids are module-wide; one function's facts only)
        while (f0 < n && (w[f0] & 0xffff) != PCF_OP_FUNCTION) { uint32_t wc = w[f0] >> 16; if (!wc) goto out; f0 += wc; }
        if (f0 >= n) break;
        size_t f1 = f0; uint32_t blk = 0, ord = 0;
        for (size_t i = f0; i < n; ) { uint32_t wc = w[i] >> 16; if (!wc || i + wc > n) goto out; if ((w[i] & 0xffff) == PCF_OP_FEND) { f1 = i + wc; break; } i += wc; }
        if (f1 == f0) goto out;
        if (!pcf_doms(&m, f0, f1)) { f0 = f1; continue; }
        // facts (ids of other functions are not touched: they are reset as each function starts)
        memset(m.uses, 0, m.bound * 4); memset(m.nst, 0, m.bound * 4); memset(m.nld, 0, m.bound * 4); memset(m.fma, 0, m.bound * 4); memset(m.nxt, 0, m.bound * 4);
        for (size_t i = f0; i < f1; ) {
            uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            if (op == PCF_OP_LABEL) blk = (uint32_t)pcf_bidx(&m, w[i + 1]) + 1;
            m.ibk[i] = blk; m.ipos[i] = ++ord;
            if (!pcf_nores(op) && wc >= 3 && w[i + 2] < m.bound) m.defn[w[i + 2]] = (uint32_t)i;
            if (op == PCF_OP_VARIABLE && wc >= 4 && w[i + 3] == PCF_SC_FUNCTION && w[i + 2] < m.bound) m.fvar[w[i + 2]] = 1;
            if (op == PCF_OP_STORE && w[i + 1] < m.bound) { m.nst[w[i + 1]]++; m.stw[w[i + 1]] = (uint32_t)i; }
            if (op == PCF_OP_LOAD && wc >= 4 && w[i + 3] < m.bound) m.nld[w[i + 3]]++;
            for (uint32_t j = pcf_nores(op) ? 1 : 3; j < wc; j++) { if (op == PCF_OP_EXTINST && j == 4) continue; if (w[i + j] < m.bound) m.uses[w[i + j]]++; }
            if (op == PCF_OP_EXTINST && wc == 8 && w[i + 4] == PCF_GLSL_FMA && w[i + 2] < m.bound) m.fma[w[i + 2]] = (uint32_t)i;
            i += wc;
        }
        // chains: a link's acc (c) is the link before's result; nxt[r]: the one link following r (~0: more than one, the chain ends there)
        for (size_t k = f0; k < f1; k += w[k] >> 16)
            if ((w[k] & 0xffff) == PCF_OP_EXTINST && (w[k] >> 16) == 8 && w[k + 4] == PCF_GLSL_FMA) { uint32_t c = pcf_value(&m, w[k + 7]);
                if (c < m.bound && m.fma[c]) m.nxt[c] = m.nxt[c] ? ~0u : (uint32_t)k; }
        for (size_t i = f0; i < f1; i += w[i] >> 16) {
            if ((w[i] & 0xffff) != PCF_OP_EXTINST || (w[i] >> 16) != 8 || w[i + 4] != PCF_GLSL_FMA) continue;
            uint32_t c = pcf_value(&m, w[i + 7]);
            if (c < m.bound && m.fma[c]) continue;   // (not a chain's first link)
            uint32_t L[64]; int nl = 0; uint32_t r = w[i + 2], li = (uint32_t)i; L[nl++] = li;
            while (r < m.bound && m.nxt[r] && m.nxt[r] != ~0u && nl < 64) { uint32_t nx = m.nxt[r]; L[nl++] = nx; r = w[nx + 2]; }
            if (nl < 8) continue;
            int xj = 0;   // the weight: b in every link (x = a), or a in every link (x = b)
            { int okb = 1, oka = 1; for (int k = 1; k < nl; k++) { if (!pcf_weq(&m, w[L[k] + 6], w[L[0] + 6])) okb = 0; if (!pcf_weq(&m, w[L[k] + 5], w[L[0] + 5])) oka = 0; }
              xj = okb ? 5 : oka ? 6 : 0; }
            if (!xj) continue;
            int pairs = 0; uint32_t pw[32], pv[32];
            for (int t = 0; t + 1 < nl && pairs < 32; ) {
                uint32_t x0 = w[L[t] + xj], x1 = w[L[t + 1] + xj], v0 = pcf_var(&m, x0), v1 = pcf_var(&m, x1);
                if (v0 && v1 && v0 != v1 && m.nld[v1] == 1 && m.defn[x1] && pcf_dominates(&m, m.stw[v0], m.defn[x1])) { pw[pairs] = m.defn[x1] + 3; pv[pairs++] = v0; t += 2; continue; }
                if (!v0 && !v1 && x1 < m.bound && m.uses[x1] == 1 && x0 < m.bound && m.defn[x0] && pcf_dominates(&m, m.defn[x0], L[t + 1])) { pw[pairs] = L[t + 1] + (uint32_t)xj; pv[pairs++] = x0; t += 2; continue; }
                t++;
            }
            if (pairs >= 3) for (int k = 0; k < pairs && nr < 4096; k++) { rw[nr] = pw[k]; rv[nr++] = pv[k]; }
        }
        f0 = f1;
    }
    for (int k = 0; k < nr; k++) w[rw[k]] = rv[k];
    done = nr;
out:
    free(m.defn); free(m.uses); free(m.nst); free(m.stw); free(m.nld); free(m.fma); free(m.nxt); free(m.fvar); free(m.ibk); free(m.ipos); free(m.blab); free(m.dom); free(rw); free(rv);
    return done;
}
#endif
