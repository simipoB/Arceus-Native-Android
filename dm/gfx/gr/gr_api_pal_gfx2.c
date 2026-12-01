// The game renderer for Scarlet / Violet 4.0.0, part three: nn::gfx 13.3.13's object functions (buffers, memory pools, textures, views, samplers, the state
//   objects, the vertex state, device queries) and Game Freak's device / window / sync set-up and tear-down. They make no command-buffer calls; their NVN calls are
//   object functions, each through NVNCALL (DM_GR=2: the host's NVN directly; else the game's own pointer, as the game called it). Read from the instructions
//   (capstone over main.bin, checked against Ghidra scarlet_main.elf where address = main + 0x100000); every address here is a MAIN offset, Violet's words are the same
//   (checked: every function here, whole). nn::gfx reaches NVN through pointer variables (GOT main+0x46d2xxx -> main+0x46ff600..0x4700698), Game Freak's code through
//   its GOT (main+0x46e0bd0..) into the SDK's direct table (main+0x475ca10..): both are named by the variable / slot.
#include "gr.h"
#include <string.h>

#define U8(p, o) (*(uint8_t *)((uint8_t *)(p) + (o)))
#define U16(p, o) (*(uint16_t *)((uint8_t *)(p) + (o)))
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define I32(p, o) (*(int32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(uint8_t **)((uint8_t *)(p) + (o)))
#define F32(p, o) (*(float *)((uint8_t *)(p) + (o)))
#define RO(off) ((const uint8_t *)(g_gr_main + (off)))   // a table in main's rodata

// nn::gfx's pointer variables
enum {
    PH_POOL_LABEL = 0x46ff920, PH_BUF_LABEL = 0x46ffa28, PH_SMP_LABEL = 0x46ffe18,
    PH_DEV_GET_INT = 0x46ff638,
    PH_BB_DEFAULTS = 0x46ff9f0, PH_BB_DEVICE = 0x46ff9e8, PH_BB_STORAGE = 0x46ff9f8, PH_BUF_INIT = 0x46ffa20, PH_POOL_FLAGS = 0x46ff960,
    PH_BUF_FINI = 0x46ffa30, PH_BUF_MAP = 0x46ffa38, PH_BUF_FLUSH = 0x46ffa48, PH_BUF_INVAL = 0x46ffa50, PH_BUF_ADDR = 0x46ffa40,
    PH_POOL_MAP = 0x46ff930, PH_PB_DEFAULTS = 0x46ff8e0, PH_PB_FLAGS = 0x46ff8f0, PH_PB_STORAGE = 0x46ff8e8, PH_PB_DEVICE = 0x46ff8d8, PH_POOL_INIT = 0x46ff918,
    PH_POOL_FINI = 0x46ff928, PH_POOL_BUF_ADDR = 0x46ff948,
    PH_TB_DEFAULTS = 0x46ffa80, PH_TB_WIDTH = 0x46ffa98, PH_TB_HEIGHT = 0x46ffaa0, PH_TB_DEPTH = 0x46ffaa8, PH_TB_LEVELS = 0x46ffac8, PH_TB_SAMPLES = 0x46ffad8,
    PH_TB_TARGET = 0x46ffa90, PH_TB_FORMAT = 0x46ffad0, PH_TB_STRIDE = 0x46ffb20, PH_TB_FLAGS = 0x46ffa88, PH_TB_PACKAGED = 0x46ffb18, PH_TB_DEVICE = 0x46ffa78,
    PH_TB_ALIGN = 0x46ffaf8, PH_TB_SIZE = 0x46ffaf0, PH_TB_STORAGE = 0x46ffb08, PH_TEX_INIT = 0x46ffc48, PH_TEX_FINI = 0x46ffc58,
    PH_TEX_WRITE = 0x46ffce0, PH_TEX_FLUSH = 0x46ffd00,
    PH_SB_DEFAULTS = 0x46ffd48, PH_SB_MINMAG = 0x46ffd50, PH_SB_WRAP = 0x46ffd58, PH_SB_LOD_CLAMP = 0x46ffd60, PH_SB_LOD_BIAS = 0x46ffd68, PH_SB_COMPARE = 0x46ffd70,
    PH_SB_BORDER = 0x46ffd78, PH_SB_ANISO = 0x46ffd90, PH_SB_REDUCTION = 0x46ffd98, PH_SB_DEVICE = 0x46ffd40, PH_SMP_INIT = 0x46ffe08, PH_SMP_FINI = 0x46ffe10,
    PH_VS_DEFAULTS = 0x47000d8, PH_VS_STRIDE = 0x47000e0, PH_VS_DIVISOR = 0x47000e8, PH_VA_DEFAULTS = 0x47000b0, PH_VA_FORMAT = 0x47000b8, PH_VA_STREAM = 0x47000c0,
    PH_VIEW_DEFAULTS = 0x46ffbd8, PH_VIEW_LEVELS = 0x46ffbe0, PH_VIEW_LAYERS = 0x46ffbe8, PH_VIEW_FORMAT = 0x46ffbf0, PH_VIEW_TARGET = 0x46ffc08,
    PH_VIEW_SWIZZLE = 0x46ffbf8, PH_VIEW_DSMODE = 0x46ffc00,
    PH_POLY_DEFAULTS = 0x4700000, PH_POLY_CULL = 0x4700008, PH_POLY_FRONT = 0x4700010, PH_POLY_MODE = 0x4700018, PH_POLY_OFFSET_EN = 0x4700020,
    PH_MS_DEFAULTS = 0x46fff48, PH_MS_ENABLE = 0x46fff50, PH_MS_SAMPLES = 0x46fff58, PH_MS_A2C = 0x46fff60,
    PH_COLOR_DEFAULTS = 0x46ffef8, PH_COLOR_BLEND_EN = 0x46fff00, PH_COLOR_LOGIC = 0x46fff08, PH_CM_DEFAULTS = 0x46fff30, PH_CM_MASK = 0x46fff38,
    PH_BLEND_DEFAULTS = 0x46ffe80, PH_BLEND_TARGET = 0x46ffe88, PH_BLEND_FUNC = 0x46ffe90, PH_BLEND_EQ = 0x46ffe98,
    PH_DS_DEFAULTS = 0x4700048, PH_DS_DTEST = 0x4700050, PH_DS_DWRITE = 0x4700058, PH_DS_STEST = 0x4700068, PH_DS_DFUNC = 0x4700060, PH_DS_SFUNC = 0x4700070,
    PH_DS_SOP = 0x4700078,
    PH_TPOOL_SIZE = 0x46ff9a0, PH_SPOOL_SIZE = 0x46ff9e0, PH_PROG_FINI = 0x46ff8a8,
};
// Game Freak's direct slots
enum {
    PHS_DEV_ORIGIN = 0x475ca88, PHS_DEV_DEPTH_MODE = 0x475ca90, PHS_DEV_FAST_CLEAR = 0x475ca98, PHS_DEV_FINI = 0x475ca30,
    PHS_WIN_ACQUIRE = 0x475cc68, PHS_WIN_INTERVAL = 0x475cc80, PHS_WB_DEFAULTS = 0x475cbf8, PHS_WB_DEVICE = 0x475cbf0, PHS_WB_NATIVE = 0x475cc00,
    PHS_WB_TEXTURES = 0x475cc08, PHS_WIN_INIT = 0x475cc50, PHS_WIN_FINI = 0x475cc58,
    PHS_SYNC_INIT = 0x475d9b0, PHS_SYNC_FINI = 0x475d9b8, PHS_EVENT_FINI = 0x475da20,
};
typedef void (*vp_t)(void *); typedef void (*vpi_t)(void *, int32_t);
#define N0(slot, name) NVNCALL(slot, name, vp_t)
#define NI(slot, name) NVNCALL(slot, name, vpi_t)
__attribute__((noreturn)) static void palh_abort_bad(void) { GR_FN(0x343db20, void (*)(const void *, const void *, int32_t))(RO(0x3b886bc), RO(0x3b886bc), 0); __builtin_unreachable(); }

// ======================================================================= nn::gfx 13.3.13 =======================================================================
// main+0x7eff70 / +0x7eff90 / +0x7effb0 SetDebugLabel: MemoryPoolImpl (its NVNmemoryPool at *(o+0)), BufferImpl / SamplerImpl (at *(o+8))
void palh_pool_label(uint8_t *o, const char *s) { NVNCALL(PH_POOL_LABEL, nvnMemoryPoolSetDebugLabel, void (*)(void *, const char *))(PTR(o, 0), s); }
void palh_buffer_label(uint8_t *o, const char *s) { NVNCALL(PH_BUF_LABEL, nvnBufferSetDebugLabel, void (*)(void *, const char *))(PTR(o, 8), s); }
void palh_sampler_label(uint8_t *o, const char *s) { NVNCALL(PH_SMP_LABEL, nvnSamplerSetDebugLabel, void (*)(void *, const char *))(PTR(o, 8), s); }

static int32_t palh_get_int(void *dev, int32_t pname) { int32_t v = 0; NVNCALL(PH_DEV_GET_INT, nvnDeviceGetInteger, void (*)(void *, int32_t, int32_t *))(dev, pname, &v); return v; }
// main+0x7f06f0 (main+0x7f06e0 jumps here with info+4): a buffer's required alignment for GPU access bits f on the device object (*dev the NVNdevice): 8, raised to
//   UNIFORM_BUFFER_ALIGNMENT (4) for bit 4, to queries 0xd and 0x35 for bit 9, to 0xa for bit 11; at least 0x20 with bit 6, at least 0x200 with any of 0x1a0
uint64_t palh_buffer_alignment(void *const *dev, uint32_t f) {
    int32_t a = 8;
    if (f & 0x10) { int32_t v = palh_get_int(dev[0], 4); if (v > 8) a = v; }
    if (f & 0x200) { int32_t v = palh_get_int(dev[0], 0xd); if (a < v) a = v; v = palh_get_int(dev[0], 0x35); if (a < v) a = v; }
    if (f & 0x800) { int32_t v = palh_get_int(dev[0], 0xa); if (a < v) a = v; }
    int32_t b = (a <= 0x20 && (f & 0x40)) ? 0x20 : a;
    return (b <= 0x200 && (f & 0x1a0)) ? 0x200 : (uint64_t)(int64_t)b;
}
// main+0x7f0810 BufferImpl::Initialize(device object, info {+0 size}, MemoryPoolImpl (*pool the NVNmemoryPool), offset): the builder on the stack, the NVNbuffer at
//   o+0x10 (o+8 points at it); o+1 bit 1 = the pool's flags bit 2 (CPU cached), o+0 = 1
void palh_buffer_init(uint8_t *o, void *const *dev, const uint32_t *info, void *const *pool, uint64_t offset) {
    uint64_t bb[8] __attribute__((aligned(16))); memset(bb, 0, sizeof bb);
    N0(PH_BB_DEFAULTS, nvnBufferBuilderSetDefaults)(bb);
    NVNCALL(PH_BB_DEVICE, nvnBufferBuilderSetDevice, void (*)(void *, void *))(bb, dev[0]);
    NVNCALL(PH_BB_STORAGE, nvnBufferBuilderSetStorage, void (*)(void *, void *, uint64_t, uint64_t))(bb, pool[0], offset, info[0]);
    PTR(o, 8) = o + 0x10;
    NVNCALL(PH_BUF_INIT, nvnBufferInitialize, uint32_t (*)(void *, const void *))(o + 0x10, bb);
    uint32_t fl = NVNCALL(PH_POOL_FLAGS, nvnMemoryPoolGetFlags, uint32_t (*)(const void *))(pool[0]);
    U8(o, 1) = (uint8_t)((U8(o, 1) & 0xfc) | ((fl >> 1) & 2));
    U8(o, 0) = 1;
}
// main+0x7f08f0 BufferImpl::Finalize
void palh_buffer_fini(uint8_t *o) { N0(PH_BUF_FINI, nvnBufferFinalize)(PTR(o, 8)); PTR(o, 8) = NULL; U8(o, 0) = 0; }
// main+0x7f0928 Map
void *palh_buffer_map(uint8_t *o) { return NVNCALL(PH_BUF_MAP, nvnBufferMap, void *(*)(void *))(PTR(o, 8)); }
// main+0x7f0940 / +0x7f0960 FlushMappedRange / InvalidateMappedRange(offset, size): only when o+1 bit 1 (leaf functions, no prologue)
void palh_buffer_flush(uint8_t *o, uint64_t off, uint64_t size) {
    if (U8(o, 1) & 2) NVNCALL(PH_BUF_FLUSH, nvnBufferFlushMappedRange, void (*)(void *, uint64_t, uint64_t))(PTR(o, 8), off, size);
}
void palh_buffer_invalidate(uint8_t *o, uint64_t off, uint64_t size) {
    if (U8(o, 1) & 2) NVNCALL(PH_BUF_INVAL, nvnBufferInvalidateMappedRange, void (*)(void *, uint64_t, uint64_t))(PTR(o, 8), off, size);
}
// main+0x7f0980 GetGpuAddress(GpuAddress *out {address, 0})
void palh_buffer_address(uint8_t *o, uint64_t *out) {
    uint64_t a = NVNCALL(PH_BUF_ADDR, nvnBufferGetAddress, uint64_t (*)(void *))(PTR(o, 8));
    out[0] = a; out[1] = 0;
}
// main+0x7f1228 MemoryPoolImpl::Map
void *palh_pool_map(uint8_t *o) { return NVNCALL(PH_POOL_MAP, nvnMemoryPoolMap, void *(*)(void *))(PTR(o, 0)); }
// main+0x7f1400: the device's feature bits from DeviceGetInteger (each query: set when non-zero): bit 0 0x28, 1 0x29, 2 0x2a, 3 0x32, 4 0x3b, 5 0x42, 6 0x43, 7 0x44,
//   8 0x45, 9 0x47, 10 0x48, 11 0x49, 12 0x4a, 13 0x4b, 14 0x4c, 15 0x57, 16 0x5a
uint32_t palh_device_caps(void *dev) {
    static const int32_t q[17] = { 0x28, 0x29, 0x2a, 0x32, 0x3b, 0x42, 0x43, 0x44, 0x45, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x57, 0x5a };
    uint32_t r = 0;
    for (int i = 0; i < 17; i++) if (palh_get_int(dev, q[i]) != 0) r |= 1u << i;
    return r;
}
// main+0x7f16b4: a memory pool builder from MemoryPoolInfo {+0 flags, +4 size, +8 memory}
void palh_pool_builder(void *b, const uint8_t *info) {
    N0(PH_PB_DEFAULTS, nvnMemoryPoolBuilderSetDefaults)(b);
    NI(PH_PB_FLAGS, nvnMemoryPoolBuilderSetFlags)(b, I32(info, 0));
    NVNCALL(PH_PB_STORAGE, nvnMemoryPoolBuilderSetStorage, void (*)(void *, void *, uint64_t))(b, PTR(info, 8), U32(info, 4));
}
// main+0x7f1714: a texture builder from TextureInfo (+0 flags byte: bit 0 packaged layout, bit 2 -> flag 0x20; +1 dimension; +2 tile mode (u16; 1 linear); +6 levels;
//   +8 samples; +0xc the format; +0x10 GPU access bits; +0x14 / +0x18 / +0x1c width / height / depth; +0x20 array length; +0x24 the packaged layout). The image
//   dimension main+0x7f0670(dimension, arrays > 1, samples > 1) picks the NVN target (main+0x3c2e714) and whether the array length is the height (4) or depth (5 / 7);
//   the format by lower_bound over main+0x44194a0 (0x62 {format, NVN format}; 0 when absent); linear textures get a stride: main+0x7f05b0(width, format >> 8) rounded
//   to 0x20 (0x80 with bits 0x180) and flag 0x10 (0x40)
void palh_tex_builder(void *b, const uint8_t *info) {
    int32_t arr = I32(info, 0x20);
    int32_t dim = GR_FN(0x7f0670, int32_t (*)(uint32_t, uint32_t, uint32_t))(info[1], arr > 1, U16(info, 8) > 1);
    uint32_t target = ((const uint32_t *)RO(0x3c2e714))[(uint32_t)dim];
    N0(PH_TB_DEFAULTS, nvnTextureBuilderSetDefaults)(b);
    NI(PH_TB_WIDTH, nvnTextureBuilderSetWidth)(b, I32(info, 0x14));
    NI(PH_TB_HEIGHT, nvnTextureBuilderSetHeight)(b, dim == 4 ? arr : I32(info, 0x18));
    NI(PH_TB_DEPTH, nvnTextureBuilderSetDepth)(b, ((uint32_t)dim & ~2u) == 5 ? arr : I32(info, 0x1c));
    NI(PH_TB_LEVELS, nvnTextureBuilderSetLevels)(b, U16(info, 6));
    if (U16(info, 8) >= 2) NI(PH_TB_SAMPLES, nvnTextureBuilderSetSamples)(b, U16(info, 8));
    NI(PH_TB_TARGET, nvnTextureBuilderSetTarget)(b, (int32_t)target);
    int32_t key = I32(info, 0xc); const int32_t *first = (const int32_t *)RO(0x44194a0), *end = first + 2 * 0x62; uint64_t len = 0x62;
    while (len) { uint64_t half = len >> 1; const int32_t *mid = first + 2 * half; if (mid[0] < key) { first = mid + 2; len = len - half - 1; } else len = half; }
    NI(PH_TB_FORMAT, nvnTextureBuilderSetFormat)(b, (first == end || first[0] > key) ? 0 : first[1]);
    uint32_t acc = U32(info, 0x10), big = acc & 0x180; uint16_t tile = U16(info, 2);
    uint32_t fl = (tile == 1 || big == 0) ? 4 : 0xc;
    fl = (fl & ~1u) | ((acc >> 10) & 1); fl = (fl & ~0x20u) | (((uint32_t)info[0] >> 2 & 1) << 5);
    if (tile == 1) {
        uint64_t al = big == 0 ? 0x20 : 0x80; fl |= big == 0 ? 0x10 : 0x40;
        uint64_t row = GR_FN(0x7f05b0, uint64_t (*)(int32_t, int32_t))(I32(info, 0x14), I32(info, 0xc) >> 8);
        NVNCALL(PH_TB_STRIDE, nvnTextureBuilderSetStride, void (*)(void *, uint64_t))(b, (al + row - 1) & (0 - al));
    }
    NI(PH_TB_FLAGS, nvnTextureBuilderSetFlags)(b, (int32_t)fl);
    if (info[0] & 1) NVNCALL(PH_TB_PACKAGED, nvnTextureBuilderSetPackagedTextureLayout, void (*)(void *, const void *))(b, info + 0x24);
}
// main+0x7f1978: a sampler builder from SamplerInfo (+0..+2 wrap modes, +3 compare function, +4 border colour, +5 max anisotropy, +6 u16 filter bits: 0..1 mip, 2..3
//   mag, 4..5 min, 6 anisotropic, 7 compare, 8..9 reduction; +8 / +0xc LOD clamp, +0x10 LOD bias). Tables main+0x3c2e804 (wrap), +0x3bbf5a0 (compare), +0x3c2e83c
//   (border colours, 16 bytes), +0x3c2e830 (reduction); an unknown filter: the game's abort
void palh_sampler_builder(void *b, const uint8_t *info) {
    N0(PH_SB_DEFAULTS, nvnSamplerBuilderSetDefaults)(b);
    uint16_t f = U16(info, 6); uint32_t mn = (f >> 4) & 3, mip = f & 3, minf, other, mag;
    if (mn == 2) { other = mip == 2 ? 5 : 1; minf = 3; }
    else if (mn == 1) { other = (uint32_t)(mip == 2) << 2; minf = 2; }
    else palh_abort_bad();
    uint32_t m1 = mip == 1 ? minf : other;
    uint32_t mg = (f >> 2) & 3;
    if (mg == 1) mag = 0; else if (mg == 2) mag = 1; else palh_abort_bad();
    NVNCALL(PH_SB_MINMAG, nvnSamplerBuilderSetMinMagFilter, void (*)(void *, uint32_t, uint32_t))(b, m1, mag);
    const uint32_t *wrap = (const uint32_t *)RO(0x3c2e804);
    NVNCALL(PH_SB_WRAP, nvnSamplerBuilderSetWrapMode, void (*)(void *, uint32_t, uint32_t, uint32_t))(b, wrap[info[0]], wrap[info[1]], wrap[info[2]]);
    NVNCALL(PH_SB_LOD_CLAMP, nvnSamplerBuilderSetLodClamp, void (*)(void *, float, float))(b, F32(info, 8), F32(info, 0xc));
    NVNCALL(PH_SB_LOD_BIAS, nvnSamplerBuilderSetLodBias, void (*)(void *, float))(b, F32(info, 0x10));
    NVNCALL(PH_SB_COMPARE, nvnSamplerBuilderSetCompare, void (*)(void *, uint32_t, uint32_t))(b, (U16(info, 6) >> 7) & 1, ((const uint32_t *)RO(0x3bbf5a0))[info[3]]);
    NVNCALL(PH_SB_BORDER, nvnSamplerBuilderSetBorderColor, void (*)(void *, const float *))(b, (const float *)(RO(0x3c2e83c) + 16 * (uint64_t)info[4]));
    if (U16(info, 6) & 0x40) NVNCALL(PH_SB_ANISO, nvnSamplerBuilderSetMaxAnisotropy, void (*)(void *, float))(b, (float)info[5]);
    NI(PH_SB_REDUCTION, nvnSamplerBuilderSetReductionFilter)(b, (int32_t)((const uint32_t *)RO(0x3c2e830))[(U16(info, 6) >> 8) & 3]);
}
// main+0x7f1bd8 SamplerImpl::Initialize(device object (+0x300c bit 0: keep the reduction filter), info): the builder (device, then main+0x7f1978), reduction filter 0
//   unless that bit, the NVNsampler at o+0x10 (o+8 points at it); o+1 bit 0 cleared, o+0 = 1
void palh_sampler_init(uint8_t *o, uint8_t *dev, const uint8_t *info) {
    uint64_t sb[8] __attribute__((aligned(16))); memset(sb, 0, sizeof sb);
    NVNCALL(PH_SB_DEVICE, nvnSamplerBuilderSetDevice, void (*)(void *, void *))(sb, PTR(dev, 0));
    GR_FN(0x7f1978, void (*)(void *, const uint8_t *))(sb, info);
    if (!(U8(dev, 0x300c) & 1)) NI(PH_SB_REDUCTION, nvnSamplerBuilderSetReductionFilter)(sb, 0);
    PTR(o, 8) = o + 0x10;
    NVNCALL(PH_SMP_INIT, nvnSamplerInitialize, uint32_t (*)(void *, const void *))(o + 0x10, sb);
    U8(o, 1) &= 0xfe; U8(o, 0) = 1;
}
// main+0x7f1c84 SamplerImpl::Finalize
void palh_sampler_fini(uint8_t *o) { N0(PH_SMP_FINI, nvnSamplerFinalize)(PTR(o, 8)); PTR(o, 8) = NULL; U8(o, 0) = 0; }
// main+0x7f21fc VertexStateImpl::Initialize(device, info {+0 u16 attribute count, +2 u16 stream count, +8 attributes (0x28 bytes: +2 s16 location, +4 u16 stream,
//   +8 offset, +0xc format, +0x10 name), +0x10 streams (16 bytes: stride, divisor)}, shader or NULL): o+4 the stream count, o+0x10 the streams (8 bytes each), o+0x18
//   the attributes after them (4 bytes each); each attribute at its location (the shader's main+0x7f1cbc(shader, 0, 0, name) when there is a shader and a name;
//   negative: skipped), the used locations in a 256-bit set (main+0x343e5b0 resets it), o+8 the highest + 1, the unused ones below it set to defaults; o+0 = 1
void palh_vertex_state_init(uint8_t *o, void *dev, const uint8_t *info, void *shader) {
    (void)dev;
    U32(o, 4) = U16(info, 2);
    U64(o, 0x18) = U64(o, 0x10) + 8 * (uint64_t)U16(info, 2);
    for (uint64_t i = 0; U16(info, 2) && i < U16(info, 2); i++) {
        void *s = PTR(o, 0x10) + 8 * i; const uint8_t *e = PTR(info, 0x10) + 16 * i;
        N0(PH_VS_DEFAULTS, nvnVertexStreamStateSetDefaults)(s);
        NVNCALL(PH_VS_STRIDE, nvnVertexStreamStateSetStride, void (*)(void *, int64_t))(s, (int64_t)I32(e, 0));
        NI(PH_VS_DIVISOR, nvnVertexStreamStateSetDivisor)(s, I32(e, 4));
    }
    uint64_t words[4] = { 0, 0, 0, 0 };
    struct { uint64_t *w; uint32_t bits; uint32_t pad; } bs = { words, 0x100, 0 };
    GR_FN(0x343e5b0, void (*)(void *))(&bs);
    int32_t n = 0, hi = -1;
    if (U16(info, 0)) {
        for (uint64_t k = 0; k < U16(info, 0); k++) {
            const uint8_t *a = PTR(info, 8) + 0x28 * k; int32_t loc;
            if (shader && PTR(a, 0x10)) loc = GR_FN(0x7f1cbc, int32_t (*)(void *, int32_t, int32_t, const void *))(shader, 0, 0, PTR(a, 0x10));
            else loc = *(const int16_t *)(a + 2);
            if (loc < 0) continue;
            uint8_t *at = PTR(o, 0x18) + 4 * (uint64_t)(uint32_t)loc;
            N0(PH_VA_DEFAULTS, nvnVertexAttribStateSetDefaults)(at);
            int32_t fmt = GR_FN(0x7f129c, int32_t (*)(int32_t))(I32(a, 0xc));
            NVNCALL(PH_VA_FORMAT, nvnVertexAttribStateSetFormat, void (*)(void *, int32_t, int64_t))(at, fmt, (int64_t)U32(a, 8));
            NI(PH_VA_STREAM, nvnVertexAttribStateSetStreamIndex)(at, U16(a, 4));
            bs.w[(uint32_t)loc >> 6] |= 1ull << ((uint32_t)loc & 63);
            if (hi < loc) hi = loc;
            n++;
        }
        U32(o, 8) = (uint32_t)(hi + 1);
    } else U32(o, 8) = 0;
    if (hi >= n && hi >= 0)
        for (uint64_t i = 0; i != (uint64_t)(uint32_t)(hi + 1); i++)
            if (!((bs.w[i >> 6] >> (i & 63)) & 1)) N0(PH_VA_DEFAULTS, nvnVertexAttribStateSetDefaults)(PTR(o, 0x18) + 4 * i);
    U8(o, 0) = 1;
}
// main+0x7f26fc / +0x7f2758: a texture's storage alignment (and size) on the device object from TextureInfo: a builder (device, main+0x7f1714)
uint64_t palh_tex_alignment(void *const *dev, const uint8_t *info) {
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PH_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, dev[0]);
    GR_FN(0x7f1714, void (*)(void *, const uint8_t *))(tb, info);
    return NVNCALL(PH_TB_ALIGN, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(tb);
}
void palh_tex_size(uint64_t *size, uint64_t *align, void *const *dev, const uint8_t *info) {
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PH_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, dev[0]);
    GR_FN(0x7f1714, void (*)(void *, const uint8_t *))(tb, info);
    *size = NVNCALL(PH_TB_SIZE, nvnTextureBuilderGetStorageSize, uint64_t (*)(const void *))(tb);
    *align = NVNCALL(PH_TB_ALIGN, nvnTextureBuilderGetStorageAlignment, uint64_t (*)(const void *))(tb);
}
// main+0x7f27e0 / +0x7f28e0 colour / depth target view Initialize(device, info {+0 dimension, +2 u16 mip, +4 format (the first only), +8 / +0xc layers, +0x18 the
//   TextureImpl}): o+8 its NVNtexture, o+0x10 -> the NVNtextureView at o+0x18; levels (mip, 1), layers, format (main+0x7f1240), target (main+0x7f12f8); o+1 bit 0
//   cleared, o+0 = 1
static void palh_target_view(uint8_t *o, const uint8_t *info, int fmt) {
    PTR(o, 8) = PTR(PTR(info, 0x18), 8); PTR(o, 0x10) = o + 0x18;
    N0(PH_VIEW_DEFAULTS, nvnTextureViewSetDefaults)(o + 0x18);
    NVNCALL(PH_VIEW_LEVELS, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(PTR(o, 0x10), U16(info, 2), 1);
    NVNCALL(PH_VIEW_LAYERS, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(PTR(o, 0x10), I32(info, 8), I32(info, 0xc));
    if (fmt) { int32_t f = GR_FN(0x7f1240, int32_t (*)(int32_t))(I32(info, 4)); NI(PH_VIEW_FORMAT, nvnTextureViewSetFormat)(PTR(o, 0x10), f); }
    int32_t t = GR_FN(0x7f12f8, int32_t (*)(uint32_t))(info[0]);
    NI(PH_VIEW_TARGET, nvnTextureViewSetTarget)(PTR(o, 0x10), t);
    U8(o, 1) &= 0xfe; U8(o, 0) = 1;
}
void palh_color_view_init(uint8_t *o, void *dev, const uint8_t *info) { (void)dev; palh_target_view(o, info, 1); }
void palh_depth_view_init(uint8_t *o, void *dev, const uint8_t *info) { (void)dev; palh_target_view(o, info, 0); }
// main+0x7f29a4: nvnTextureViewSetFormat(view, format) (a third argument passed and unused)
void palh_view_set_format(void *view, int32_t fmt) { NI(PH_VIEW_FORMAT, nvnTextureViewSetFormat)(view, fmt); }
// main+0xcdef7c MemoryPoolImpl::Initialize(device object, info): o+0 -> the NVNmemoryPool at o+0x10, o+8 the memory (info+8); the builder (device, main+0x7f16b4);
//   o+0x111 bit 0 cleared, o+0x110 = 1
void palh_pool_init(uint8_t *o, void *const *dev, const uint8_t *info) {
    PTR(o, 0) = o + 0x10; PTR(o, 8) = PTR(info, 8);
    uint64_t pb[8] __attribute__((aligned(16))); memset(pb, 0, sizeof pb);
    NVNCALL(PH_PB_DEVICE, nvnMemoryPoolBuilderSetDevice, void (*)(void *, void *))(pb, dev[0]);
    GR_FN(0x7f16b4, void (*)(void *, const uint8_t *))(pb, info);
    NVNCALL(PH_POOL_INIT, nvnMemoryPoolInitialize, uint32_t (*)(void *, const void *))(PTR(o, 0), pb);
    U8(o, 0x111) &= 0xfe; U8(o, 0x110) = 1;
}
// main+0xcdf110 TextureImpl::Initialize(device object, info, MemoryPoolImpl, offset, size): the builder (device, main+0x7f1714, storage), main+0x7f29a0 (a bare
//   return) when info+0x10 bit 5, the NVNtexture at o+0x10 (o+8 points at it); o+1 bit 0 cleared, o+0 = 1
void palh_tex_init(uint8_t *o, void *const *dev, const uint8_t *info, void *const *pool, uint64_t offset, uint64_t size) {
    uint64_t tb[16] __attribute__((aligned(16))); memset(tb, 0, sizeof tb);
    NVNCALL(PH_TB_DEVICE, nvnTextureBuilderSetDevice, void (*)(void *, void *))(tb, dev[0]);
    GR_FN(0x7f1714, void (*)(void *, const uint8_t *))(tb, info);
    NVNCALL(PH_TB_STORAGE, nvnTextureBuilderSetStorage, void (*)(void *, void *, uint64_t))(tb, pool[0], offset);
    if (info[0x10] & 0x20) GR_FN(0x7f29a0, void (*)(void *, void *const *, uint64_t, uint64_t))(tb, pool, offset, size);
    PTR(o, 8) = o + 0x10;
    NVNCALL(PH_TEX_INIT, nvnTextureInitialize, uint32_t (*)(void *, const void *))(o + 0x10, tb);
    U8(o, 1) &= 0xfe; U8(o, 0) = 1;
}
// main+0xcdf1e0 TextureViewImpl::Initialize(device, info {+0 dimension (2: no layers), +1 depth-stencil mode, +4 format, +8..+0xb swizzle (main+0x3c2e938), +0x10 /
//   +0x12 u16 levels, +0x20 / +0x24 layers, +0x30 the TextureImpl}): o+8 its NVNtexture, o+0x10 -> the NVNtextureView at o+0x18; format through main+0x7f29a4 (the
//   game's: hooked); o+1 bit 0 cleared, o+0 = 1
void palh_view_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev;
    PTR(o, 8) = PTR(PTR(info, 0x30), 8); PTR(o, 0x10) = o + 0x18;
    N0(PH_VIEW_DEFAULTS, nvnTextureViewSetDefaults)(o + 0x18);
    NVNCALL(PH_VIEW_LEVELS, nvnTextureViewSetLevels, void (*)(void *, int32_t, int32_t))(PTR(o, 0x10), U16(info, 0x10), U16(info, 0x12));
    if (info[0] != 2) NVNCALL(PH_VIEW_LAYERS, nvnTextureViewSetLayers, void (*)(void *, int32_t, int32_t))(PTR(o, 0x10), I32(info, 0x20), I32(info, 0x24));
    void *v = PTR(o, 0x10); int32_t f = GR_FN(0x7f1240, int32_t (*)(int32_t))(I32(info, 4));
    GR_FN(0x7f29a4, void (*)(void *, int32_t, void *))(v, f, PTR(o, 8));
    const uint32_t *sw = (const uint32_t *)RO(0x3c2e938);
    NVNCALL(PH_VIEW_SWIZZLE, nvnTextureViewSetSwizzle, void (*)(void *, uint32_t, uint32_t, uint32_t, uint32_t))(PTR(o, 0x10), sw[info[8]], sw[info[9]], sw[info[0xa]], sw[info[0xb]]);
    NI(PH_VIEW_DSMODE, nvnTextureViewSetDepthStencilMode)(PTR(o, 0x10), info[1] != 0);
    v = PTR(o, 0x10); int32_t t = GR_FN(0x7f12f8, int32_t (*)(uint32_t))(info[0]);
    NI(PH_VIEW_TARGET, nvnTextureViewSetTarget)(v, t);
    U8(o, 1) &= 0xfe; U8(o, 0) = 1;
}
// main+0xd5c07c MemoryPoolImpl::Finalize (o+8 and o+0x110 cleared), main+0xd5c0b4 TextureImpl::Finalize
void palh_pool_fini(uint8_t *o) { N0(PH_POOL_FINI, nvnMemoryPoolFinalize)(PTR(o, 0)); PTR(o, 8) = NULL; U8(o, 0x110) = 0; }
void palh_tex_fini(uint8_t *o) { N0(PH_TEX_FINI, nvnTextureFinalize)(PTR(o, 8)); PTR(o, 8) = NULL; U8(o, 0) = 0; }
// main+0x7d9900 (main+0x7d98d0 sets its globals and jumps here): a 32 x 32 x 32 RGBA8 3D texture (format 0xb01) of main+0x3c0fef8's bytes (3 per texel, each xor
//   0x80, alpha 0xff) in its own pool: the texture's size / alignment (main+0x7f2758) at o+0x248 / a local, the pool (flags 0x24; size rounded up to the pool alignment
//   main+0xeab550, memory main+0x7d42f0(size, main+0xeab558) at o+0x250) through main+0xcdef7c, o+0x240 = that memory + the alignment, the texels in a 0x20000-byte
//   allocation (the allocator's +0x10, alignment 0x80), the texture at o+0x168 (main+0xcdf110), its view at o+0x120 (main+0xcdf1e0), then WriteTexels /
//   FlushTexels of the whole box and the allocation freed (the allocator's +0x18)
void palh_noise_texture_init(uint8_t *o, void *dev, void *alloc) {
    uint8_t ti[0x40] __attribute__((aligned(16))); uint8_t mi[0x20] __attribute__((aligned(16))); uint8_t vi[0x40] __attribute__((aligned(16)));
    memset(ti, 0, sizeof ti);
    GR_FN(0x7f050c, void (*)(void *))(ti);
    U32(ti, 0x14) = 0x20; U32(ti, 0x18) = 0x20; U32(ti, 0x1c) = 0x20; ti[1] = 3; U32(ti, 0xc) = 0xb01; U32(ti, 0x10) = 0x20;
    memset(mi, 0, sizeof mi);
    GR_FN(0xeab560, void (*)(void *))(mi);
    U32(mi, 0) = 0x24;
    uint64_t align = 0;
    GR_FN(0x7f2758, void (*)(uint64_t *, uint64_t *, void *, const void *))((uint64_t *)(o + 0x248), &align, dev, ti);
    uint64_t sz = U64(o, 0x248) + align; U64(o, 0x258) = sz;
    uint64_t pa = GR_FN(0xeab550, uint64_t (*)(void *, const void *))(dev, mi);
    sz = (sz + pa - 1) & (0 - pa); U64(o, 0x258) = sz;
    uint64_t gran = GR_FN(0xeab558, uint64_t (*)(void *, const void *))(dev, mi);
    void *mem = GR_FN(0x7d42f0, void *(*)(uint64_t, uint64_t))(sz, gran);
    PTR(o, 0x250) = mem; PTR(mi, 8) = mem; U32(mi, 4) = (uint32_t)U64(o, 0x258);
    GR_FN(0xcdef7c, void (*)(uint8_t *, void *, const void *))(o, dev, mi);
    U64(o, 0x240) = U64(o, 0x250) + align;
    uint8_t *tx = ((uint8_t *(*)(void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[2])(alloc, 0x20000, 0x80);
    const uint8_t *src = RO(0x3c0fef8); int32_t idx = 0;
    for (int z = 0; z < 32; z++) for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        const uint8_t *p = src + (int64_t)idx; idx += 3;
        *(uint32_t *)(tx + 0x1000 * z + 0x80 * y + 4 * x) = 0xff000000u | ((uint32_t)(p[0] ^ 0x80) << 16) | ((uint32_t)(p[1] ^ 0x80) << 8) | (uint32_t)(p[2] ^ 0x80);
    }
    U16(ti, 6) = 1;
    GR_FN(0xcdf110, void (*)(uint8_t *, void *, const void *, uint8_t *, uint64_t, uint64_t))(o + 0x168, dev, ti, o, align, U64(o, 0x248));
    memset(vi, 0, sizeof vi);
    GR_FN(0xcdef50, void (*)(void *))(vi);
    vi[0] = 2; PTR(vi, 0x30) = o + 0x168; U32(vi, 4) = 0xb01;
    GR_FN(0xcdf1e0, void (*)(uint8_t *, void *, const void *))(o + 0x120, dev, vi);
    int32_t reg[6] = { 0, 0, 0, 0x20, 0x20, 0x20 };
    NVNCALL(PH_TEX_WRITE, nvnTextureWriteTexels, void (*)(void *, const void *, const int32_t *, const void *))(PTR(o, 0x170), NULL, reg, tx);
    NVNCALL(PH_TEX_FLUSH, nvnTextureFlushTexels, void (*)(void *, const void *, const int32_t *))(PTR(o, 0x170), NULL, reg);
    ((void (*)(void *, void *))(*(void *const *const *)alloc)[3])(alloc, tx);
}
// main+0xda1c84: a shader's scratch memory size: the largest (unsigned) of the six stages' {per-warp size, ?} at +0x28 / +0x2c (stages at o+8..+0x30); without the
//   first, the second times SHADER_SCRATCH_MEMORY_SCALE (query 0x18; 0 when both are 0); rounded up to the granularity (query 0x1a)
uint64_t palh_scratch_size(const uint8_t *o, void *const *dev) {
    uint32_t a = 0, b = 0;
    for (int i = 0; i < 6; i++) { const uint8_t *s = PTR(o, 8 + 8 * i); if (!s) continue;
        if (i == 0) { a = U32(s, 0x28); b = U32(s, 0x2c); } else { if (a < U32(s, 0x28)) a = U32(s, 0x28); if (b < U32(s, 0x2c)) b = U32(s, 0x2c); } }
    if (!a) { if (!b) return 0; a = (uint32_t)palh_get_int(dev[0], 0x18) * b; }
    uint32_t g = (uint32_t)palh_get_int(dev[0], 0x1a);
    return (uint64_t)(((a + g - 1) / g) * g);
}
// main+0xda2920: a shader set's code memory: o+0x28 its pool block p (+8 the base offset, +0x20 its own MemoryPoolImpl, +0x30 the pool used). Given a pool (x2) at
//   address x3 inside o: that pool, base = (x3 - o) + p+8 + the pool's buffer address; else p's own pool initialised (main+0xcdef7c on p) and its buffer address. Then
//   each of o+0x1c programs (o+0x20 + *(TLS-ish GOT main+0x46d1f00) + 64 k) has each stage's code (main+0x7f1b9c(program, stage 0..5)) at base - p+8 + its +0x10;
//   o+0x14 = 0
void palh_shader_memory(uint8_t *o, void *dev, void *const *pool, uint8_t *at) {
    uint8_t *p = PTR(o, 0x28); uint64_t base;
    if (pool) {
        PTR(p, 0x30) = (uint8_t *)pool; uint64_t off = U64(p, 8);
        uint64_t a = NVNCALL(PH_POOL_BUF_ADDR, nvnMemoryPoolGetBufferAddress, uint64_t (*)(void *))(pool[0]);
        base = (uint64_t)(at - o) + off + a;
    } else {
        uint8_t *own = PTR(p, 0x20);
        GR_FN(0xcdef7c, void (*)(uint8_t *, void *, const void *))(own, dev, p);
        PTR(p, 0x30) = own;
        base = NVNCALL(PH_POOL_BUF_ADDR, nvnMemoryPoolGetBufferAddress, uint64_t (*)(void *))(PTR(own, 0));
    }
    int32_t n = I32(o, 0x1c);
    if (n >= 1) {
        const int64_t *rel = *(const int64_t *const *)(void *)(g_gr_main + 0x46d1f00);
        for (uint64_t k = 0; k < (uint64_t)(uint32_t)n; k++) {
            uint8_t *prog = *(uint8_t **)(PTR(o, 0x20) + *rel + 0x40 * k);
            if (!prog) continue;
            for (int32_t st = 0; st < 6; st++) {
                uint8_t *c = GR_FN(0x7f1b9c, uint8_t *(*)(uint8_t *, int32_t))(prog, st);
                if (c) U64(c, 0) = (base - U64(p, 8)) + U64(c, 0x10);
            }
        }
    }
    U8(o, 0x14) = 0;
}
// main+0xeacacc RasterizerStateImpl::Initialize(device, info {+0 fill, +1 front face, +2 cull, +4 flags (bit 0 depth clip off, 1 multisample, 2 raster on), +6
//   conservative (1), +8 slope scale, +0xc depth bias, +0x10 clamp, +0x18 samples, +0x1a alpha to coverage, +0x1c sample mask}): the NVNpolygonState at o+0 (the
//   game's conversions main+0x7f13ec / +0x7f1368 / +0x7f1378), offset enables 7 when any of bias / clamp / slope is non-zero, o+0x20 / +0x24 / +0x28 bias (as a float),
//   clamp, slope, o+0x1c the sample mask, the NVNmultisampleState at o+4, o+0x2d flag bits (0 multisample, 1 !raster-on, 2 !depth-clip-off, 3 conservative), o+0x2c = 1
void palh_raster_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev;
    N0(PH_POLY_DEFAULTS, nvnPolygonStateSetDefaults)(o);
    int32_t v = GR_FN(0x7f13ec, int32_t (*)(uint32_t))(info[2]); NI(PH_POLY_CULL, nvnPolygonStateSetCullFace)(o, v);
    v = GR_FN(0x7f1368, int32_t (*)(uint32_t))(info[1]); NI(PH_POLY_FRONT, nvnPolygonStateSetFrontFace)(o, v);
    v = GR_FN(0x7f1378, int32_t (*)(uint32_t))(info[0]); NI(PH_POLY_MODE, nvnPolygonStateSetPolygonMode)(o, v);
    int32_t bias = I32(info, 0xc); float clamp = F32(info, 0x10), slope = F32(info, 8);
    F32(o, 0x20) = (float)bias; F32(o, 0x24) = clamp; F32(o, 0x28) = slope;
    NI(PH_POLY_OFFSET_EN, nvnPolygonStateSetPolygonOffsetEnables)(o, (slope != 0.0f || clamp != 0.0f || bias != 0) ? 7 : 0);
    U32(o, 0x1c) = U32(info, 0x1c);
    uint8_t *ms = o + 4;
    N0(PH_MS_DEFAULTS, nvnMultisampleStateSetDefaults)(ms);
    NI(PH_MS_ENABLE, nvnMultisampleStateSetMultisampleEnable)(ms, (info[4] >> 1) & 1);
    NI(PH_MS_SAMPLES, nvnMultisampleStateSetSamples)(ms, info[0x18] > 1 ? info[0x18] : 0);
    NI(PH_MS_A2C, nvnMultisampleStateSetAlphaToCoverageEnable)(ms, info[0x1a] & 1);
    uint32_t b = U8(o, 0x2d);
    b = (b & ~1u) | ((uint32_t)(info[4] >> 1) & 1); U8(o, 0x2d) = (uint8_t)b;
    b = (b & ~2u) | (((uint32_t)info[4] >> 2 & 1) << 1); b ^= 2; U8(o, 0x2d) = (uint8_t)b;
    b = (b & ~4u) | (((uint32_t)info[4] & 1) << 2); b ^= 4; U8(o, 0x2d) = (uint8_t)b;
    b = (b & ~8u) | ((uint32_t)(info[6] == 1) << 3); U8(o, 0x2d) = (uint8_t)b;
    U8(o, 0x2c) = 1;
}
// main+0xead338 BlendStateImpl::Initialize(device, info {+0 target count, +1 logic op, +2 u16 flags (bit 2 independent, bit 3 logic op), +4..+0x10 the blend colour,
//   +0x18 targets (32 bytes: +0 enable, +1 / +2 colour src / dst, +3 colour op, +4 / +5 alpha src / dst, +6 alpha op, +7 channel mask)}): o+0 the NVNblendStates (8 bytes
//   each), o+8 the colour state, o+0xc the channel mask state, o+0x10.. the colour, o+0x25 the count (conversions main+0x7f1348 / +0x7f1338 / +0x7f1358); o+0x24 = 1
void palh_blend_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev;
    const uint8_t *tg = PTR(info, 0x18);
    U32(o, 0x10) = U32(info, 4); U32(o, 0x14) = U32(info, 8); U32(o, 0x18) = U32(info, 0xc); U32(o, 0x1c) = U32(info, 0x10);
    uint8_t *bs = PTR(o, 0), *cs = o + 8, *cm = o + 0xc;
    N0(PH_COLOR_DEFAULTS, nvnColorStateSetDefaults)(cs);
    N0(PH_CM_DEFAULTS, nvnChannelMaskStateSetDefaults)(cm);
    U8(o, 0x25) = info[0];
    uint16_t fl = U16(info, 2);
    for (uint64_t i = 0; i < info[0]; i++, bs += 8) {
        const uint8_t *e = tg + 32 * ((fl & 4) ? i : 0);
        NVNCALL(PH_COLOR_BLEND_EN, nvnColorStateSetBlendEnable, void (*)(void *, int32_t, uint32_t))(cs, (int32_t)i, e[0] & 1);
        N0(PH_BLEND_DEFAULTS, nvnBlendStateSetDefaults)(bs);
        NI(PH_BLEND_TARGET, nvnBlendStateSetBlendTarget)(bs, (int32_t)i);
        int32_t f1 = GR_FN(0x7f1348, int32_t (*)(uint32_t))(e[1]), f2 = GR_FN(0x7f1348, int32_t (*)(uint32_t))(e[2]);
        int32_t f3 = GR_FN(0x7f1348, int32_t (*)(uint32_t))(e[4]), f4 = GR_FN(0x7f1348, int32_t (*)(uint32_t))(e[5]);
        NVNCALL(PH_BLEND_FUNC, nvnBlendStateSetBlendFunc, void (*)(void *, int32_t, int32_t, int32_t, int32_t))(bs, f1, f2, f3, f4);
        int32_t q1 = GR_FN(0x7f1338, int32_t (*)(uint32_t))(e[3]), q2 = GR_FN(0x7f1338, int32_t (*)(uint32_t))(e[6]);
        NVNCALL(PH_BLEND_EQ, nvnBlendStateSetBlendEquation, void (*)(void *, int32_t, int32_t))(bs, q1, q2);
        uint8_t m = e[7];
        NVNCALL(PH_CM_MASK, nvnChannelMaskStateSetChannelMask, void (*)(void *, int32_t, uint32_t, uint32_t, uint32_t, uint32_t))(cm, (int32_t)i, m & 1, (m >> 1) & 1, (m >> 2) & 1, (m >> 3) & 1);
        fl = U16(info, 2);
    }
    if (fl & 8) { int32_t op = GR_FN(0x7f1358, int32_t (*)(uint32_t))(info[1]); NI(PH_COLOR_LOGIC, nvnColorStateSetLogicOp)(cs, op); }
    U8(o, 0x24) = 1;
}
// main+0x135b6a4 DepthStencilStateImpl::Initialize(device, info {+0 depth func, +1 / +2 stencil read / write masks, +4 u16 flags (bit 0 depth test, 1 depth write,
//   2 stencil test), +8..+0xb front stencil fail / depth fail / pass / func, +0xc front ref, +0x18..+0x1b back, +0x1c back ref}): the NVNdepthStencilState at o+0
//   (conversions main+0x7f1308 / +0x7f1328 / +0x7f1318; back = face 2 first, then front = 1), o+8 / +0xc masks, o+0x10 / +0x14 back / front refs, o+0x1a the flags,
//   o+0x18 = 1
void palh_ds_init(uint8_t *o, void *dev, const uint8_t *info) {
    (void)dev;
    U16(o, 0x1a) = U16(info, 4);
    N0(PH_DS_DEFAULTS, nvnDepthStencilStateSetDefaults)(o);
    NI(PH_DS_DTEST, nvnDepthStencilStateSetDepthTestEnable)(o, info[4] & 1);
    NI(PH_DS_DWRITE, nvnDepthStencilStateSetDepthWriteEnable)(o, (info[4] >> 1) & 1);
    NI(PH_DS_STEST, nvnDepthStencilStateSetStencilTestEnable)(o, (info[4] >> 2) & 1);
    int32_t v = GR_FN(0x7f1308, int32_t (*)(uint32_t))(info[0]); NI(PH_DS_DFUNC, nvnDepthStencilStateSetDepthFunc)(o, v);
    typedef int32_t (*cv_t)(uint32_t);
    typedef void (*sf_t)(void *, int32_t, int32_t); typedef void (*so_t)(void *, int32_t, int32_t, int32_t, int32_t);
    v = GR_FN(0x7f1328, cv_t)(info[0x1b]); NVNCALL(PH_DS_SFUNC, nvnDepthStencilStateSetStencilFunc, sf_t)(o, 2, v);
    int32_t a = GR_FN(0x7f1318, cv_t)(info[0x18]), b = GR_FN(0x7f1318, cv_t)(info[0x19]), c = GR_FN(0x7f1318, cv_t)(info[0x1a]);
    NVNCALL(PH_DS_SOP, nvnDepthStencilStateSetStencilOp, so_t)(o, 2, a, b, c);
    v = GR_FN(0x7f1328, cv_t)(info[0xb]); NVNCALL(PH_DS_SFUNC, nvnDepthStencilStateSetStencilFunc, sf_t)(o, 1, v);
    a = GR_FN(0x7f1318, cv_t)(info[8]); b = GR_FN(0x7f1318, cv_t)(info[9]); c = GR_FN(0x7f1318, cv_t)(info[0xa]);
    NVNCALL(PH_DS_SOP, nvnDepthStencilStateSetStencilOp, so_t)(o, 1, a, b, c);
    U32(o, 0x10) = info[0x1c]; U32(o, 0x14) = info[0xc]; U32(o, 8) = info[1]; U32(o, 0xc) = info[2];
    U8(o, 0x18) = 1;
}
// main+0x158773c / +0x1587960: a descriptor pool's info from its NVN pool: o+1 the kind (1 textures, 2 samplers), o+4 its size, o+8 0x100, o+0x10 the pool, o+2 bit 0
//   set, o+0 = 1
void palh_tex_pool_info(uint8_t *o, void *pool) {
    U8(o, 1) = 1;
    int32_t n = NVNCALL(PH_TPOOL_SIZE, nvnTexturePoolGetSize, int32_t (*)(const void *))(pool);
    I32(o, 4) = n; I32(o, 8) = 0x100; PTR(o, 0x10) = pool; U8(o, 0) = 1; U8(o, 2) |= 1;
}
void palh_smp_pool_info(uint8_t *o, void *pool) {
    U8(o, 1) = 2;
    int32_t n = NVNCALL(PH_SPOOL_SIZE, nvnSamplerPoolGetSize, int32_t (*)(const void *))(pool);
    I32(o, 4) = n; I32(o, 8) = 0x100; U8(o, 2) |= 1; PTR(o, 0x10) = pool; U8(o, 0) = 1;
}
// main+0x261ab74 ShaderImpl::Finalize: nvnProgramFinalize(o+8); o+0xd8 its code block: its pool (+0x100, finalised and freed by main+0x27b4b70), +0x110 freed,
//   +0x188 cleared, then the block freed; o+0 = 0
void palh_program_fini(uint8_t *o) {
    N0(PH_PROG_FINI, nvnProgramFinalize)(PTR(o, 8));
    uint8_t *blk = PTR(o, 0xd8); PTR(o, 8) = NULL;
    if (blk) {
        if (PTR(blk, 0x100)) { N0(PH_POOL_FINI, nvnMemoryPoolFinalize)(blk); GR_FN(0x27b4b70, void (*)(void *))(PTR(blk, 0x100)); U64(blk, 0x100) = 0; U64(blk, 0x108) = 0; }
        if (PTR(blk, 0x110)) { GR_FN(0x27b4b70, void (*)(void *))(PTR(blk, 0x110)); PTR(blk, 0x110) = NULL; }
        U64(blk, 0x188) = 0;
        GR_FN(0x27b4b70, void (*)(void *))(PTR(o, 0xd8)); PTR(o, 0xd8) = NULL;
    }
    U8(o, 0) = 0;
}

// ======================================================================= Game Freak: device, window, sync =======================================================
// main+0xbcb644: the engine's device (embedded at o+0x10) after creation: window origin mode 1, depth mode 1, fast clear colour main+0x3bab620 (16 bytes) for
//   format 0x25, then main+0xbcb6d8(o+0x3010, the device)
void palh_device_setup(uint8_t *o) {
    void *dev = o + 0x10;
    NI(PHS_DEV_ORIGIN, nvnDeviceSetWindowOriginMode)(dev, 1);
    NI(PHS_DEV_DEPTH_MODE, nvnDeviceSetDepthMode)(dev, 1);
    uint64_t c[2]; memcpy(c, RO(0x3bab620), 16);
    NVNCALL(PHS_DEV_FAST_CLEAR, nvnDeviceRegisterFastClearColor, int32_t (*)(void *, const void *, int32_t))(dev, c, 0x25);
    GR_FN(0xbcb6d8, void (*)(uint8_t *, void *))(o + 0x3010, dev);
}
typedef struct { uint64_t a, b; } palh_pair;
typedef struct { uint8_t *p; void *alloc; uint64_t size, align; } palh_uptr;
typedef struct { int32_t a, b, c, pad; uint64_t d; } palh_pace;   // (main+0xbcc080's result, through X8)
// main+0xbcbec8: the frame's start for a presenter o (+0x30 the engine, +0xb0 its timing): o+0xc0 = 1 (u64); two 16-byte timing records (main+0xbcc070(*(o+0xb0), 0 /
//   1)) to main+0xbcc4e8(engine, o+0xc0, them, 2); main+0xbcc09c(engine, 0) -> o+0xd8 / +0xe0 {ok; NVNsync}; when o+0xc0 and ok: AcquireTexture on the window
//   *(engine+0x6030)[o+0xc4] (32-byte entries) with that sync, the index to window+0x180; o+0x108 the index (0 otherwise); main+0xbcc09c again -> o+0xe8 / +0xf0,
//   main+0xbcc08c(engine, o+0xe8, 1, 0); the pacing record (main+0xbcc080) with cfg+0x5c / +0x60 / +0x64 / +0x68 where at least 1, main+0xbcc17c -> o+0xc8 / +0xd0;
//   then when o+0xc0: SetPresentInterval(cfg+0x58 + 1) on that window
void palh_frame_begin(uint8_t *o, const uint8_t *cfg) {
    U64(o, 0xc0) = 1;
    uint8_t t0[16], t1[16]; t0[0] = 0; t1[0] = 0;
    memcpy(t0, GR_FN(0xbcc070, const void *(*)(void *, int32_t))(PTR(o, 0xb0), 0), 16);
    memcpy(t1, GR_FN(0xbcc070, const void *(*)(void *, int32_t))(PTR(o, 0xb0), 1), 16);
    uint8_t tt[32]; memcpy(tt, t0, 16); memcpy(tt + 16, t1, 16);
    GR_FN(0xbcc4e8, void (*)(void *, uint8_t *, void *, int32_t))(PTR(o, 0x30), o + 0xc0, tt, 2);
    palh_pair r = GR_FN(0xbcc09c, palh_pair (*)(void *, void *))(PTR(o, 0x30), NULL);
    U64(o, 0xd8) = r.a; U64(o, 0xe0) = r.b;
    uint8_t *eng = PTR(o, 0x30); int32_t ti = 0;
    if (U8(o, 0xc0) && (r.a & 0xff)) {
        uint8_t *win = *(uint8_t **)(PTR(eng, 0x6030) + ((uint64_t)U32(o, 0xc4) << 5));
        int32_t idx = 0;
        NVNCALL(PHS_WIN_ACQUIRE, nvnWindowAcquireTexture, int32_t (*)(void *, void *, int32_t *))(win, (void *)(uintptr_t)r.b, &idx);
        ti = idx; I32(win, 0x180) = ti;
        eng = PTR(o, 0x30);
    }
    U32(o, 0x108) = (uint32_t)ti;
    r = GR_FN(0xbcc09c, palh_pair (*)(void *, void *))(eng, NULL);
    U64(o, 0xe8) = r.a; U64(o, 0xf0) = r.b;
    GR_FN(0xbcc08c, void (*)(void *, uint8_t *, int32_t, int32_t))(PTR(o, 0x30), o + 0xe8, 1, 0);
    palh_pace pc = GR_FN(0xbcc080, palh_pace (*)(void *))(PTR(o, 0x30));
    if (I32(cfg, 0x5c) >= 1) pc.a = I32(cfg, 0x5c);
    if (I32(cfg, 0x60) >= 1) pc.b = I32(cfg, 0x60);
    if (I32(cfg, 0x64) >= 1) pc.c = I32(cfg, 0x64);
    if (I32(cfg, 0x68) >= 1) pc.d = U32(cfg, 0x68);
    uint8_t on = U8(o, 0xc0);
    r = GR_FN(0xbcc17c, palh_pair (*)(void *, palh_pace *))(PTR(o, 0x30), &pc);
    U64(o, 0xc8) = r.a; U64(o, 0xd0) = r.b;
    if (on) {
        uint8_t *win = *(uint8_t **)(PTR(PTR(o, 0x30), 0x6030) + ((uint64_t)U32(o, 0xc4) << 5));
        NI(PHS_WIN_INTERVAL, nvnWindowSetPresentInterval)(win, I32(cfg, 0x58) + 1);
    }
}
// main+0xbcc1c0: an NVNsync object (0x48 bytes from the allocator's +0x10, alignment 8; NULL: an empty result) with the allocator on the thread's allocator stack
//   (as the queue's, main+0xbcd600) around nvnSyncInitialize(sync, *dev); +0x40 u16 = 0, +0x42 the result; {sync, allocator, 0x48, 8} through X8
palh_uptr palh_sync_create(void *alloc, void *const *dev) {
    uint8_t *s = ((uint8_t *(*)(void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[2])(alloc, 0x48, 8);
    if (!s) return (palh_uptr){ 0, 0, 0, 0 };
    uint8_t *st = GR_FN(0x343da20, uint8_t *(*)(uint32_t))(*GR_FN(0xf53840, const uint32_t *(*)(void))());
    uint64_t n = U64(st, 0x80);
    if (n >= 16) { GR_FN(0x343c640, void (*)(void))(); __builtin_unreachable(); }
    ((void **)st)[n] = alloc; U64(st, 0x80) += 1;
    U16(s, 0x40) = 0;
    uint32_t ok = NVNCALL(PHS_SYNC_INIT, nvnSyncInitialize, uint32_t (*)(void *, void *))(s, dev[0]);
    U8(s, 0x42) = (ok & 0xff) != 0;
    palh_uptr r = { s, alloc, 0x48, 8 };
    U64(st, 0x80) -= 1;
    return r;
}
// main+0xbcca8c: the engine's window o (the NVNwindow itself; +0x1c0 the native window): a builder (device, native window, n textures), nvnWindowInitialize: o+0x1c8 =
//   1 when it succeeded; then main+0xbccf8c(o+0x188, the texture objects, their end (16 bytes each))
void palh_window_init(uint8_t *o, void *dev, uint8_t *texobjs, void *const *textures, uint32_t n) {
    uint64_t wb[8] __attribute__((aligned(16))); memset(wb, 0, sizeof wb);
    N0(PHS_WB_DEFAULTS, nvnWindowBuilderSetDefaults)(wb);
    NVNCALL(PHS_WB_DEVICE, nvnWindowBuilderSetDevice, void (*)(void *, void *))(wb, dev);
    NVNCALL(PHS_WB_NATIVE, nvnWindowBuilderSetNativeWindow, void (*)(void *, void *))(wb, PTR(o, 0x1c0));
    NVNCALL(PHS_WB_TEXTURES, nvnWindowBuilderSetTextures, void (*)(void *, int32_t, void *const *))(wb, (int32_t)n, textures);
    uint32_t ok = NVNCALL(PHS_WIN_INIT, nvnWindowInitialize, uint32_t (*)(void *, const void *))(o, wb);
    if (ok & 0xff) U8(o, 0x1c8) = 1;
    GR_FN(0xbccf8c, void (*)(uint8_t *, uint8_t *, uint8_t *))(o + 0x188, texobjs, texobjs + 16 * (uint64_t)n);
}
// main+0x264c798 (a leaf): nvnWindowFinalize when o+0x1c8
void palh_window_fini(uint8_t *o) { if (U8(o, 0x1c8)) N0(PHS_WIN_FINI, nvnWindowFinalize)(o); }
// main+0x264c70c: the engine's device teardown: the global (GOT main+0x46db018 -> its pointer variable) +0x10 owner released (main+0x264c0e4(+0x18, it)) and cleared,
//   nvnDeviceFinalize(o+0x10), each window in o+0x6030..+0x6038 (32-byte entries) through main+0x264c798, main+0x264c794(o+0x6028) (a bare return); returns 1
uint32_t palh_device_fini(uint8_t *o) {
    uint8_t *g = **(uint8_t **const *)(void *)(g_gr_main + 0x46db018);
    void *own = PTR(g, 0x10); PTR(g, 0x10) = NULL;
    if (own) GR_FN(0x264c0e4, void (*)(uint8_t *, void *))(g + 0x18, own);
    N0(PHS_DEV_FINI, nvnDeviceFinalize)(o + 0x10);
    for (uint8_t *e = PTR(o, 0x6030), *end = PTR(o, 0x6038); e != end; e += 0x20) GR_FN(0x264c798, void (*)(void *))(*(void **)e);
    GR_FN(0x264c794, void (*)(void *))(PTR(o, 0x6028));
    return 1;
}
// the deleters' free (d: allocator, size, alignment; main+0xb4e564 says deferred: main+0xb48fe8), inside a deferred-free scope (main+0xb4e5a0 / +0xb4e70c)
static void palh_free(const uint64_t *d, void *p) {
    void *alloc = (void *)(uintptr_t)d[0]; uint64_t size = d[1], align = d[2];
    if (GR_FN(0xb4e564, uint32_t (*)(void *))(alloc) & 1) GR_FN(0xb48fe8, void (*)(void *, void *, uint64_t, uint64_t))(alloc, p, size, align);
    else ((void (*)(void *, void *, uint64_t, uint64_t))(*(void *const *const *)alloc)[3])(alloc, p, size, align);
}
// main+0x2654328: the sync's deleter: nvnSyncFinalize when +0x42, freed
void palh_sync_delete(const uint64_t *d, uint8_t *s) {
    uint64_t scope[3]; GR_FN(0xb4e5a0, void (*)(void *, void *))(scope, NULL);
    if (U8(s, 0x42)) N0(PHS_SYNC_FINI, nvnSyncFinalize)(s);
    palh_free(d, s);
    GR_FN(0xb4e70c, void (*)(void *))(scope);
}
// main+0x26545a8: an event object's deleter: nvnEventFinalize when +0x60, main+0x15879bc(+0x40), its +0x48 shared owner released (count at +0x28: the last one
//   calls its +0x10; already 0: the game's AbortImpl), freed
void palh_event_delete(const uint64_t *d, uint8_t *ev) {
    uint64_t scope[3]; GR_FN(0xb4e5a0, void (*)(void *, void *))(scope, NULL);
    if (U8(ev, 0x60)) N0(PHS_EVENT_FINI, nvnEventFinalize)(ev);
    GR_FN(0x15879bc, void (*)(void *))(ev + 0x40);
    uint8_t *sh = PTR(ev, 0x48);
    if (sh) {
        int32_t old = __atomic_fetch_sub((int32_t *)(void *)(sh + 0x28), 1, __ATOMIC_ACQ_REL);
        if (old - 1 == 0) ((void (*)(void *))(*(void *const *const *)sh)[2])(sh);
        else if (old == 0) { GR_FN(0x343e5c0, void (*)(const void *, const void *, const void *, int32_t, const void *))(RO(0x3b62fd2), RO(0x3b4f8a8), RO(0x3af6f55), 0x58, RO(0x3b3adda)); __builtin_unreachable(); }
    }
    palh_free(d, ev);
    GR_FN(0xb4e70c, void (*)(void *))(scope);
}
