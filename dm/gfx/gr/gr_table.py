#!/usr/bin/env python3
"""The game renderer's hook table (DM_GR=1): which of Sword and Shield 1.3.2's graphics functions go to which host function.

  python3 dm/gfx/gr/gr_table.py <shield main .orig.bin> <sword main .orig.bin> <arceus 1.1.1 main ELF> <scarlet 4.0.0 main.bin>      writes gr_hooks.inc next to this file
  (generated: edit HOOKS here, not it. The Arceus ELF: D:/Decomp data/arceus_re_full/arceus_main.elf, where main+X sits at file offset X + 0x2000; Scarlet's main.bin:
  D:/Moved-from-C/nxnative-work/scarlet/main.bin, the decompressed image, main+X at file offset X. Violet 4.0.0's main is the same program: its words are the same)

Each entry: the Shield 1.3.2 main offset, Sword's shift from it (checked here: the same words must sit there), the check the loader compares at load (dm/host/loader.c
gr_words_check: FNV-1a over the first 8 instructions with the immediates of B / BL / ADRP / ADR masked out), and the host function (dm/gfx/gr).
"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))

# (host function, Shield main offset, Sword shift). The block main+0x189c000.. (Nintendo's nn::gfx 7.3.2: its NVN backend) is 0x90 earlier in Sword
G = -0x90
# Stage 1 (DM_GR=1): copies that call NVN as the game did (proved the seam on the S25+, 2026-11-30)
HOOKS1 = [
    ('gr_buffer_range',           0x189c8e0, G),
    ('gr_cmd_begin',              0x189cbf0, G),
    ('gr_cmd_end',                0x189cc50, G),
    ('gr_draw_indexed',           0x189cd70, G),
    ('gr_draw_indexed_instanced', 0x189cdf0, G),
    ('gr_bind_vertex_layout',     0x189d120, G),
    ('gr_bind_vertex_buffer',     0x189d290, G),
    ('gr_barrier',                0x189def0, G),
    ('gr_cmd_call',               0x189df70, G),
    ('gr_set_pool',               0x189dfb0, G),
    ('gr_bind_uniform_buffer',    0x189e1b0, G),
]
# Stage 2 (DM_GR=2): nn::gfx command recording into gr's own lists, executed in Vulkan by gr_exec (gr_rec.c); no NVN
HOOKS2 = [
    ('grl_add_memory',               0x189cb80, G), ('grl_add_memory',             0x189cba0, G),
    ('grl_finalize',                 0x189cb20, G),
    ('grl_begin',                    0x189cbf0, G), ('grl_end',                    0x189cc50, G),
    ('grl_dispatch',                 0x189cc90, G),
    ('grl_draw',                     0x189ccb0, G), ('grl_draw_instanced',         0x189cd00, G),
    ('grl_draw_indexed',             0x189cd70, G), ('grl_draw_indexed_instanced', 0x189cdf0, G),
    ('grl_set_rasterizer',           0x189ce90, G), ('grl_set_blend',              0x189cf90, G),
    ('grl_set_depth_stencil',        0x189d040, G), ('grl_set_vertex_state',       0x189d120, G),
    ('grl_set_shader',               0x189d180, G), ('grl_set_render_targets',     0x189d1e0, G),
    ('grl_set_vertex_buffer',        0x189d290, G), ('grl_set_viewport_scissor',   0x189d2e0, G),
    ('grl_copy_buffer',              0x189d3f0, G),
    ('grl_clear_color',              0x189dba0, G), ('grl_clear_depth_stencil',    0x189ddb0, G),
    ('grl_resolve',                  0x189ded0, G),
    ('grl_flush_memory',             0x189def0, G), ('grl_invalidate_memory',      0x189df20, G),
    ('grl_call',                     0x189df70, G), ('grl_set_pool',               0x189dfb0, G),
    ('grl_write_timestamp',          0x189e000, G), ('grl_set_line_width',         0x189e040, G),
    ('grl_set_viewports',            0x189e060, G), ('grl_set_scissors',           0x189e130, G),
    ('grl_set_constant_buffer_desc', 0x189e1b0, G), ('grl_set_texture',            0x189e210, G),
    ('grl_set_texel_fetch',          0x189e290, G), ('grl_set_constant_buffer',    0x189e310, G),
    ('grl_set_storage_buffer',       0x189e380, G),
    ('grl_execute',                  0x18a2c20, G),
    ('grl_copy_image',               0x189d470, G), ('grl_buffer_to_image',        0x189d600, G),
    ('grl_image_to_buffer',          0x189d7e0, G), ('grl_blit',                   0x189d9c0, G),
]
# Silicon Studio's SiGfx (main+0x4f7000..0x562000, the same offsets in Sword): host code for both stages (gr_api_sigfx.c)
SIG = [
    ('sig_begin', 0x53bc30, 0), ('sig_end', 0x53be50, 0), ('sig_cl_end_recording', 0x53a840, 0), ('sig_cl_add_memory', 0x53a7a0, 0),
    ('sig_begin_pass', 0x53bef0, 0), ('sig_flush', 0x53c3f0, 0), ('sig_flush_override', 0x53f880, 0), ('sig_texture_handles', 0x53ff20, 0),
    ('sig_draw', 0x540130, 0), ('sig_draw_indexed', 0x540270, 0), ('sig_draw_indexed_indirect', 0x5403d0, 0), ('sig_dispatch', 0x540470, 0),
    ('sig_marker', 0x540670, 0), ('sig_query_begin', 0x5408f0, 0), ('sig_query_end', 0x540940, 0), ('sig_clear_textures', 0x541f10, 0),
    ('sig_set_texture_pool', 0x541eb0, 0), ('sig_set_sampler_pool', 0x541ed0, 0), ('sig_pool_set_texture', 0x552140, 0), ('sig_pool_set_sampler', 0x552900, 0),
    ('sig_copy_resource', 0x540eb0, 0), ('sig_buffer_flush', 0x5389c0, 0),
    ('sig_queue_submit', 0x54e3e0, 0), ('sig_queue_fence', 0x54e550, 0), ('sig_queue_wait', 0x54e5d0, 0),
    ('sig_queue_finalize', 0x54dbe0, 0), ('sig_queue_syncs', 0x54e120, 0), ('sig_queue_init', 0x54dee0, 0),
    ('sig_cl_finalize', 0x539cf0, 0), ('sig_cl_init', 0x53a0b0, 0), ('sig_cl_memory_callback', 0x53a3c0, 0),
    ('sig_cc_dtor', 0x54d550, 0), ('sig_cc_delete', 0x54d630, 0), ('sig_cc_init', 0x54d710, 0),
]
HOOKS = [h + (1,) for h in HOOKS1 + SIG] + [h + (2,) for h in HOOKS2 + SIG]
# Legends: Arceus 1.1.1, stage 1 (DM_GR=1): copies of Game Freak's own NVN renderer that call NVN as the game did (gr_api_arc.c). (host function, main offset)
ARC1 = [
    ('arc_bind_uniform_buffer', 0x2a9cd4c),
    ('arc_draw',                0x2aaa8b0),
    ('arc_bind_storage_buffer', 0x2a9ce4c),   # (these three record gr's commands themselves when the buffer records into gr: one function for both stages)
    ('arc_bind_texture',        0x2a9cf4c),
    ('arc_bind_image',          0x2a9d08c),
    ('arc_pass_begin',          0x2ab0408),
    ('arc_pass_clear',          0x2ab06f0),
    ('arc_material_draw',       0x2aaa398),
    ('arc_tf_draw',             0x2aaa488),
    ('arc_vertex',              0x2ab91c0),
    ('arc2_set_render_targets', 0x2ab04cc),
    ('arc2_state',              0x2ab8290),
    ('arc2_state_default',      0x2ab8c1c),
    ('arc2_copy',               0x2aa4fc0),
    ('arc2_copy_texture',       0x2a9d180),
    ('arc2_bake',               0x2aac564),
    ('arc2_call',               0x2aac990),
    ('arc2_pass',               0x2abda10),
    ('arc2_device_init',        0x2a8c2a8),
    ('arc2_add_command_memory', 0x2a9f690),
    ('arc2_add_control_memory', 0x2a9faf0),
    ('arc2_fence_acquire',      0x2aa2d6c),
    ('arc3_cb_create',          0x2a9e938),
    ('arc3_cb_delete',          0x2aa0084),
    ('arc3_window_init',        0x2a7e270),
    ('arc3_present',            0x2a7e6c0),
    ('arc3_device_finalize',    0x2a8c6c0),
    ('arc3_queue_init',         0x2a9c10c),
    ('arc3_queue_finalize',     0x2a9c7b4),
    ('arc3_sync_create',        0x2a9d2b4),
    ('arc3_sync_map_destroy',   0x2a9dd50),
    ('arc3_submit',             0x2ac2460),
    ('arc3_device_teardown',    0x2a7cd2c),
    ('arc3_present_setup',      0x2aa24c4),
    ('arc3_gfx_dispatch',       0x7774a8),
    ('arc3_gfx_draw',           0x7774bc),
    ('arc3_gfx_draw_instanced', 0x77750c),
    ('arc3_gfx_draw_indexed',   0x777574),
    ('arc3_gfx_draw_indexed_instanced', 0x7775f4),
    ('arc3_gfx_set_rasterizer', 0x77768c),
    ('arc3_gfx_set_blend',      0x777788),
    ('arc3_gfx_set_depth_stencil', 0x77782c),
    ('arc3_gfx_set_vertex_state', 0x777904),
    ('arc3_gfx_set_shader',     0x777958),
    ('arc3_gfx_set_render_targets', 0x7779b0),
    ('arc3_gfx_set_vertex_buffer', 0x777a64),
    ('arc3_gfx_set_viewport_scissor', 0x777ab4),
    ('arc3_gfx_copy_image',     0x777bbc),
    ('arc3_gfx_clear_color',    0x777d98),
    ('arc3_gfx_clear_depth_stencil', 0x777fa4),
    ('arc3_gfx_resolve',        0x7780c0),
    ('arc3_gfx_flush_memory',   0x7780e0),
    ('arc3_gfx_invalidate_memory', 0x778108),
    ('arc3_gfx_set_line_width', 0x77814c),
    ('arc3_gfx_set_viewports',  0x778160),
    ('arc3_gfx_set_scissors',   0x778230),
    ('arc3_gfx_set_texture',    0x7782ac),
    ('arc3_gfx_set_constant_buffer', 0x778324),
    ('arc3_gfx_set_storage_buffer', 0x778390),
    ('arc3_gfx_screen_copy',    0x131ee4),
    ('arc3_gfx_alpha_draw_setup', 0x14138c),
    ('arc3_gfx_alpha_blend',    0x1418b0),
]
# stage 2 (DM_GR=2): the same functions recording gr's own commands (each command buffer records into a gr list then: gr_rec.c gr_nvn_begin)
ARC2 = [
    ('arcl_bind_uniform_buffer', 0x2a9cd4c),
    ('arcl_draw',                0x2aaa8b0),
    ('arc_bind_storage_buffer',  0x2a9ce4c),
    ('arc_bind_texture',         0x2a9cf4c),
    ('arc_bind_image',           0x2a9d08c),
    ('arc_pass_begin',           0x2ab0408),
    ('arc_pass_clear',           0x2ab06f0),
    ('arc_material_draw',        0x2aaa398),
    ('arc_tf_draw',              0x2aaa488),
    ('arc_vertex',               0x2ab91c0),
    ('arc2_set_render_targets',  0x2ab04cc),
    ('arc2_state',               0x2ab8290),
    ('arc2_state_default',       0x2ab8c1c),
    ('arc2_copy',                0x2aa4fc0),
    ('arc2_copy_texture',        0x2a9d180),
    ('arc2_bake',                0x2aac564),
    ('arc2_call',                0x2aac990),
    ('arc2_pass',                0x2abda10),
    ('arc2_device_init',         0x2a8c2a8),
    ('arc2_add_command_memory',  0x2a9f690),
    ('arc2_add_control_memory',  0x2a9faf0),
    ('arc2_fence_acquire',       0x2aa2d6c),
    ('arc3_cb_create',           0x2a9e938),
    ('arc3_cb_delete',           0x2aa0084),
    ('arc3_window_init',         0x2a7e270),
    ('arc3_present',             0x2a7e6c0),
    ('arc3_device_finalize',     0x2a8c6c0),
    ('arc3_queue_init',          0x2a9c10c),
    ('arc3_queue_finalize',      0x2a9c7b4),
    ('arc3_sync_create',         0x2a9d2b4),
    ('arc3_sync_map_destroy',    0x2a9dd50),
    ('arc3_submit',              0x2ac2460),
    ('arc3_device_teardown',     0x2a7cd2c),
    ('arc3_present_setup',       0x2aa24c4),
    ('arc3_gfx_dispatch',        0x7774a8),
    ('arc3_gfx_draw',            0x7774bc),
    ('arc3_gfx_draw_instanced',  0x77750c),
    ('arc3_gfx_draw_indexed',    0x777574),
    ('arc3_gfx_draw_indexed_instanced', 0x7775f4),
    ('arc3_gfx_set_rasterizer',  0x77768c),
    ('arc3_gfx_set_blend',       0x777788),
    ('arc3_gfx_set_depth_stencil', 0x77782c),
    ('arc3_gfx_set_vertex_state', 0x777904),
    ('arc3_gfx_set_shader',      0x777958),
    ('arc3_gfx_set_render_targets', 0x7779b0),
    ('arc3_gfx_set_vertex_buffer', 0x777a64),
    ('arc3_gfx_set_viewport_scissor', 0x777ab4),
    ('arc3_gfx_copy_image',      0x777bbc),
    ('arc3_gfx_clear_color',     0x777d98),
    ('arc3_gfx_clear_depth_stencil', 0x777fa4),
    ('arc3_gfx_resolve',         0x7780c0),
    ('arc3_gfx_flush_memory',    0x7780e0),
    ('arc3_gfx_invalidate_memory', 0x778108),
    ('arc3_gfx_set_line_width',  0x77814c),
    ('arc3_gfx_set_viewports',   0x778160),
    ('arc3_gfx_set_scissors',    0x778230),
    ('arc3_gfx_set_texture',     0x7782ac),
    ('arc3_gfx_set_constant_buffer', 0x778324),
    ('arc3_gfx_set_storage_buffer', 0x778390),
    ('arc3_gfx_screen_copy',     0x131ee4),
    ('arc3_gfx_alpha_draw_setup', 0x14138c),
    ('arc3_gfx_alpha_blend',     0x1418b0),
]
ARC_FILE_D = 0x2000
ARC_LEAVES = {0x7780e0, 0x778108}   # (MOV-first leaves, checked by hand: whole functions, entered only at their start)
# leaf functions with no prologue, checked by hand (whole functions entered only by BL at their start)
PAL_LEAVES = {0x7f110c, 0xc8d070, 0x7f0940, 0x7f0960, 0x264c798}
# Scarlet / Violet 4.0.0: nn::gfx 13.3.13's CommandBufferImpl<NvnApi> methods (gr_api_pal.c); one function for both stages (gr's commands when the command buffer records into gr)
PAL = [
    ('pal_dispatch',               0x7f09b4),
    ('pal_draw',                   0xc8d0f0),
    ('pal_draw_instanced',         0x7f09c8),
    ('pal_draw_indexed',           0x7f0a30),
    ('pal_draw_indexed_instanced', 0x7f0ab0),
    ('pal_set_vertex_buffer',      0x7f0b9c),
    ('pal_set_constant_buffer',    0x7f1150),
    ('pal_set_storage_buffer',     0x7f11bc),
    ('pal_set_texture',            0xb5afc0),
    ('pal_set_shader',             0xc8d140),
    ('pal_set_vertex_state',       0x7f0b48),
    ('pal_set_scissors',           0xb6cf4c),
    ('pal_set_viewports',          0xb6d064),
    ('pal_set_viewport_scissor',   0xc8d198),
    ('pal_set_rasterizer',         0xb6d118),
    ('pal_set_blend',              0xb5b260),
    ('pal_set_depth_stencil',      0xb5b0c4),
    ('palg_copy_screen',           0x7966f8),   # (gr_api_pal_gfx.c: the rest of nn::gfx 13.3.13's command buffer and the queue)
    ('palg_copy_image',            0x7f0bec),
    ('palg_blend_alpha_cb',        0x7a57b0),
    ('palg_blend_alpha',           0x7a5cd4),
    ('palg_clear_color',           0x7f0dc8),
    ('palg_clear_depth_stencil',   0x7f0fd0),
    ('palg_downsample',            0x7f10ec),
    ('palg_barrier',               0x7f110c),
    ('palg_barrier_order',         0xc8d070),
    ('palg_set_line_width',        0xc8d098),
    ('palg_set_render_targets',    0xb6cfb4),
    ('palg_queue_create',          0xbcd35c),
    ('palg_queue_init',            0xbcd600),
    ('palg_queue_finalize',        0xbdf7a4),
    ('palg_queue_submit',          0xcd1a74),
    ('palg_queue_fence',           0xcd1c54),
    ('palg_present',               0xcd268c),
    ('paleg_bake',                     0xb4fa44),
    ('paleg_state',                    0xb51134),
    ('paleg_blend_color',              0xb51b1c),
    ('paleg_bind_blend',               0xb51cd4),
    ('paleg_bind_polygon',             0xb52430),
    ('paleg_bind_depth_stencil',       0xb52644),
    ('paleg_bind_channel_mask',        0xb52858),
    ('paleg_bind_multisample',         0xb52a6c),
    ('paleg_state_defaults',           0xb56860),
    ('paleg_tf_draw',                  0xb52e20),
    ('paleg_set_render_targets',       0xb53978),
    ('paleg_copy_tex_tex',             0xb56998),
    ('paleg_copy_buf_tex',             0xb59578),
    ('paleg_copy_tex_buf',             0xb59da4),
    ('paleg_copy_buf_buf',             0xb5a30c),
    ('paleg_counter_end',              0xb59a3c),
    ('paleg_counter_begin',            0xb59ac8),
    ('paleg_reset_counter',            0xb59b6c),
    ('paleg_draw_tf',                  0xb59d54),
    ('paleg_multi_arrays_ind_count',   0xb5a258),
    ('paleg_multi_elements_ind_count', 0xb5a3d8),
    ('paleg_draw_arrays_ind',          0x260b0c4),
    ('paleg_frame_begin',              0xb6035c),
    ('paleg_call_material',            0xb60930),
    ('paleg_bind_tex_list',            0xb60b48),
    ('paleg_material_pass',            0xb64f10),
    ('paleg_add_command_memory',       0xb50980),
    ('paleg_add_control_memory',       0xb50d00),
    ('paleg_cb_create',                0xb53d38),
    ('palh_device_setup', 0xbcb644),
    ('palh_frame_begin', 0xbcbec8),
    ('palh_sync_create', 0xbcc1c0),
    ('palh_window_init', 0xbcca8c),
    ('palh_device_fini', 0x264c70c),
    ('palh_window_fini', 0x264c798),
    ('palh_sync_delete', 0x2654328),
    ('palh_event_delete', 0x26545a8),
    ('palh_pool_label', 0x7eff70),
    ('palh_buffer_label', 0x7eff90),
    ('palh_sampler_label', 0x7effb0),
    ('palh_buffer_alignment', 0x7f06f0),
    ('palh_buffer_init', 0x7f0810),
    ('palh_buffer_fini', 0x7f08f0),
    ('palh_buffer_map', 0x7f0928),
    ('palh_buffer_flush', 0x7f0940),
    ('palh_buffer_invalidate', 0x7f0960),
    ('palh_buffer_address', 0x7f0980),
    ('palh_pool_map', 0x7f1228),
    ('palh_device_caps', 0x7f1400),
    ('palh_pool_builder', 0x7f16b4),
    ('palh_tex_builder', 0x7f1714),
    ('palh_sampler_builder', 0x7f1978),
    ('palh_sampler_init', 0x7f1bd8),
    ('palh_sampler_fini', 0x7f1c84),
    ('palh_vertex_state_init', 0x7f21fc),
    ('palh_tex_alignment', 0x7f26fc),
    ('palh_tex_size', 0x7f2758),
    ('palh_color_view_init', 0x7f27e0),
    ('palh_depth_view_init', 0x7f28e0),
    ('palh_view_set_format', 0x7f29a4),
    ('palh_pool_init', 0xcdef7c),
    ('palh_tex_init', 0xcdf110),
    ('palh_view_init', 0xcdf1e0),
    ('palh_pool_fini', 0xd5c07c),
    ('palh_tex_fini', 0xd5c0b4),
    ('palh_noise_texture_init', 0x7d9900),
    ('palh_scratch_size', 0xda1c84),
    ('palh_shader_memory', 0xda2920),
    ('palh_raster_init', 0xeacacc),
    ('palh_blend_init', 0xead338),
    ('palh_ds_init', 0x135b6a4),
    ('palh_tex_pool_info', 0x158773c),
    ('palh_smp_pool_info', 0x1587960),
    ('palh_program_fini', 0x261ab74),
    ('palf_downsamples', 0xb60fc4),
    ('palf_timer_read', 0xb59b80),
    ('palf_buffer_map', 0xbcbb30),
    ('palf_device_initialize', 0xbcb5e4),
    ('palf_device_create', 0xbcb51c),
    ('palf_device_limits', 0xbcc290),
    ('palf_upload_e70', 0x262d830),
    ('palf_upload_390', 0x262d8e4),
    ('palf_upload_330', 0x262d998),
    ('palf_upload_220', 0x262da4c),
    ('palf_upload_120', 0x262de60),
    ('palf_upload_80', 0x262df10),
    ('palf_upload_440', 0x262dfc4),
    ('palf_upload_6a0', 0x262e078),
    ('palf_upload_40a', 0x262e12c),
    ('palf_upload_10', 0x26313fc),
    ('palf_upload_4000', 0x2638824),
    ('palf_upload_8000', 0x26388d8),
    ('palf_upload_50', 0x2638e48),
    ('palf_upload_70a', 0x2638efc),
    ('palf_upload_40b', 0x263aa30),
    ('palf_upload_70b', 0x263aae4),
    ('palf_upload_40c', 0x263adf0),
    ('palf_upload_60', 0x263afe4),
    ('palf_upload_arr16a', 0x262dc14),
    ('palf_upload_arr16b', 0x262ddc4),
    ('palf_upload_arr64', 0x2633730),
    ('palf_upload_fn', 0x26173e0),
    ('palf_upload_u16x6', 0x261761c),
    ('palf_upload_matrices', 0x2629ba8),
    ('palf_upload_skin', 0x2629100),
    ('palf_pool_destroy', 0x264c888),
    ('palf_sampler_pool_finalize', 0x2650948),
    ('palf_texture_pool_finalize', 0x265095c),
    ('palf_sampler_finalize', 0x2653d94),
    ('palx_polygon_state',       0xb54a28),
    ('palx_multisample_state',   0xb553f0),
    ('palx_color_state',         0xb55d98),
    ('palx_depth_stencil_state', 0xb56c7c),
    ('palx_channel_mask_state',  0xb58538),
    ('palx_view_constants',      0x2629848),
    ('paleg_cb_nodes_free',            0x2652b60),
    ('pale_draw',                  0xb51ef8),   # (Game Freak's engine renderer, the descendant of Legends: Arceus's: its draw executor)
    ('pale_bind_ubos',             0xb507dc),
    ('pale_bind_ssbo',             0xb537f0),
    ('pale_bind_textures',         0xb50644),
    ('pale_bind_texture',          0xb60e30),
    ('pale_bind_image',            0xb578d0),
    ('pale_vertex',                0xb51920),
    ('pale_pass_begin',            0xb515a4),
    ('pale_pass_clear',            0xb53564),
]

def check(b, off):
    h = 2166136261
    for i in range(8):
        w = int.from_bytes(b[off + 4 * i:off + 4 * i + 4], 'little')
        if (w & 0x7c000000) == 0x14000000: w &= 0xfc000000
        elif (w & 0x1f000000) == 0x10000000: w &= 0x9f00001f
        for k in range(4): h = ((h ^ ((w >> (8 * k)) & 0xff)) * 16777619) & 0xffffffff
    return h

def main():
    sh, sw, ar, sv = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read(), open(sys.argv[3], 'rb').read(), open(sys.argv[4], 'rb').read()
    out, bad = [], 0
    for fn, off, d, mode in HOOKS:
        c = check(sh, off)
        if check(sw, off + d) != c: print('Sword differs at main+%#x%+#x (%s)' % (off, d, fn)); bad += 1
        out.append('    { %d, 1, { %#x, %d, %#010x, (void *)%s, "%s" } },' % (mode, off, d, c, fn, fn))
    for fn, off, mode in [h + (1,) for h in ARC1] + [h + (2,) for h in ARC2]:
        w0 = int.from_bytes(ar[off + ARC_FILE_D:off + ARC_FILE_D + 4], 'little')
        if (w0 & 0xffc00000) != 0xa9800000 and (w0 & 0xffe00fe0) not in (0xf8000fe0, 0xfc000fe0) and (w0 & 0xff8003ff) != 0xd10003ff \
                and (w0 & 0x9f000000) != 0x90000000 and off not in ARC_LEAVES:
            print('Arceus main+%#x (%s) does not start with a prologue (STP / STR pre-index, SUB SP): wrong file?' % (off, fn)); bad += 1
        out.append('    { %d, 3, { %#x, 0, %#010x, (void *)%s, "%s" } },' % (mode, off, check(ar, off + ARC_FILE_D), fn, fn))
    for fn, off, mode in [h + (1,) for h in PAL] + [h + (2,) for h in PAL]:
        if len(sv) != 0x47d3000: print('the Scarlet main.bin is not the decompressed 4.0.0 image'); bad += 1; break
        # (a function's start: a prologue (STP / STR pre-index, SUB SP) or a leaf's ADRP, right after a RET / B / BR / BL; Ghidra addresses are main + 0x100000: not these)
        w0 = int.from_bytes(sv[off:off + 4], 'little'); wp = int.from_bytes(sv[off - 4:off], 'little')
        start = (w0 & 0xffc00000) == 0xa9800000 or (w0 & 0xffe00fe0) in (0xf8000fe0, 0xfc000fe0) or (w0 & 0xff8003ff) == 0xd10003ff or (w0 & 0x9f000000) == 0x90000000             or off in PAL_LEAVES
        after = wp == 0xd65f03c0 or (wp & 0x7c000000) == 0x14000000 or (wp & 0xfffffc1f) == 0xd61f0000 or wp == 0
        if not (start and after): print('Scarlet main+%#x (%s) is not a function start: a Ghidra address?' % (off, fn)); bad += 1
        out.append('    { %d, 4, { %#x, 0, %#010x, (void *)%s, "%s" } },' % (mode, off, check(sv, off), fn, fn))
    seen = {}
    for e in out:   # (one host function per game function: two entries at one offset would patch it twice)
        m = re.search(r"\{ (\d), (\d), \{ (0x[0-9a-f]+),", e)
        if m and m.groups() in seen: print('two entries at main+%s (game %s, stage %s): %s and %s' % (m.group(3), m.group(2), m.group(1), seen[m.groups()], e.split('"')[1])); bad += 1
        elif m: seen[m.groups()] = e.split('"')[1]
    if bad: sys.exit('%d entries differ (Sword) or look wrong (Arceus): nothing written' % bad)
    open(os.path.join(HERE, 'gr_hooks.inc'), 'w', newline='\n').write('// generated by gr_table.py: do not edit\n' + '\n'.join(out) + '\n')
    print('gr_hooks.inc: %d hooks' % len(out))

if __name__ == '__main__':
    main()
