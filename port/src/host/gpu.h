// The graphics processor. It reads the commands that the game's graphics library writes,
// keeps the console's registers, and records a list of operations that the page plays back
// with WebGL (port/web/renderer.js). See port/README.md#graphics.
#ifndef PORT_GPU_H
#define PORT_GPU_H

#include "host.h"

// ---- Registers ----

enum { ARRAY_POSITION, ARRAY_NORMAL, ARRAY_COLOR0, ARRAY_COLOR1, ARRAY_TEX0, ARRAY_INDEXED_A = 12, ARRAYS = 16 };

// What a register change invalidates.
enum {
    DIRTY_LAYOUT = 1 << 0,   // vertex format
    DIRTY_PIPELINE = 1 << 1, // shader
    DIRTY_RASTER = 1 << 2,   // blending, depth test, culling
    DIRTY_VIEW = 1 << 3,     // viewport, scissor
    DIRTY_TRANSFORM = 1 << 4,
    DIRTY_PALETTE = 1 << 5,
    DIRTY_LIGHTS = 1 << 6,
    DIRTY_TEXGEN = 1 << 7,
    DIRTY_TEV = 1 << 8,
    DIRTY_INDIRECT = 1 << 9,
    DIRTY_TEXTURES = 1 << 10,
    DIRTY_ALL = (1 << 11) - 1
};

// XF registers, as offsets from 0x1000.
enum {
    XF_CHANNELS = 0x09, XF_AMBIENT = 0x0A, XF_MATERIAL = 0x0C, XF_COLOR_CONTROL = 0x0E, XF_ALPHA_CONTROL = 0x10,
    XF_VIEWPORT = 0x1A, XF_PROJECTION = 0x20, XF_TEXGENS = 0x3F, XF_TEXGEN = 0x40, XF_POST = 0x50, XF_REGISTERS = 0x58
};

typedef struct Gpu {
    u32 dirty;
    u32 matrix_index[2];
    u32 vcd[2];
    u32 vat[8][3];
    u32 array_base[ARRAYS], array_stride[ARRAYS];
    f32 matrices[64][4]; // positions and texture coordinates
    f32 normals[32][3];
    f32 post[64][4];
    u32 lights[8][16];
    u32 xf[XF_REGISTERS];
    u32 bp[256];
    u32 bp_mask;
    u32 tev[4][2], konst[4][2]; // both share one set of register numbers
    f32 scale;                  // size of one console pixel in the frame buffer
    u32 frame;
    BOOL32 skip;                // a frame that nobody will see
    BOOL32 missed_copy;         // it made a copy that it may never make again
} Gpu;

extern Gpu gpu;

static inline f32 as_f32(u32 bits) {
    union { u32 u; f32 f; } value = { bits };
    return value.f;
}

static inline u32 bits(u32 value, u32 low, u32 count) {
    return (value >> low) & ((1u << count) - 1);
}

// ---- Changes to memory (written.c) ----

// Every 1 KB page of guest memory remembers when it was last written.
extern u32 write_clock;
u32 last_written(guest address, u32 size);
u32 hash_guest(guest address, u32 size);

// A piece of guest memory that something was made from.
typedef struct Source {
    guest address;
    u32 size;
    u32 clock; // write_clock when it was last known to be unchanged
    u32 hash;
    BOOL32 unreported; // the game changes it without telling
} Source;

void source_set(Source *source, guest address, u32 size);
// Also updates the source, so a changed one reads as unchanged the next time.
BOOL32 source_changed(Source *source);

// ---- Recording (record.c) ----

enum {
    OP_END, OP_PIPELINE, OP_RASTER, OP_VIEWPORT, OP_SCISSOR, OP_TEXTURE, OP_UNIFORMS, OP_GEOMETRY, OP_DRAW, OP_COPY,
    OP_CLEAR, OP_PRESENT, OP_CONVERT
};

// Uniform blocks, by binding point.
enum { BLOCK_TRANSFORM, BLOCK_PALETTE, BLOCK_LIGHTS, BLOCK_TEXGEN, BLOCK_TEV, BLOCK_INDIRECT, BLOCKS };

// Vertex attributes that a vertex buffer can have. Always in this order.
enum {
    HAS_CLIP = 1 << 0, // position in clip space (4 floats) instead of model space (3 floats)
    HAS_MATRIX = 1 << 1,
    HAS_NORMAL = 1 << 2,
    HAS_TANGENTS = 1 << 3,
    HAS_COLOR0 = 1 << 4,
    HAS_COLOR1 = 1 << 5,
    HAS_TEX0 = 1 << 8,
};

u32 vertex_stride(u32 attributes);

// Room in the buffers that are sent once per frame. May play back what is recorded so far.
typedef struct Room {
    u8 *vertices;
    u32 *indices;
    u32 base; // number of the first vertex
} Room;
Room record_reserve(u32 attributes, u32 vertices, u32 indices);
void record_triangles(u32 attributes, u32 vertices, u32 indices); // draw what was just written
void record_static(u32 page, u32 attributes, u32 first, u32 count); // draw from a static buffer
f32 *record_uniforms(u32 block, u32 vectors);
void record_begin_frame(void);
u32 *record_op(u32 op, u32 words); // for operations without state
void record_flush(void);

// ---- State (state.c) ----

// What the current registers ask of the vertex stage. Texture coordinates and colors that no
// texture stage reads are left out.
typedef struct Plan {
    BOOL32 hidden;   // nothing can appear on the screen
    BOOL32 flat;     // simple enough to transform on the CPU
    u32 coords;      // mask of texture coordinates in use
    u32 channels;    // mask of color channels in use
    u32 maps;        // mask of textures in use
    u8 source[8];    // vertex attribute behind each texture coordinate, if flat
    s8 matrix[8];    // its matrix, or -1 for none
} Plan;

const Plan *state_plan(void);

// Emits every state change that a draw with these vertex attributes needs. `flat` means that
// the vertices are already transformed.
void state_apply(u32 attributes, BOOL32 flat);
// From model space to WebGL's clip space, as four rows.
const f32 *state_clip_matrix(void);
void state_reset(void);

// ---- Textures (textures.c) ----

typedef struct TextureBinding {
    u32 texture, sampler;
    u32 width, height;
} TextureBinding;

TextureBinding texture_bind(u32 map);
void texture_load_palette(void);
void texture_copy_frame(void);
void texture_begin_frame(void);
void texture_forget(void);

// ---- Vertices (vertices.c) ----

// Draws the primitives that start at `p` and returns the end of the last one. A display list
// is worth caching, the command buffer is not.
const u8 *vertices_draw(const u8 *p, const u8 *end, BOOL32 cached);
void vertices_forget(void);

// ---- Provided by the page ----

IMPORT("gl_pipeline") void gl_pipeline(u32 id, const u32 *key, u32 words);
IMPORT("gl_texture") void gl_texture(u32 id, u32 format, u32 level, u32 width, u32 height, u32 row, u32 rows, u32 pitch,
                                     const void *data);
IMPORT("gl_copy_texture") void gl_copy_texture(u32 id, u32 width, u32 height);
IMPORT("gl_delete_texture") void gl_delete_texture(u32 id);
IMPORT("gl_static") void gl_static(u32 page, u32 offset, u32 size, const void *vertices, u32 index_offset, u32 count,
                                   const void *indices);
IMPORT("gl_play") void gl_play(const u32 *ops, const void *vertices, u32 vertex_bytes, const void *indices, u32 index_bytes,
                               const void *uniforms, u32 uniform_bytes);

#endif
