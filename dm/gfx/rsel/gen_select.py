#!/usr/bin/env python3
"""The renderer selector: one APK holds both backends, the NVN->Vulkan engine (dm/gfx/nvn/nvn_vk.c) and the native renderer (dm/gfx/native, nr_* names).

  python3 dm/gfx/rsel/gen_select.py            writes rsel_vk_rename.h and rsel_select.c next to this file (both generated: edit this script, not them)

- rsel_vk_rename.h is force-included into nvn_vk.c only (-include): its exported backend functions become vk_<name>, so nothing else in the app reaches them directly.
- rsel_select.c defines the plain names the rest of the app calls (hle_nvn.c, golden_rec.c, android_main.c, ...). Each forwards to the native renderer's nr_*
  function when DM_RENDERER=native (env.txt) and that build has a native renderer, and to vk_<name> otherwise. A function the native renderer does not have (a weak
  nr_* left undefined) returns zero there: stats and timings read as none.
- Names: mtl_X -> nr_X, nvn_vk_X -> nr_X, nvn_fgr_X -> nr_fgr_X, golden_be_X -> nr_golden_X.
The prototypes come from the engine's own definitions (nvn_vk.c and the files it includes from dm/gfx/nvn), so the selector cannot drift from them; the compiler
checks the nr_* declarations against dm/gfx/native/nr.h when it exists.
The names: every backend function the rest of the Android app takes from nvn_vk.o (llvm-nm, 2026-11-29, Shield), and mtl_init (golden_play's; the app never calls
it: the engine starts itself in its entry points, so the native renderer must as well). The engine's data (g_nvn_*, g_st_*) and its dm_*
helpers stay the engine's: they are not dispatched.
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
NVN = os.path.normpath(os.path.join(HERE, '..', 'nvn'))

NAMES = '''
golden_be_finish golden_be_frame_begin golden_be_frame_end golden_be_globals golden_be_pool_of golden_be_pools golden_be_read_moved golden_be_shader golden_be_shot
golden_be_sreg_get golden_be_sreg_n golden_be_state_ops golden_be_treg_get golden_be_treg_n
mtl_addr mtl_alias_drop_pool mtl_alloc_stats mtl_args_stats mtl_bw mtl_create_ns mtl_create_stats mtl_display_hz mtl_drain mtl_drawable_ns_take mtl_ds_omit mtl_exec
mtl_exec_rest mtl_finish mtl_fps_target mtl_gpu_ms mtl_gpu_span mtl_has_window mtl_last_fence mtl_link_active mtl_link_wait_tick mtl_pkg_miss mtl_pkg_stats mtl_pool_add
mtl_pool_add_ex mtl_pool_del mtl_pool_flags mtl_present mtl_present_qos mtl_present_wait mtl_presented_time mtl_prog_release mtl_read_texels mtl_reg_samp mtl_reg_tex
mtl_set_depth_zero mtl_set_frame mtl_set_origin_lower_left mtl_set_tex_pool_n mtl_shader_seen mtl_stats mtl_sub_begin mtl_sub_commit mtl_sub_index mtl_tex_cpu_written
mtl_tex_init mtl_init mtl_tex_preupload mtl_tex_release mtl_ub_present mtl_udc_saved_bytes mtl_upload_bytes mtl_upload_gpu_ns_take mtl_upload_ns_take mtl_use_stats mtl_wait
mtl_xv_window_tex
nvn_fgr_arm_series
nvn_vk_cache_save nvn_vk_crumbs_dump nvn_vk_device_mb nvn_vk_early_init nvn_vk_fg_gpu_ms nvn_vk_framegen_note nvn_vk_gpu_name nvn_vk_heap_alive nvn_vk_prewarm_progress
nvn_vk_quirk_default nvn_vk_quirk_note nvn_vk_window_term
'''.split()

# what the parameter and return types need (the headers nvn_vk.c itself takes them from)
INCLUDES = ['<stdint.h>', '<stddef.h>', '<string.h>', '<stdlib.h>', '"nvn_mtl.h"', '"nvn_obj.h"', '"golden_rec.h"']

def nr_name(n):
    for a, b in (('golden_be_', 'nr_golden_'), ('mtl_', 'nr_'), ('nvn_vk_', 'nr_'), ('nvn_fgr_', 'nr_fgr_')):
        if n.startswith(a): return b + n[len(a):]
    raise ValueError(n)

def strip_comments(s):
    s = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), s, flags=re.S)
    return re.sub(r'//[^\n]*', '', s)

def sources():
    """nvn_vk.c and every file of dm/gfx/nvn it includes (recursively), as one text"""
    seen, out = set(), []
    def add(path):
        if path in seen or not os.path.exists(path): return
        seen.add(path); t = open(path, encoding='utf-8', errors='replace').read(); out.append(strip_comments(t))
        for inc in re.findall(r'^\s*#\s*include\s+"([^"]+)"', t, flags=re.M): add(os.path.normpath(os.path.join(os.path.dirname(path), inc)))
    add(os.path.join(NVN, 'nvn_vk.c'))
    return '\n'.join(out)

def balanced(s, i):
    """s[i] == '(': the index after its closing ')'"""
    d = 0
    for j in range(i, len(s)):
        if s[j] == '(': d += 1
        elif s[j] == ')':
            d -= 1
            if not d: return j + 1
    raise ValueError('unbalanced')

def split_args(a):
    out, d, cur = [], 0, ''
    for ch in a:
        if ch in '([': d += 1
        elif ch in ')]': d -= 1
        if ch == ',' and not d: out.append(cur.strip()); cur = ''
        else: cur += ch
    if cur.strip(): out.append(cur.strip())
    return out

def arg_name(a):
    m = re.search(r'\(\s*\*\s*(\w+)\s*\)', a)   # function pointer
    if m: return m.group(1)
    m = re.search(r'(\w+)\s*(\[[^\]]*\]\s*)*$', a)
    return m.group(1)

def find_def(src, name):
    """(return type, parameter list text) of the definition of name"""
    for m in re.finditer(r'(^|[;}\n])([ \t]*)([A-Za-z_][\w \t\*]*?[\s\*])' + name + r'\s*\(', src):
        ret = m.group(3).strip()
        if re.search(r'\bstatic\b', ret) or re.search(r'\b(return|else|if|while|for)\b', ret): continue
        p0 = m.end() - 1; p1 = balanced(src, p0); rest = src[p1:p1 + 200].lstrip()
        rest = re.sub(r'^__attribute__\s*\(\(.*?\)\)\s*', '', rest, flags=re.S)
        if not rest.startswith('{'): continue
        ret = re.sub(r'\b(extern|inline|__attribute__\s*\(\(.*?\)\))\b', '', ret).strip()
        return ret, src[p0 + 1:p1 - 1].strip()
    return None

def main():
    src = sources(); fns = []
    for n in NAMES:
        d = find_def(src, n)
        if not d: print(f'gen_select: {n} is not defined by this engine (nvn_vk.c and what it includes): left out'); continue   # (Arceus / Paldea: mtl_pool_add_ex)
        ret, args = d; al = [] if args in ('', 'void') else split_args(args)
        if any(a == '...' for a in al): sys.exit(f'gen_select: {n} takes varargs: cannot forward')
        fns.append((n, ret, args or 'void', [arg_name(a) for a in al]))
    hdr = ['// GENERATED by gen_select.py: edit that, not this. Force-included into nvn_vk.c only: its backend functions become vk_<name> (rsel_select.c picks)',
           '#pragma once'] + [f'#define {n} vk_{n}' for n, *_ in fns]
    open(os.path.join(HERE, 'rsel_vk_rename.h'), 'w', newline='\n').write('\n'.join(hdr) + '\n')
    c = ['// GENERATED by gen_select.py: edit that, not this. The renderer selector: DM_RENDERER=native -> the native renderer (nr_*), else the NVN->Vulkan engine.',
         '#include <stdio.h>'] + [f'#include {i}' for i in INCLUDES] + [
         '#if __has_include("nr.h")', '#include "nr.h"   // (dm/gfx/native: the compiler checks the weak declarations below against it)', '#endif',
         '', 'int rsel_native(void) {   // 1: the native renderer draws (decided once, at the first backend call: env.txt is read before the engine starts)',
         '    static int v = -1;',
         '    if (v < 0) { extern void nr_init(void) __attribute__((weak)); const char *e = getenv("DM_RENDERER");',
         '        v = e && !strcmp(e, "native") && nr_init;',
         '        if (e && !strcmp(e, "native") && !nr_init) fprintf(stderr, "[rsel] DM_RENDERER=native, but this build has no native renderer: the NVN->Vulkan engine draws\\n");',
         '        else if (v) fprintf(stderr, "[rsel] the native renderer draws (DM_RENDERER=native)\\n"); }',
         '    return v;', '}', '']
    for n, ret, args, names in fns:
        nr, call = nr_name(n), ', '.join(names); void = ret == 'void'
        c.append(f'{ret} vk_{n}({args});')
        c.append(f'{ret} {nr}({args}) __attribute__((weak));')
        z = '' if void else f'{{ {ret} z; memset(&z, 0, sizeof z); return z; }}'
        c.append(f'{ret} {n}({args}) {{')
        if void: c.append(f'    if (rsel_native()) {{ if ({nr}) {nr}({call}); return; }}\n    vk_{n}({call});')
        else: c.append(f'    if (rsel_native()) {{ if ({nr}) return {nr}({call}); {z} }}\n    return vk_{n}({call});')
        c.append('}')
    open(os.path.join(HERE, 'rsel_select.c'), 'w', newline='\n').write('\n'.join(c) + '\n')
    # rsel_native_only.c: the same plain names for a build without the engine (Makefile.host NATIVE_ONLY=1): each goes straight to its nr_* function, or
    #   returns zero when the native renderer has none. The prototypes are written out here, so the file stays valid once nvn_vk.c is gone.
    o = ['// GENERATED by gen_select.py: edit that, not this. The plain backend names for a build without the NVN->Vulkan engine (NATIVE_ONLY=1): the native renderer',
         '// (nr_*) answers each; a name it does not have (a weak nr_* left undefined) returns zero.',
         '#include <stdio.h>'] + [f'#include {i}' for i in INCLUDES] + [
         '#if __has_include("nr.h")', '#include "nr.h"', '#endif', '',
         'int rsel_native(void) { return 1; }   // (the only renderer this build has)', '']
    for n, ret, args, names in fns:
        nr, call = nr_name(n), ', '.join(names); void = ret == 'void'
        o.append(f'{ret} {nr}({args}) __attribute__((weak));')
        if void: o.append(f'{ret} {n}({args}) {{ if ({nr}) {nr}({call}); }}')
        else: o.append(f'{ret} {n}({args}) {{ if ({nr}) return {nr}({call}); {{ {ret} z; memset(&z, 0, sizeof z); return z; }} }}')
    open(os.path.join(HERE, 'rsel_native_only.c'), 'w', newline='\n').write('\n'.join(o) + '\n')
    print(f'gen_select: {len(fns)} functions')

if __name__ == '__main__':
    main()
