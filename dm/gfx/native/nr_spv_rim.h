// Legends: Arceus's sharp outline on ground and rocks, drawn in the sun only (nr_shader.c spv_get; DM_ARC_RIM=0: the game's own).
//   The lighting shaders read eight materials' rows from the scene's block c3: the outline's colour in the sun (row 12 + id), in the shade (20 + id), its power (28 + id).
//   The game's data gives ids 0 and 1, ground and rocks, a sharp outline (power 12 to 45) whose colour in the shade is purple, teal or orange by the time of day; on
//   bumps seen edge-on it lay as flat coloured patches. Here the shade's colour of those two becomes the sun's at strength 0, by how sharp the outline is
//   (none at power 5 and below, all of it from 10): the outline then fades out with the sun's light. Every other material's is untouched, bit for bit.
//   A patch to the game's own SPIR-V as it is loaded, nothing of the game's here: the reads of row 20 + id are found by their offset (320 and 328 bytes) followed
//   through the translator's registers; there must be exactly four, each its own load of c3, or the shader is left as it is. Each becomes a call to a small function.
#ifndef NR_SPV_RIM_H
#define NR_SPV_RIM_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static int spv_rim_is(const char *hex) {
    static const char *const K[] = { "6bb50ca4f4f84f56", "fa3842a1714385d7", "acf9f5473566c02a", "73f1192ee209ab42" };   // ground and others, with two outputs or one
    for (int i = 0; i < 4; i++) if (!strcmp(hex, K[i])) return 1;
    return 0;
}
static uint32_t *spv_rim(const uint32_t *code, size_t words, size_t *out_words) {
    enum { OpExtInstImport = 11, OpExtInst = 12, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionParameter = 55,
           OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpDecorate = 71, OpBitcast = 124, OpIAdd = 128, OpFAdd = 129,
           OpISub = 130, OpFSub = 131, OpFMul = 133, OpSelect = 169, OpIEqual = 170, OpSLessThan = 177, OpShiftRightLogical = 194, OpBitwiseAnd = 199, OpLabel = 248, OpReturnValue = 254 };
    if (words < 5 || code[0] != 0x07230203u) return NULL;
    uint32_t bound = code[3]; if (bound < 2 || bound > (1u << 22)) return NULL;
    uint8_t *mark = calloc(bound, 1), *var = calloc(bound, 1), *stores = calloc(bound, 1); uint32_t *cval = calloc(bound, 4), *type = calloc(bound, 4), *out = NULL;
    uint32_t c3 = 0, glsl = 0, boolt = 0, intt = 0, floatt = 0, ptrt = 0, zero = 0, site[5]; size_t first_fn = 0; int ns = 0;
    if (!mark || !var || !stores || !cval || !type) goto done;
#define EACH for (size_t i = 5; i < words; i += code[i] >> 16)
    EACH { uint32_t n = code[i] >> 16, op = code[i] & 0xffff; const uint32_t *x = code + i; if (!n || i + n > words) goto done;
        if (op == OpExtInstImport && n >= 3 && !strncmp((const char *)(x + 2), "GLSL.std.450", (n - 2) * 4)) glsl = x[1];
        else if (op == OpTypeBool) boolt = x[1];
        else if (op == OpTypeInt && x[2] == 32 && x[3] == 1) intt = x[1];
        else if (op == OpTypeFloat && x[2] == 32) floatt = x[1];
        else if (op == OpDecorate && n == 4 && x[2] == 33 && x[3] == 12) c3 = x[1];   // (Binding 12)
        else if (op == OpConstant && n == 4 && x[2] < bound && x[1] < bound) { cval[x[2]] = x[3]; type[x[2]] = x[1]; }
        else if (op == OpVariable && x[2] < bound) var[x[2]] = x[3] == 7;
        else if (op == OpStore && x[1] < bound && stores[x[1]] < 2) stores[x[1]]++;
        else if (op == OpFunction && !first_fn) first_fn = i; }
    if (!c3 || c3 >= bound || !glsl || !intt || !floatt || !first_fn) goto done;
    // (in order: the translator writes each register once, before it is read)
    EACH { uint32_t n = code[i] >> 16, op = code[i] & 0xffff; const uint32_t *x = code + i;
#define M(id) ((id) < bound && mark[id])
#define SRC(id) ((id) < bound && type[id] == intt && (cval[id] == 320 || cval[id] == 328))
        if (n >= 4 && x[2] >= bound) { if (op != OpExtInst && op != OpDecorate) continue; }
        if (op == OpIAdd) { if (SRC(x[3]) || SRC(x[4]) || M(x[3]) || M(x[4])) mark[x[2]] = 1; }
        else if (op == OpShiftRightLogical || op == OpBitwiseAnd || op == OpBitcast) { if (M(x[3])) mark[x[2]] = 1; }
        else if (op == OpStore) { if (M(x[2])) { if (x[1] >= bound || !var[x[1]] || stores[x[1]] != 1) goto done; mark[x[1]] = 1; } }
        else if (op == OpAccessChain) { if (n == 7 && x[3] == c3 && M(x[5]) && M(x[6])) { mark[x[2]] = 2; ptrt = x[1]; zero = x[4]; type[x[2]] = (uint32_t)i; } }
        else if (op == OpLoad) { if (M(x[3])) { if (mark[x[3]] == 2) { if (ns == 4 || x[1] != floatt || n != 4) goto done; site[ns++] = (uint32_t)i; } else mark[x[2]] = 1; } } }
    if (ns != 4) goto done;
    {
        uint32_t id = bound, nbool = boolt ? 0 : id++, fnt = id++, k2 = id++, k8 = id++, k20 = id++, k3 = id++, k0 = id++, f5 = id++, f02 = id++, f0 = id++, f1 = id++, fn = id++;
        out = malloc((words + 256) * 4); if (!out) goto done;
        size_t w = 0;
#define W(...) do { const uint32_t v_[] = { __VA_ARGS__ }; memcpy(out + w, v_, sizeof v_); out[w] |= (uint32_t)(sizeof v_ / 4) << 16; w += sizeof v_ / 4; } while (0)
        memcpy(out, code, first_fn * 4); w = first_fn;
        if (nbool) { W(OpTypeBool, nbool); boolt = nbool; }
        W(OpTypeFunction, fnt, floatt, intt, intt);
        W(OpConstant, intt, k0, 0); W(OpConstant, intt, k2, 2); W(OpConstant, intt, k3, 3); W(OpConstant, intt, k8, 8); W(OpConstant, intt, k20, 20);
        W(OpConstant, floatt, f0, 0); W(OpConstant, floatt, f1, 0x3f800000); W(OpConstant, floatt, f5, 0x40a00000); W(OpConstant, floatt, f02, 0x3e4ccccd);
        size_t at = first_fn;
        for (int s = 0; s < 4; s++) { size_t q = site[s]; const uint32_t *ld = code + q, *ac = code + type[ld[3]];
            memcpy(out + w, code + at, (q - at) * 4); w += q - at; at = q + 4;
            W(OpFunctionCall, floatt, ld[2], fn, ac[5], ac[6]); }
        memcpy(out + w, code + at, (words - at) * 4); w += words - at;
        // float rim(int row, int comp) { float s = c3[row][comp], l = c3[row - 8][comp]; if (comp == 3) l = 0; t = clamp((c3[row + 8].x - 5) * 0.2, 0, 1); if (row - 20 >= 2) t = 0; return s * (1 - t) + l * t; }
        uint32_t row = id++, comp = id++, lab = id++, r8 = id++, p1 = id++, p2 = id++, p3 = id++, s = id++, l = id++, l2 = id++, pw = id++, e3 = id++, mi = id++, rp = id++, a = id++, b = id++,
                 c = id++, lt = id++, t = id++, u = id++, g = id++, h = id++, r = id++;
        W(OpFunction, floatt, fn, 0, fnt); W(OpFunctionParameter, intt, row); W(OpFunctionParameter, intt, comp); W(OpLabel, lab);
        W(OpAccessChain, ptrt, p1, c3, zero, row, comp); W(OpLoad, floatt, s, p1);
        W(OpISub, intt, r8, row, k8); W(OpAccessChain, ptrt, p2, c3, zero, r8, comp); W(OpLoad, floatt, l, p2);
        W(OpIEqual, boolt, e3, comp, k3); W(OpSelect, floatt, l2, e3, f0, l);
        W(OpIAdd, intt, rp, row, k8); W(OpAccessChain, ptrt, p3, c3, zero, rp, k0); W(OpLoad, floatt, pw, p3);
        W(OpFSub, floatt, a, pw, f5); W(OpFMul, floatt, b, a, f02); W(OpExtInst, floatt, c, glsl, 43, b, f0, f1);   // (FClamp)
        W(OpISub, intt, mi, row, k20); W(OpSLessThan, boolt, lt, mi, k2); W(OpSelect, floatt, t, lt, c, f0);
        W(OpFSub, floatt, u, f1, t); W(OpFMul, floatt, g, s, u); W(OpFMul, floatt, h, l2, t); W(OpFAdd, floatt, r, g, h);
        W(OpReturnValue, r); W(OpFunctionEnd);
#undef W
        out[3] = id; *out_words = w;
    }
#undef EACH
#undef M
#undef SRC
done:
    free(mark); free(var); free(stores); free(cval); free(type);
    return out;
}
#endif
