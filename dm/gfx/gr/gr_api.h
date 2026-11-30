// The game renderer: the host versions of the game's graphics functions (gr_api.c), as the hook table names them
#pragma once
#include "gr.h"

typedef struct gr_range gr_range;
void gr_buffer_range(const void *buf, gr_range *out);
void gr_cmd_begin(uint8_t *o);
void gr_cmd_end(uint8_t *o);
void gr_draw_indexed(void *o, uint32_t prim, uint32_t itype, const gr_range *ib, int32_t count, int32_t base_vertex);
void gr_draw_indexed_instanced(void *o, uint32_t prim, uint32_t itype, const gr_range *ib, int32_t count, int32_t base_vertex, int32_t instances, int32_t base_instance);
void gr_bind_vertex_layout(void *o, const uint8_t *st);
void gr_bind_vertex_buffer(void *o, int32_t index, const gr_range *r, uint64_t stride, uint64_t size);
void gr_barrier(void *o, uint32_t bits);
void gr_cmd_call(void *o, const uint8_t *other);
void gr_set_pool(void *o, const uint8_t *pool);
void gr_bind_uniform_buffer(void *o, int32_t slot, uint32_t stage, const gr_range *const *r);
