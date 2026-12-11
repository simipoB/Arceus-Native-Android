// NVN's alpha test (nvnColorStateSetAlphaTest + nvnCommandBufferSetAlphaRef) written into a fragment shader: the Switch's GPU drops a fragment whose alpha
// (colour output 0) fails the compare against the reference, in fixed function; Vulkan has no such state, and the translated shaders do not carry it (it is state,
// not shader code). Scarlet / Violet's materials set it (main+0x7a5cd4: a function and a reference per material entry), and before this every such fragment was drawn.
// The module's entry function gets a new id and a new function takes the old one: it calls the shader's own main, reads output 0, and kills the fragment unless
// alpha <func> reference holds. The reference is a specialization constant (NR_ALPHA_SPEC), so one module serves every reference of a function.
// func: NVN's (1 never, 2 less, 3 equal, 4 less or equal, 5 greater, 6 not equal, 7 greater or equal). NULL when the shader has no float vec4 output at location 0
// (the test then has nothing to read: left out, as an integer target's).
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
enum { NR_ALPHA_SPEC = 0x4152 };
static uint32_t *spv_alpha_test(const uint32_t *code, size_t words, int func, size_t *out_words) {
    enum { OpEntryPoint = 15, OpTypeVoid = 19, OpTypeBool = 20, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpSpecConstant = 50, OpFunction = 54, OpFunctionEnd = 56,
           OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpDecorate = 71, OpCompositeExtract = 81, OpSelectionMerge = 247, OpLabel = 248, OpBranchConditional = 250,
           OpKill = 252, OpReturn = 253, DecSpecId = 1, DecLocation = 30, DecIndex = 32, ScOutput = 3 };
    if (words < 5 || code[0] != 0x07230203u || func < 1 || func > 7) return NULL;
    uint32_t bound = code[3]; if (bound < 2 || bound > (1u << 24)) return NULL;
    uint8_t *loc0 = calloc(bound, 1), *idx = calloc(bound, 1); uint32_t *ptr_to = calloc(bound, 4), *vec_of = calloc(bound, 4); uint8_t *isf32 = calloc(bound, 1);
    uint32_t *out = NULL, entry = 0, boolt = 0, voidt = 0, fnt = 0, var = 0, vect = 0, floatt = 0; size_t first_dec = 0, first_fn = 0, entry_fn = 0;
    if (!loc0 || !idx || !ptr_to || !vec_of || !isf32) goto done;
    for (size_t i = 5; i < words; ) { uint32_t n = code[i] >> 16, op = code[i] & 0xffff; const uint32_t *x = code + i; if (!n || i + n > words) goto done;
        if (op == OpEntryPoint && n >= 3 && x[1] == 4 && !entry) entry = x[2];
        else if (op == OpDecorate && n >= 3) { if (!first_dec) first_dec = i;
            if (x[1] < bound && x[2] == DecLocation && n >= 4 && x[3] == 0) loc0[x[1]] = 1;
            if (x[1] < bound && x[2] == DecIndex && n >= 4 && x[3] != 0) idx[x[1]] = 1; }
        else if (op == OpTypeBool && n >= 2) boolt = x[1];
        else if (op == OpTypeVoid && n >= 2) voidt = x[1];
        else if (op == OpTypeFloat && n >= 3 && x[1] < bound && x[2] == 32) isf32[x[1]] = 1;
        else if (op == OpTypeVector && n >= 4 && x[1] < bound && x[2] < bound && isf32[x[2]] && x[3] == 4) vec_of[x[1]] = x[2];
        else if (op == OpTypePointer && n >= 4 && x[1] < bound && x[2] == ScOutput) ptr_to[x[1]] = x[3];
        else if (op == OpVariable && n >= 4 && !first_fn && x[3] == ScOutput && x[2] < bound && x[1] < bound && loc0[x[2]] && !idx[x[2]] && ptr_to[x[1]] && ptr_to[x[1]] < bound && vec_of[ptr_to[x[1]]]) {
            var = x[2]; vect = ptr_to[x[1]]; floatt = vec_of[vect]; }
        else if (op == OpFunction && n >= 5) { if (!first_fn) first_fn = i; if (entry && x[2] == entry) { entry_fn = i; fnt = x[4]; if (x[1] != voidt) goto done; } }
        i += n; }
    if (!entry || !entry_fn || !first_dec || !var || !voidt || !fnt) goto done;
    {
        uint32_t id = bound, nbool = boolt ? 0 : id++, ref = id++, inner = id++, l0 = id++, call = id++, ld = id++, al = id++, cmp = id++, lk = id++, lm = id++;
        static const uint16_t CMP[8] = { 0, 0, 184 /* FOrdLessThan */, 180 /* FOrdEqual */, 188 /* FOrdLessThanEqual */, 186 /* FOrdGreaterThan */, 183 /* FUnordNotEqual */, 190 /* FOrdGreaterThanEqual */ };
        out = malloc((words + 64) * 4); if (!out) goto done;
        size_t w = 0;
        memcpy(out, code, first_dec * 4); w = first_dec;
        out[w++] = 4u << 16 | OpDecorate; out[w++] = ref; out[w++] = DecSpecId; out[w++] = NR_ALPHA_SPEC;
        memcpy(out + w, code + first_dec, (first_fn - first_dec) * 4); w += first_fn - first_dec;
        if (nbool) { out[w++] = 2u << 16 | OpTypeBool; out[w++] = nbool; boolt = nbool; }
        out[w++] = 4u << 16 | OpSpecConstant; out[w++] = floatt; out[w++] = ref; out[w++] = 0;
        size_t fn_at = w + (entry_fn - first_fn);
        memcpy(out + w, code + first_fn, (words - first_fn) * 4); w += words - first_fn;
        out[fn_at + 2] = inner;   // (the shader's own main under a new id; the entry point's id goes to the function below)
        out[w++] = 5u << 16 | OpFunction; out[w++] = voidt; out[w++] = entry; out[w++] = 0; out[w++] = fnt;
        out[w++] = 2u << 16 | OpLabel; out[w++] = l0;
        out[w++] = 4u << 16 | OpFunctionCall; out[w++] = voidt; out[w++] = call; out[w++] = inner;
        if (func == 1) { out[w++] = 1u << 16 | OpKill; }
        else {
            out[w++] = 4u << 16 | OpLoad; out[w++] = vect; out[w++] = ld; out[w++] = var;
            out[w++] = 5u << 16 | OpCompositeExtract; out[w++] = floatt; out[w++] = al; out[w++] = ld; out[w++] = 3;
            out[w++] = 5u << 16 | CMP[func]; out[w++] = boolt; out[w++] = cmp; out[w++] = al; out[w++] = ref;
            out[w++] = 3u << 16 | OpSelectionMerge; out[w++] = lm; out[w++] = 0;
            out[w++] = 4u << 16 | OpBranchConditional; out[w++] = cmp; out[w++] = lm; out[w++] = lk;
            out[w++] = 2u << 16 | OpLabel; out[w++] = lk; out[w++] = 1u << 16 | OpKill;
            out[w++] = 2u << 16 | OpLabel; out[w++] = lm; out[w++] = 1u << 16 | OpReturn; }
        out[w++] = 1u << 16 | OpFunctionEnd;
        out[3] = id; *out_words = w;
    }
done:
    free(loc0); free(idx); free(ptr_to); free(vec_of); free(isf32);
    return out;
}
