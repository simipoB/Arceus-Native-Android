#!/usr/bin/env python3
# Generates gr_nvn_pure.inc: the game renderer's own copies of the NVN functions that only read or write the object they are given (state objects, builders,
#   views, getters), taken verbatim from dm/gfx/nvn/hle_nvn.c so the two cannot differ. gr_nvn.c includes the result; under DM_GR=2 the game renderer's
#   NVNCALL / NVNCALL_GOT find these first (gr_impl), and hle_nvn.c serves only what is not moved yet (each such name is logged once: what is left).
#   python3 gr_nvn_gen.py [hle_nvn.c] [out]        (run again whenever hle_nvn.c's copies change; --check fails if the output would change)
import re, sys

PURE = [
    r'nvn(Blend|Color|ChannelMask|DepthStencil|Multisample|Polygon|VertexAttrib|VertexStream)State\w+',
    r'nvnTextureView\w+',
    r'nvnTextureBuilder(Set|Get)\w+',
    r'nvnSamplerBuilder\w+', r'nvnMemoryPoolBuilder\w+', r'nvnBufferBuilder\w+', r'nvnDeviceBuilder\w+',
    r'nvnTextureGet(Flags|Width|Height|Depth|StorageSize|Stride|Levels|Samples|MemoryPool|MemoryOffset|ZCullStorageSize|ViewOffset|Swizzle|StorageClass|Format|Target|DepthStencilMode)',
    r'nvnTextureCompare',
    r'nvnSamplerGet\w+',
    r'nvnBufferGet(Address|Size|MemoryPool|MemoryOffset)', r'nvnBufferMap', r'nvnBuffer(Flush|Invalidate)MappedRange',
    r'nvnMemoryPool(GetBufferAddress|Map|GetSize|GetFlags|InvalidateMappedRange)',
    r'nvnDeviceGet(Integer|ImageHandle|SeparateTextureHandle|SeparateSamplerHandle|TextureHandle|TexelFetchHandle|WindowOriginMode|DepthMode)',
    # (2026-12-05, batch 2) initializers / finalizers / setters of the object given, with at most a call into the renderer's backend (mtl_*: the native
    #   renderer's own shim, dm/gfx/native/nr_shim.c, not the NVN layer)
    r'nvnDevice(Initialize|Finalize|InstallDebugCallback|SetWindowOriginMode|SetDepthMode)',
    r'nvnQueueBuilder\w+', r'nvnQueue(Initialize|Finalize|GetError|Flush)',
    r'nvnSync(Initialize|Finalize)',
    r'nvnCommandBuffer(Initialize|Finalize|SetMemoryCallback|SetMemoryCallbackData|IsRecording|RestoreZCullData|SaveZCullData)',
    r'nvn(Texture|Sampler)PoolGetSize',
    r'nvnWindowBuilderSetNumActiveTextures',
    r'nvnProgramInitialize', r'nvnSampler(Initialize|Finalize)', r'nvnBuffer(Initialize|Finalize)',
    r'nvn(Buffer|MemoryPool|Program|Sampler|Texture|TexturePool|SamplerPool|Queue|Sync|Window|CommandBuffer|Event|Device)SetDebugLabel',
    r'nvnEvent(BuilderSetDefaults|BuilderSetStorage|Initialize|Finalize|GetValue|Signal)',
    # (batch 3) command recording: every record goes into the game renderer's list for that command buffer (gr_nvn.c cmd_alloc → gr_rec.c gr_nvn_alloc), in the
    #   NVN layer's record format, which gr_exec.c nvn_op runs. Not here: the binds that number textures by descriptor pool (the pool tables move with the
    #   resources), Begin / EndRecording, Copy / CallCommands, Add*Memory and BindProgram (gr_nvn.c, by hand)
    r'nvnCommandBuffer(SignalEvent|FenceSync|ResetCounter|ReportCounter|ReportValue|CopyBufferToBuffer|UpdateUniformBuffer|ClearBuffer|SetRenderTargets|ClearColor(ui|i)?'
    r'|SetStencilCullCriteria|ClearDepthStencil|SetViewports?|SetScissors?|SetDepthRanges?|Bind(Blend|Color|ChannelMask|Multisample|Polygon|DepthStencil|VertexAttrib|VertexStream)State'
    r'|BindVertexBuffers?|Bind(Uniform|Storage)Buffers?|SetStencil(ValueMask|Mask|Ref)|SetPolygonOffsetClamp|Draw\w+|MultiDraw\w+|DispatchCompute\w*|Barrier'
    r'|CopyBufferToTexture|CopyTextureToBuffer|ClearTexture(ui)?|CopyTextureToTexture|SetCopy(Row|Image)Stride|SetBlendColor|\w*TransformFeedback\w*'
    r'|SetRenderEnable\w*|SetDepthClamp|SetAlphaRef|SetLineWidth|SetPointSize|SetPrimitiveRestart|SetRasterizerDiscard|SetSampleMask|SetConservativeRasterEnable'
    r'|SetTiledCache\w+|SetColorReduction\w+|Downsample\w*|GetCommandMemoryUsed|GetControlMemoryUsed|SetCommandMemoryCallbackEnabled)',
    # (batch 4) descriptor pools: each pool's base in one ID space, the registrations (reg_note: what changed, for gr's kept secondaries; then the replay's ID tables, through
    #   the NVN layer's queue for now: nvn_rq_reg_tex / nvn_rq_reg_samp, in order with the submissions) and every bind that numbers by the pool bound
    r'nvn(Texture|Sampler)Pool(Initialize|Finalize|RegisterTexture|RegisterImage|RegisterSampler)',
    r'nvnCommandBuffer(Set(Texture|Sampler)Pool|BindImages?|BindSeparate\w+|BindTexture|BindTexturesDeferred)',
    # (batch 5) textures and programs: the backend's objects (mtl_tex_init / mtl_tex_release, the program keys and mtl_prog_release). A finalize waits for the
    #   queue first (the NVN layer's still: rq_drain); the CPU-filled texture tracking (ft_*) is off for every game this builds (gr_nvn.c)
    r'nvnTexture(Initialize|Finalize|WriteTexels|WriteTexelsStrided|FlushTexels|ReadTexels|ReadTexelsStrided|InvalidateTexels)',
    r'nvnProgram(Finalize|SetShaders|SetShadersExt|SetSampleShading)',
    # (batch 6) memory pools: the backend's pool table (mtl_pool_add_ex / mtl_pool_del, under gr's pool-delete lock) and the dirty-page tracker (nvn_dirty.c).
    #   Sparse (virtual) pools are not here: no game the game renderer runs maps one (gr_nvn.c vpool_*)
    r'nvnMemoryPool(Initialize|Finalize|FlushMappedRange)',
    # (batch 7) what Legends: Arceus asks besides: a sampler compare, GPU timestamps (gr_nvn.c gr_gpu_ts614: the DM_GPU_TS setting, read as the NVN layer does)
    r'nvnSamplerCompare', r'nvnDevice(GetTimestampInNanoseconds|GetCurrentTimestampInNanoseconds|RegisterFastClearColor|RegisterFastClearDepth|FinalizeCommandHandle)',
]
# (2026-12-07) Not here, though they were: the queue's WaitSync, the window builders and WindowSetCrop. They moved with the frame driver to
#   dm/gfx/nvn/nvn_frame.c, which lists them in the game renderer's table itself (NVN_FRAME): one copy for both renderers
# Not pure though they match: they reach hle_nvn.c's tables or the old engine (left to it until their family moves)
NOT = {'nvnTextureBuilderSetPackagedTextureData'}
HELPERS = ['log_layout', 'tex_swz', 'ev_signal', 'rec', 'copy_view', 'tex_snap', 'bind_state', 'rec_downsample', 'dpool_add', 'dpool_base', 'cb_pool_set', 'reg_note', 'bind_handles',
           'tex_cpu_written', 'write_region_bl', 'write_texels', 'read_texels', 'pk_get', 'pk_drop', 'keys_hash']   # static helpers the copies call (copied too); g_devinfo / nvn_api / g_layout_logged come with them below
STATIC_BLOCKS = [r'^static const int g_devinfo\[\] = \{', r'^__attribute__\(\(weak\)\) int dm_sdk_major', r'^static void nvn_api\(int api\[2\]\) \{',
                 r'^static uint64_t g_layout_logged;', r'^typedef struct \{ NVNdevice \*dev; const pool_t \*pool; int64_t off; uint64_t size; \} buf_builder_t;',
                 r'^typedef struct \{ uint32_t magic; const pool_t \*pool; int64_t off; uint64_t size; \} buf_t;',
                 r'^#define REC\(', r'^#define RECN\(', r'^#define SNAP_OFF\(', r'^#define REC_SNAP\(', r'^enum \{ MDI_MAX = ',
                 r'^enum \{ NDPOOL = ', r'^static struct dpool_base ', r'^static int g_ntpb, ', r'^static pthread_mutex_t g_dpool_mu ', r'^static struct \{ const void \*cmd; ',
                 r'^static _Atomic uint64_t g_reg_changes;',
                 r'^typedef struct \{ uint8_t key\[6\]\[8\]; uint8_t ok; \} prog_keys_t;', r'^static pthread_mutex_t g_pk_mu ',
                 r'^typedef struct \{ NVNbufferAddress data; const void \*control; uint64_t ext; \} shader_data_ext;']

def blocks(src):
    """(name, text) of every NVN(...) / NVN_NOPROTO(...) definition, braces balanced"""
    out = []
    for m in re.finditer(r'^(NVN|NVN_NOPROTO)\((nvn\w+),', src, re.M):
        i = src.index('{', m.end()); d = 0; j = i
        while True:
            c = src[j]
            if c == '{': d += 1
            elif c == '}':
                d -= 1
                if d == 0: break
            j += 1
        out.append((m.group(2), src[m.start():j + 1]))
    return out

def static_block(src, pat):
    m = re.search(pat, src, re.M)
    if not m: sys.exit('gr_nvn_gen: not found in hle_nvn.c: ' + pat)
    s = m.start()
    if src[m.end() - 1] != '{':   # one line
        return src[s:src.index('\n', s)]
    d = 0; j = src.index('{', s)
    while True:
        c = src[j]
        if c == '{': d += 1
        elif c == '}':
            d -= 1
            if d == 0: break
        j += 1
    e = j + 1
    if src[e:e + 1] == ';': e += 1
    return src[s:e]

def helper(src, name):
    # (the definition, not a declaration ahead of it: no ';' before its body's '{')
    m = next((x for x in re.finditer(r'^static [^\n(]*?\b' + name + r'\(', src, re.M) if ';' not in src[x.end():src.index('{', x.end())]), None)
    if not m: sys.exit('gr_nvn_gen: helper not found: ' + name)
    d = 0; j = src.index('{', m.start())
    while True:
        c = src[j]
        if c == '{': d += 1
        elif c == '}':
            d -= 1
            if d == 0: break
        j += 1
    e = src.find('\n', j)
    return src[m.start():e if e >= 0 else j + 1]

def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    inp = a[0] if a else '../nvn/hle_nvn.c'; outp = a[1] if len(a) > 1 else 'gr_nvn_pure.inc'
    src = open(inp, encoding='utf-8').read()
    pure = [(n, t) for n, t in blocks(src) if n not in NOT and any(re.fullmatch(p, n) for p in PURE)]
    seen = set(); body = []
    for n, t in pure:
        if n in seen: continue
        seen.add(n); body.append(re.sub(r'\bh_(nvn\w+)', r'g_\1', re.sub(r'^NVN(_NOPROTO)?\(', lambda m: 'GRN' + (m.group(1) or '') + '(', t)))
    pre = [static_block(src, p) for p in STATIC_BLOCKS] + [helper(src, h) for h in HELPERS]
    # (a copy that calls another NVN function calls the game renderer's copy of it: it must be one)
    for n, t in pure:
        for c in set(re.findall(r'\bh_(nvn\w+)', t)):
            if c not in seen: sys.exit('gr_nvn_gen: %s calls %s, which is not copied' % (n, c))
    txt = ('// GENERATED by gr_nvn_gen.py from dm/gfx/nvn/hle_nvn.c: do not edit; run the generator again. %d functions.\n' % len(seen) +
           '\n'.join(pre) + '\n' + '\n'.join(body) + '\n')
    if '--check' in sys.argv:
        old = open(outp, encoding='utf-8').read() if __import__('os').path.exists(outp) else ''
        sys.exit(0 if old == txt else 'gr_nvn_gen: %s is out of date' % outp)
    open(outp, 'w', encoding='utf-8', newline='\n').write(txt)
    print('%s: %d functions' % (outp, len(seen)))

main()
