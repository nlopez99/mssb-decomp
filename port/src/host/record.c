// Records operations for the page, which plays them back once per frame. Vertices, indices and
// uniforms of a whole frame go to WebGL in one upload each, and draws that share all state
// become one draw.
#include "gpu.h"

#define VERTEX_BYTES 0x200000
#define INDICES 0x40000
#define UNIFORM_BYTES 0x80000
#define OP_WORDS 0x10000

// What one draw may need besides vertices and indices.
#define UNIFORMS_PER_DRAW 0x2000
#define OPS_PER_DRAW 0x100

static u8 vertices[VERTEX_BYTES] __attribute__((aligned(16)));
static u32 indices[INDICES + 16] __attribute__((aligned(16)));
static u8 uniforms[UNIFORM_BYTES] __attribute__((aligned(16)));
static u32 ops[OP_WORDS] __attribute__((aligned(16)));

static u32 vertex_bytes, index_count, uniform_bytes, op_count;
static u32 *draw;               // the last operation, if it was a draw
static u32 geometry_attributes, geometry_page = ~0u;
static u32 uniform_alignment = 256;

EXPORT("gpu_set_uniform_alignment") void gpu_set_uniform_alignment(u32 alignment) {
    uniform_alignment = max_u32(alignment, 16);
}

u32 vertex_stride(u32 attributes) {
    u32 textures = __builtin_popcount(attributes >> 8);
    u32 words = __builtin_popcount(attributes & (HAS_MATRIX | HAS_NORMAL | HAS_COLOR0 | HAS_COLOR1));
    return (attributes & HAS_CLIP ? 16 : 12) + 4 * words + (attributes & HAS_TANGENTS ? 8 : 0) + 8 * textures;
}

u32 *record_op(u32 op, u32 words) {
    u32 *out = ops + op_count;
    op_count += 1 + words;
    out[0] = op;
    draw = NULL;
    return out + 1;
}

void record_begin_frame(void) {
    vertex_bytes = index_count = uniform_bytes = op_count = 0;
    draw = NULL;
    geometry_page = ~0u;
    state_reset();
}

void record_flush(void) {
    if (op_count == 0) {
        return;
    }
    ops[op_count] = OP_END;
    gl_play(ops, vertices, vertex_bytes, indices, index_count * 4, uniforms, uniform_bytes);
    record_begin_frame();
}

Room record_reserve(u32 attributes, u32 vertex_count, u32 indices_needed) {
    u32 stride = vertex_stride(attributes);
    u32 base = (vertex_bytes + stride - 1) / stride;
    if ((base + vertex_count) * stride + 64 > VERTEX_BYTES || index_count + indices_needed > INDICES ||
        uniform_bytes + UNIFORMS_PER_DRAW > UNIFORM_BYTES || op_count + OPS_PER_DRAW > OP_WORDS) {
        record_flush();
        base = 0;
    }
    Room room = { vertices + base * stride, indices + index_count, base };
    return room;
}

static void draw_range(u32 page, u32 attributes, u32 first, u32 count) {
    if (geometry_page != page || geometry_attributes != attributes) {
        u32 *op = record_op(OP_GEOMETRY, 2);
        op[0] = geometry_page = page;
        op[1] = geometry_attributes = attributes;
    } else if (draw && draw[0] + draw[1] == first) {
        draw[1] += count;
        return;
    }
    u32 *op = record_op(OP_DRAW, 2);
    op[0] = first;
    op[1] = count;
    draw = op;
}

void record_triangles(u32 attributes, u32 vertex_count, u32 indices_used) {
    u32 stride = vertex_stride(attributes);
    vertex_bytes = ((vertex_bytes + stride - 1) / stride + vertex_count) * stride;
    if (indices_used != 0) {
        draw_range(0, attributes, index_count, indices_used);
        index_count += indices_used;
    }
}

void record_static(u32 page, u32 attributes, u32 first, u32 count) {
    draw_range(page, attributes, first, count);
}

f32 *record_uniforms(u32 block, u32 vectors) {
    u32 offset = (uniform_bytes + uniform_alignment - 1) / uniform_alignment * uniform_alignment;
    uniform_bytes = offset + vectors * 16;
    u32 *op = record_op(OP_UNIFORMS, 3);
    op[0] = block;
    op[1] = offset;
    op[2] = vectors * 16;
    return (f32 *)(uniforms + offset);
}
