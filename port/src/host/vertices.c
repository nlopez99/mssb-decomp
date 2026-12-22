// Turns the console's vertices and primitives into triangles for WebGL.
//
// A primitive takes one of three ways:
//  - Small ones are transformed here, which makes them independent of the matrices. Hundreds of
//    sprites, letters and particles then become a handful of draws.
//  - Display lists stay in a WebGL buffer from the first use on, without duplicate vertices.
//  - Display lists whose vertex arrays keep changing (animated characters) are collected into
//    the frame's vertex buffer again every time, following a list of distinct vertices.
#include "gpu.h"

// ---- Vertex formats ----

enum { ABSENT, DIRECT, INDEX8, INDEX16 };
enum { U8, S8, U16, S16, F32 };

typedef struct Attribute {
    u8 mode, format, count, array;
    u8 offset; // in the vertex
    f32 scale;
} Attribute;

typedef struct Layout {
    u32 bytes;      // of one vertex
    u32 attributes; // what the shader gets
    u32 key;
    Attribute position, normal[3], color[2], texture[8];
} Layout;

static Layout layouts[8];
static u32 ready_layouts;

static const u8 component_bytes[8] = { 1, 1, 2, 2, 4 };
static const u8 color_bytes[8] = { 2, 3, 4, 2, 3, 4 };

static u32 place(Attribute *a, u32 mode, u32 format, u32 count, u32 shift, u32 array, u32 bytes, u32 at) {
    a->mode = mode;
    a->format = format;
    a->count = count;
    a->array = array;
    a->offset = at;
    a->scale = format == F32 ? 1 : 1.0f / (1u << shift);
    return at + (mode == DIRECT ? bytes : mode == INDEX8 ? 1 : mode == INDEX16 ? 2 : 0);
}

static void make_layout(Layout *l, const u32 vat[3]) {
    u32 low = gpu.vcd[0], high = gpu.vcd[1];
    u32 at = __builtin_popcount(low & 0x1FF); // matrix numbers
    l->attributes = low & 1 ? HAS_MATRIX : 0;

    u32 format = bits(vat[0], 1, 3), count = 2 + bits(vat[0], 0, 1);
    at = place(&l->position, bits(low, 9, 2), format, count, bits(vat[0], 4, 5), ARRAY_POSITION, count * component_bytes[format], at);

    u32 mode = bits(low, 11, 2);
    format = bits(vat[0], 10, 3);
    u32 shift = format == S8 ? 6 : 14, size = component_bytes[format] * 3;
    BOOL32 tangents = bits(vat[0], 9, 1), separate = tangents && vat[0] >> 31;
    for (u32 i = 0; i < 3; i++) {
        if (i == 0 || separate) {
            at = place(&l->normal[i], mode, format, 3, shift, ARRAY_NORMAL, tangents && !separate ? size * 3 : size, at);
        } else {
            l->normal[i] = l->normal[0];
        }
    }
    if (mode) {
        l->attributes |= HAS_NORMAL | (tangents ? HAS_TANGENTS : 0);
    }
    for (u32 i = 0; i < 2; i++) {
        mode = bits(low, 13 + 2 * i, 2);
        format = bits(vat[0], 14 + 4 * i, 3);
        at = place(&l->color[i], mode, format, 1, 0, ARRAY_COLOR0 + i, color_bytes[format], at);
        l->attributes |= mode ? HAS_COLOR0 << i : 0;
    }
    // Count, format and shift of each texture coordinate, nine bits spread over the registers.
    const u32 fields[8] = {
        bits(vat[0], 21, 9), bits(vat[1], 0, 9), bits(vat[1], 9, 9), bits(vat[1], 18, 9),
        bits(vat[1], 27, 4) | bits(vat[2], 0, 5) << 4, bits(vat[2], 5, 9), bits(vat[2], 14, 9), vat[2] >> 23,
    };
    for (u32 i = 0; i < 8; i++) {
        mode = bits(high, 2 * i, 2);
        count = 1 + (fields[i] & 1);
        format = bits(fields[i], 1, 3);
        at = place(&l->texture[i], mode, format, count, fields[i] >> 4, ARRAY_TEX0 + i, count * component_bytes[format], at);
        l->attributes |= mode ? HAS_TEX0 << i : 0;
    }
    l->bytes = at;
    u32 key = low * 0x9E3779B1 ^ high;
    for (u32 i = 0; i < 3; i++) {
        key = (key ^ vat[i]) * 0x85EBCA6B;
        key ^= key >> 13;
    }
    l->key = key;
}

static const Layout *layout_for(u32 format) {
    if (gpu.dirty & DIRTY_LAYOUT) {
        ready_layouts = 0;
        gpu.dirty &= ~DIRTY_LAYOUT;
    }
    if (!(ready_layouts >> format & 1)) {
        make_layout(&layouts[format], gpu.vat[format]);
        ready_layouts |= 1 << format;
    }
    return &layouts[format];
}

// ---- Reading ----

// Vertices are named by the host address of their upper end, where the first byte is just below.
typedef u32 Vertex;

#define MAX_VERTICES 0x4000
static Vertex list[MAX_VERTICES + 4];
static const u8 *elements[MAX_VERTICES + 4];

// Finds the values of one attribute, which may be in an array.
static void locate(const Attribute *a, const Vertex *vertices, u32 count, u32 inside) {
    if (a->mode == DIRECT) {
        u32 offset = a->offset + inside;
        for (u32 i = 0; i < count; i++) {
            elements[i] = (const u8 *)(uintptr_t)(vertices[i] - offset);
        }
        return;
    }
    const u8 *base = host_bytes(gpu.array_base[a->array], 0) - inside;
    u32 stride = gpu.array_stride[a->array], offset = a->offset;
    if (a->mode == INDEX8) {
        for (u32 i = 0; i < count; i++) {
            elements[i] = base - *(const u8 *)(uintptr_t)(vertices[i] - offset - 1) * stride;
        }
    } else {
        for (u32 i = 0; i < count; i++) {
            elements[i] = base - *(const u16 *)(uintptr_t)(vertices[i] - offset - 2) * stride;
        }
    }
}

// Four numbers in guest order. The ones after the element itself are garbage.
static inline __attribute__((always_inline)) v128_t read_numbers(const u8 *e, u32 format) {
    v128_t v;
    switch (format) {
    case F32:
        v = wasm_v128_load(e - 16);
        return wasm_i32x4_shuffle(v, v, 3, 2, 1, 0);
    case S16:
        v = wasm_i32x4_load16x4(e - 8);
        break;
    case U16:
        v = wasm_u32x4_load16x4(e - 8);
        break;
    case S8:
        v = wasm_i32x4_extend_low_i16x8(wasm_i16x8_extend_low_i8x16(wasm_v128_load32_zero(e - 4)));
        break;
    default:
        v = wasm_u32x4_extend_low_u16x8(wasm_u16x8_extend_low_u8x16(wasm_v128_load32_zero(e - 4)));
        break;
    }
    return wasm_f32x4_convert_i32x4(wasm_i32x4_shuffle(v, v, 3, 2, 1, 0));
}

// Runs a statement for every element with the format as a constant.
#define FOR_FORMATS(format, count, statement)                                                                          \
    switch (format) {                                                                                                  \
    case F32: FOR_ELEMENTS(F32, count, statement) break;                                                               \
    case S16: FOR_ELEMENTS(S16, count, statement) break;                                                               \
    case U16: FOR_ELEMENTS(U16, count, statement) break;                                                               \
    case S8: FOR_ELEMENTS(S8, count, statement) break;                                                                 \
    default: FOR_ELEMENTS(U8, count, statement) break;                                                                 \
    }
#define FOR_ELEMENTS(FORMAT, count, statement)                                                                         \
    for (u32 i = 0; i < (count); i++, out += stride) {                                                                 \
        v128_t v = wasm_f32x4_mul(read_numbers(elements[i], FORMAT), scale);                                           \
        statement                                                                                                      \
    }

static inline u32 widen5(u32 v) { return v << 3 | v >> 2; }

// RGBA in byte order.
static inline u32 read_color(const u8 *e, u32 format) {
    u32 v;
    switch (format) {
    case 0: // RGB565
        v = *(const u16 *)(e - 2);
        return widen5(v >> 11) | (v >> 3 & 0xFC) << 8 | (v >> 9 & 3) << 8 | widen5(v & 31) << 16 | 0xFF000000;
    case 1: // RGB8
    case 2: // RGBX8
        return e[-1] | e[-2] << 8 | e[-3] << 16 | 0xFF000000;
    case 3: // RGBA4
        v = *(const u16 *)(e - 2);
        return ((v >> 12) | (v >> 8 & 15) << 8 | (v >> 4 & 15) << 16 | (v & 15) << 24) * 0x11;
    case 4: // RGBA6
        v = e[-1] << 16 | e[-2] << 8 | e[-3];
        v = (v >> 18) | (v >> 12 & 63) << 8 | (v >> 6 & 63) << 16 | (v & 63) << 24;
        return v << 2 | (v >> 4 & 0x03030303);
    default: // RGBA8
        v = *(const u32 *)(e - 4);
        return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
    }
}

static void read_colors(const Attribute *a, const Vertex *vertices, u32 count, u8 *out, u32 stride) {
    locate(a, vertices, count, 0);
    for (u32 i = 0; i < count; i++, out += stride) {
        *(u32 *)out = read_color(elements[i], a->format);
    }
}

// ---- Writing ----

// Three signed 10-bit numbers.
static inline u32 pack_normal(v128_t v) {
    v = wasm_f32x4_mul(v, wasm_f32x4_const_splat(511));
    v = wasm_f32x4_min(wasm_f32x4_max(v, wasm_f32x4_const_splat(-511)), wasm_f32x4_const_splat(511));
    v = wasm_v128_and(wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(v)), wasm_i32x4_const_splat(1023));
    return wasm_u32x4_extract_lane(v, 0) | wasm_u32x4_extract_lane(v, 1) << 10 | wasm_u32x4_extract_lane(v, 2) << 20;
}

// Vertices in model space. Each value may spill into the next one of the same vertex, which is
// written later.
static void write_model(const Layout *l, const Vertex *vertices, u32 count, u8 *out_start) {
    u32 stride = vertex_stride(l->attributes);
    u8 *out = out_start, *next = out_start + 12;
    locate(&l->position, vertices, count, 0);
    v128_t scale = wasm_f32x4_splat(l->position.scale);
    if (l->position.count == 2) {
        scale = wasm_f32x4_replace_lane(scale, 2, 0);
    }
    if (stride == 12) {
        count--; // the last one must not touch what follows
    }
    FOR_FORMATS(l->position.format, count, wasm_v128_store(out, v);)
    if (stride == 12) {
        v128_t v = wasm_f32x4_mul(read_numbers(elements[count], l->position.format), scale);
        wasm_v128_store64_lane(out, v, 0);
        wasm_v128_store32_lane(out + 8, v, 2);
        return;
    }
    if (l->attributes & HAS_MATRIX) {
        out = next;
        next += 4;
        for (u32 i = 0; i < count; i++, out += stride) {
            // Matrices are numbered by their first row.
            *(u32 *)out = (*(const u8 *)(uintptr_t)(vertices[i] - 1) & 63) / 3;
        }
    }
    if (l->attributes & HAS_NORMAL) {
        const Attribute *a = l->normal;
        scale = wasm_f32x4_splat(a->scale);
        for (u32 n = 0; n < (l->attributes & HAS_TANGENTS ? 3 : 1); n++) {
            u32 size = component_bytes[a->format] * 3;
            locate(&a[n], vertices, count, n * size);
            out = next;
            next += 4;
            FOR_FORMATS(a->format, count, *(u32 *)out = pack_normal(v);)
        }
    }
    for (u32 c = 0; c < 2; c++) {
        if (l->attributes & HAS_COLOR0 << c) {
            read_colors(&l->color[c], vertices, count, next, stride);
            next += 4;
        }
    }
    for (u32 t = 0; t < 8; t++) {
        if (l->attributes & HAS_TEX0 << t) {
            const Attribute *a = &l->texture[t];
            locate(a, vertices, count, 0);
            scale = wasm_f32x4_make(a->scale, a->count == 2 ? a->scale : 0, 0, 0);
            out = next;
            next += 8;
            FOR_FORMATS(a->format, count, wasm_v128_store64_lane(out, v, 0);)
        }
    }
}

// Vertices as the console's vertex stage would leave them.
static void write_flat(const Layout *l, const Plan *plan, u32 attributes, const Vertex *vertices, u32 count, u8 *out_start) {
    u32 stride = vertex_stride(attributes);
    u8 *out = out_start, *next = out_start + 16;
    const f32 *m = state_clip_matrix();
    v128_t r0 = wasm_v128_load(m), r1 = wasm_v128_load(m + 4), r2 = wasm_v128_load(m + 8), r3 = wasm_v128_load(m + 12);
    // Transpose into columns.
    v128_t a0 = wasm_i32x4_shuffle(r0, r1, 0, 4, 1, 5), a1 = wasm_i32x4_shuffle(r2, r3, 0, 4, 1, 5);
    v128_t a2 = wasm_i32x4_shuffle(r0, r1, 2, 6, 3, 7), a3 = wasm_i32x4_shuffle(r2, r3, 2, 6, 3, 7);
    v128_t c0 = wasm_i64x2_shuffle(a0, a1, 0, 2), c1 = wasm_i64x2_shuffle(a0, a1, 1, 3);
    v128_t c2 = wasm_i64x2_shuffle(a2, a3, 0, 2), c3 = wasm_i64x2_shuffle(a2, a3, 1, 3);
    v128_t scale = wasm_f32x4_splat(l->position.scale);
    if (l->position.count == 2) {
        scale = wasm_f32x4_replace_lane(scale, 2, 0);
    }
    locate(&l->position, vertices, count, 0);
#define COLUMN(c, lane) wasm_f32x4_mul(c, wasm_i32x4_shuffle(v, v, lane, lane, lane, lane))
    FOR_FORMATS(l->position.format, count,
                wasm_v128_store(out, wasm_f32x4_add(wasm_f32x4_add(COLUMN(c0, 0), COLUMN(c1, 1)), wasm_f32x4_add(COLUMN(c2, 2), c3)));)
#undef COLUMN
    u32 channels = gpu.xf[XF_CHANNELS] & 3;
    for (u32 c = 0; c < 2; c++) {
        if (!(attributes & HAS_COLOR0 << c)) {
            continue;
        }
        u32 fixed = 0, mask = 0; // what comes from the material register
        if (c < channels) {
            u32 material = gpu.xf[XF_MATERIAL + c];
            mask = (gpu.xf[XF_COLOR_CONTROL + c] & 1 ? 0 : 0x00FFFFFF) | (gpu.xf[XF_ALPHA_CONTROL + c] & 1 ? 0 : 0xFF000000);
            fixed = (material >> 24 | (material >> 8 & 0xFF00) | (material << 8 & 0xFF0000) | material << 24) & mask;
        }
        // The first color stands in for a missing second one.
        const Attribute *a = l->color[c].mode ? &l->color[c] : l->color[0].mode ? &l->color[0] : NULL;
        out = next;
        next += 4;
        if (mask != ~0u && a) {
            read_colors(a, vertices, count, out, stride);
        } else {
            fixed |= ~mask;
            mask = ~0u;
        }
        if (mask) {
            for (u32 i = 0; i < count; i++, out += stride) {
                *(u32 *)out = (mask == ~0u ? 0 : *(u32 *)out & ~mask) | fixed;
            }
        }
    }
    for (u32 t = 0; t < 8; t++) {
        if (!(attributes & HAS_TEX0 << t)) {
            continue;
        }
        const Attribute *a = plan->source[t] < 8 ? &l->texture[plan->source[t]] : NULL;
        out = next;
        next += 8;
        if (!a || !a->mode) {
            for (u32 i = 0; i < count; i++, out += stride) {
                *(u64 *)out = 0;
            }
            continue;
        }
        locate(a, vertices, count, 0);
        scale = wasm_f32x4_make(a->scale, a->count == 2 ? a->scale : 0, 0, 0);
        if (plan->matrix[t] < 0) {
            FOR_FORMATS(a->format, count, wasm_v128_store64_lane(out, v, 0);)
        } else {
            const f32 *s = gpu.matrices[plan->matrix[t]];
            v128_t cs = wasm_f32x4_make(s[0], s[4], 0, 0), ct = wasm_f32x4_make(s[1], s[5], 0, 0);
            v128_t rest = wasm_f32x4_make(s[2] + s[3], s[6] + s[7], 0, 0);
            FOR_FORMATS(a->format, count,
                        v = wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(cs, wasm_i32x4_shuffle(v, v, 0, 0, 0, 0)),
                                                          wasm_f32x4_mul(ct, wasm_i32x4_shuffle(v, v, 1, 1, 1, 1))), rest);
                        wasm_v128_store64_lane(out, v, 0);)
        }
    }
}

// ---- Primitives ----

enum { QUADS, QUADS_TOO, TRIANGLES, STRIP, FAN, LINES, LINE_STRIP, POINTS };

// How many indices a primitive becomes.
static u32 index_count(u32 primitive, u32 count) {
    switch (primitive) {
    case QUADS:
    case QUADS_TOO: return count / 4 * 6;
    case TRIANGLES: return count / 3 * 3;
    case STRIP:
    case FAN: return count < 3 ? 0 : (count - 2) * 3;
    case LINES: return count / 2 * 6;
    case LINE_STRIP: return count < 2 ? 0 : (count - 1) * 6;
    default: return count * 6;
    }
}

static u32 *write_indices(u32 primitive, u32 count, u32 first, u32 *out) {
    switch (primitive) {
    case QUADS:
    case QUADS_TOO:
        for (u32 i = 0; i + 4 <= count; i += 4, out += 6, first += 4) {
            out[0] = first;
            out[1] = first + 1;
            out[2] = first + 2;
            out[3] = first;
            out[4] = first + 2;
            out[5] = first + 3;
        }
        break;
    case TRIANGLES:
        for (u32 i = 0; i + 3 <= count; i += 3, out += 3) {
            out[0] = first + i;
            out[1] = first + i + 1;
            out[2] = first + i + 2;
        }
        break;
    case STRIP:
        for (u32 i = 0; i + 3 <= count; i++, out += 3) {
            out[0] = first + i;
            out[1] = first + i + 1 + (i & 1);
            out[2] = first + i + 2 - (i & 1);
        }
        break;
    case FAN:
        for (u32 i = 0; i + 3 <= count; i++, out += 3) {
            out[0] = first;
            out[1] = first + i + 1;
            out[2] = first + i + 2;
        }
        break;
    }
    return out;
}

static u32 flat_attributes(const Plan *plan) {
    return HAS_CLIP | (plan->channels & 1 ? HAS_COLOR0 : 0) | (plan->channels & 2 ? HAS_COLOR1 : 0) | plan->coords * HAS_TEX0;
}

static void copy_vertex(u8 *to, const u8 *from, u32 bytes) {
    for (u32 i = 0; i < bytes; i += 4) {
        *(u32 *)(to + i) = *(const u32 *)(from + i);
    }
}

// WebGL only has lines of one pixel. Lines and points become rectangles.
static void draw_lines(const Layout *l, const Plan *plan, u32 primitive, u32 count) {
    static u8 ends[256 * 88];
    u32 attributes = flat_attributes(plan), stride = vertex_stride(attributes);
    BOOL32 points = primitive == POINTS;
    u32 step = primitive == LINES ? 2 : 1;
    u32 pieces = points ? count : primitive == LINES ? count / 2 : count - 1;
    // Sizes are in sixths of a pixel. On screen, half of the width goes to either side.
    f32 size = bits(gpu.bp[0x22], points ? 8 : 0, 8) / 6.0f;
    f32 across = __builtin_fabsf(as_f32(gpu.xf[XF_VIEWPORT])), down = __builtin_fabsf(as_f32(gpu.xf[XF_VIEWPORT + 1]));
    f32 half_x = size * 0.5f / max_u32((u32)across, 1), half_y = size * 0.5f / max_u32((u32)down, 1);
    for (u32 done = 0; done < pieces; done += 100) {
        u32 now = min_u32(pieces - done, 100);
        const Vertex *from = list + done * step;
        Room room = record_reserve(attributes, now * 4, now * 6);
        state_apply(attributes, TRUE);
        write_flat(l, plan, attributes, from, now * step + (points || step == 2 ? 0 : 1), ends);
        for (u32 i = 0; i < now; i++) {
            const u8 *a = ends + i * step * stride, *b = points ? a : a + stride;
            u8 *out = room.vertices + i * 4 * stride;
            const f32 *pa = (const f32 *)a, *pb = (const f32 *)b;
            // Lines closer to horizontal grow up and down, the others to the sides.
            f32 dx = __builtin_fabsf(pb[0] * pa[3] - pa[0] * pb[3]) * across;
            f32 dy = __builtin_fabsf(pb[1] * pa[3] - pa[1] * pb[3]) * down;
            f32 grow_x = points || dy > dx ? half_x : 0, grow_y = points ? 0 : dy > dx ? 0 : half_y;
            for (u32 corner = 0; corner < 4; corner++) {
                BOOL32 end = corner == 1 || corner == 2;
                f32 side = corner < 2 ? -1 : 1;
                copy_vertex(out, end ? b : a, stride);
                f32 *p = (f32 *)out;
                p[0] += side * grow_x * p[3];
                p[1] += (points ? (end ? half_y : -half_y) : side * grow_y) * p[3];
                out += stride;
            }
            write_indices(QUADS, 4, room.base + i * 4, room.indices + i * 6);
        }
        record_triangles(attributes, now * 4, now * 6);
    }
}

// Draw vertices that are used only once.
// Up to this many vertices, transforming them here costs less than a separate draw. The page can
// set 0 to leave all of them to the GPU, which helps to find out where a wrong picture comes from.
static u32 flat_limit = 120;

EXPORT("gpu_set_flat_limit") void gpu_set_flat_limit(u32 vertices) {
    flat_limit = vertices;
}


static void draw_once(const Layout *l, const Plan *plan, u32 primitive, const u8 *p, u32 count) {
    if (count > MAX_VERTICES) {
        count = MAX_VERTICES;
    }
    for (u32 i = 0; i < count; i++) {
        list[i] = (u32)(uintptr_t)p - i * l->bytes;
    }
    if (primitive >= LINES) {
        if (count >= (primitive == POINTS ? 1 : 2)) {
            draw_lines(l, plan, primitive, count);
        }
        return;
    }
    BOOL32 flat = plan->flat && count <= flat_limit;
    u32 attributes = flat ? flat_attributes(plan) : l->attributes;
    u32 indices = index_count(primitive, count);
    Room room = record_reserve(attributes, count, indices);
    state_apply(attributes, flat);
    if (flat) {
        write_flat(l, plan, attributes, list, count, room.vertices);
    } else {
        write_model(l, list, count, room.vertices);
    }
    write_indices(primitive, count, room.base, room.indices);
    record_triangles(attributes, count, indices);
}

// ---- Display lists that are drawn again and again ----

#define MESHES 4096
#define CACHE_FROM 32        // vertices
#define PAGE_VERTEX_BYTES 0x200000
#define PAGE_INDICES 0x40000
#define PAGES 24
#define STORE_BYTES 0x400000
#define SETTLE_FRAMES 120    // an animated mesh that rests this long becomes static
#define MAX_REBUILDS 3       // a display list that changes more often is not worth caching

// An array that a mesh takes values from.
typedef struct ArrayUse {
    u32 array;
    u16 low, high; // the range of indices
    Source source;
} ArrayUse;

typedef struct Mesh {
    guest address;
    u32 key;    // of the layout
    Source list;
    u16 next, distinct_count;
    u8 animated, rebuilds, use_count;
    u32 page, first, indices; // where it is in a static buffer
    Vertex *distinct;         // each vertex once
    u16 *order;               // their use in triangles
    ArrayUse *uses;
    u32 clock;                // write_clock of the last check
    u32 changed;              // frame of the last change
} Mesh;

static Mesh meshes[MESHES]; // 0 is unused
static u16 mesh_table[2048];
static u32 mesh_count = 1;
static u32 page = 1, page_vertices, page_indices; // where the next mesh goes
static u8 store[STORE_BYTES] __attribute__((aligned(16)));
static u32 store_used;

void vertices_forget(void) {
    __builtin_memset(mesh_table, 0, sizeof(mesh_table));
    mesh_count = 1;
    store_used = 0;
    page = 1;
    page_vertices = page_indices = 0;
}

// Something is full. Meshes come back when they are drawn the next time.
static void start_over(void) {
    record_flush(); // earlier draws still need the old buffers
    vertices_forget();
}

static void *keep(u32 bytes) {
    void *out = store + store_used;
    store_used += (bytes + 15) & ~15u;
    return out;
}

// Consecutive primitives of one vertex format.
typedef struct Run {
    const u8 *end;
    u32 vertices, indices;
    BOOL32 lines;
} Run;

static Run measure(const Layout *l, const u8 *p, const u8 *end) {
    Run run = { p, 0, 0, FALSE };
    u32 format = p[-1] & 7;
    while (p > end) {
        u32 command = p[-1];
        if (command == 0) {
            p--;
            continue;
        }
        u32 count = *(const u16 *)(p - 3);
        if (command < 0x80 || (command & 7) != format || run.vertices + count > MAX_VERTICES) {
            break;
        }
        run.vertices += count;
        run.indices += index_count(command >> 3 & 7, count);
        run.lines |= (command >> 3 & 7) >= LINES;
        p -= 3 + count * l->bytes;
        run.end = p;
    }
    return run;
}

// Fills `list` with the vertices of a run, each only once, and `order` with their use.
static u32 find_distinct(const Layout *l, const u8 *p, const Run *run, u16 *order) {
    static u16 table[MAX_VERTICES * 2], names[MAX_VERTICES];
    u32 *scratch = record_reserve(l->attributes, 0, run->indices).indices;
    u32 distinct = 0, bytes = l->bytes;
    __builtin_memset(table, 0xFF, sizeof(table));
    while (p > run->end) {
        u32 command = *--p;
        if (command == 0) {
            continue;
        }
        u32 count = *(const u16 *)(p - 2);
        p -= 2;
        for (u32 i = 0; i < count; i++, p -= bytes) {
            const u8 *low = p - bytes;
            u32 hash = bytes;
            for (u32 b = 0; b < bytes; b++) {
                hash = (hash ^ low[b]) * 0x01000193;
            }
            hash ^= hash >> 15;
            u32 slot = hash % ARRAY_COUNT(table);
            while (table[slot] != 0xFFFF &&
                   !same_bytes((const u8 *)(uintptr_t)list[table[slot]] - bytes, low, bytes)) {
                slot = (slot + 1) % ARRAY_COUNT(table);
            }
            if (table[slot] == 0xFFFF) {
                table[slot] = distinct;
                list[distinct++] = (u32)(uintptr_t)p;
            }
            names[i] = table[slot];
        }
        u32 *stop = write_indices(command >> 3 & 7, count, 0, scratch);
        for (u32 *index = scratch; index < stop; index++) {
            *order++ = names[*index];
        }
    }
    return distinct;
}

static void set_source(ArrayUse *use) {
    u32 stride = gpu.array_stride[use->array];
    source_set(&use->source, gpu.array_base[use->array] + use->low * stride, (use->high - use->low + 1) * stride);
}

static void find_arrays(Mesh *mesh, const Layout *l) {
    ArrayUse uses[12];
    u32 count = 0;
    for (u32 n = 0; n < 14; n++) {
        const Attribute *a = n == 0 ? &l->position : n < 4 ? &l->normal[n - 1] : n < 6 ? &l->color[n - 4] : &l->texture[n - 6];
        if (a->mode < INDEX8) {
            continue;
        }
        if (count == 0 || uses[count - 1].array != a->array) {
            uses[count++] = (ArrayUse){ .array = a->array, .low = 0xFFFF };
        }
        ArrayUse *use = &uses[count - 1];
        for (u32 i = 0; i < mesh->distinct_count; i++) {
            const u8 *at = (const u8 *)(uintptr_t)(mesh->distinct[i] - a->offset);
            u32 index = a->mode == INDEX8 ? at[-1] : *(const u16 *)(at - 2);
            use->low = min_u32(use->low, index);
            use->high = max_u32(use->high, index);
        }
    }
    mesh->uses = keep(count * sizeof(ArrayUse));
    mesh->use_count = count;
    for (u32 i = 0; i < count; i++) {
        mesh->uses[i] = uses[i];
        set_source(&mesh->uses[i]);
    }
}

// Put a mesh into a static buffer, or return false if there is no more room.
static BOOL32 make_static(Mesh *mesh, const Layout *l) {
    u32 stride = vertex_stride(l->attributes);
    u32 base = (page_vertices + stride - 1) / stride;
    if ((base + mesh->distinct_count) * stride > PAGE_VERTEX_BYTES || page_indices + mesh->indices > PAGE_INDICES) {
        if (page == PAGES) {
            return FALSE;
        }
        page++;
        page_vertices = page_indices = 0;
        base = 0;
    }
    // The frame's buffers serve as scratch space.
    Room room = record_reserve(l->attributes, mesh->distinct_count, mesh->indices);
    write_model(l, mesh->distinct, mesh->distinct_count, room.vertices);
    for (u32 i = 0; i < mesh->indices; i++) {
        room.indices[i] = base + mesh->order[i];
    }
    gl_static(page, base * stride, mesh->distinct_count * stride, room.vertices, page_indices, mesh->indices, room.indices);
    mesh->page = page;
    mesh->first = page_indices;
    mesh->animated = FALSE;
    page_vertices = (base + mesh->distinct_count) * stride;
    page_indices += mesh->indices;
    return TRUE;
}

// Returns null if the primitives are not worth keeping.
static Mesh *new_mesh(const Layout *l, const u8 *p, const u8 *end, u32 slot, u32 rebuilds) {
    Run run = measure(l, p, end);
    if (run.vertices < CACHE_FROM || run.lines || run.vertices * vertex_stride(l->attributes) > PAGE_VERTEX_BYTES) {
        return NULL;
    }
    u32 room = run.vertices * sizeof(Vertex) + run.indices * sizeof(u16) + 12 * sizeof(ArrayUse) + 64;
    for (u32 attempt = 0; attempt < 2; attempt++) {
        if (mesh_count == MESHES || store_used + room > STORE_BYTES) {
            start_over();
        }
        Mesh *mesh = &meshes[mesh_count];
        guest address = ((u32)(uintptr_t)p - 1 - GUEST_REACH) ^ GUEST_MASK;
        *mesh = (Mesh){ .address = address, .key = l->key, .indices = run.indices, .rebuilds = rebuilds, .clock = write_clock,
                        .changed = gpu.frame - SETTLE_FRAMES };
        source_set(&mesh->list, address, (u32)(p - run.end));
        mesh->order = keep(run.indices * sizeof(u16));
        mesh->distinct_count = find_distinct(l, p, &run, mesh->order);
        mesh->distinct = keep(mesh->distinct_count * sizeof(Vertex));
        for (u32 i = 0; i < mesh->distinct_count; i++) {
            mesh->distinct[i] = list[i];
        }
        find_arrays(mesh, l);
        if (make_static(mesh, l)) {
            mesh->next = mesh_table[slot];
            mesh_table[slot] = mesh_count++;
            return mesh;
        }
        start_over();
    }
    return NULL;
}

static Mesh *find_mesh(const Layout *l, const u8 *p, const u8 *end) {
    guest address = ((u32)(uintptr_t)p - 1 - GUEST_REACH) ^ GUEST_MASK;
    u32 slot = (address >> 2 ^ address >> 13 ^ l->key) % ARRAY_COUNT(mesh_table);
    u32 rebuilds = 0;
    for (u16 *link = &mesh_table[slot]; *link; link = &meshes[*link].next) {
        Mesh *mesh = &meshes[*link];
        if (mesh->address != address || mesh->key != l->key) {
            continue;
        }
        if (mesh->rebuilds == MAX_REBUILDS) {
            return NULL;
        }
        if (mesh->clock == write_clock || !source_changed(&mesh->list)) {
            return mesh;
        }
        rebuilds = mesh->rebuilds + 1;
        if (rebuilds == MAX_REBUILDS) {
            mesh->rebuilds = rebuilds;
            return NULL;
        }
        *link = mesh->next;
        break;
    }
    return new_mesh(l, p, end, slot, rebuilds);
}

// Whether the arrays differ from what they were the last time.
static BOOL32 arrays_changed(Mesh *mesh) {
    BOOL32 changed = FALSE, written = mesh->clock != write_clock;
    for (u32 i = 0; i < mesh->use_count; i++) {
        ArrayUse *use = &mesh->uses[i];
        Source *source = &use->source;
        guest now = gpu.array_base[use->array] + use->low * gpu.array_stride[use->array];
        if (source->address != now) {
            source->address = now; // animation often alternates between two arrays
            source->clock = write_clock;
            source->hash = 0;
            changed = TRUE;
        } else if (written && mesh->animated) {
            if (last_written(now, source->size) > source->clock) {
                source->clock = write_clock;
                changed = TRUE;
            }
        } else if (written) {
            changed |= source_changed(source);
        }
    }
    mesh->clock = write_clock;
    return changed;
}

static void draw_mesh(Mesh *mesh, const Layout *l) {
    BOOL32 changed = arrays_changed(mesh);
    u32 rest = gpu.frame - mesh->changed;
    if (changed) {
        // A change soon after another one makes it an animation.
        mesh->changed = gpu.frame;
        mesh->animated |= rest < SETTLE_FRAMES;
    }
    if (mesh->animated ? rest >= SETTLE_FRAMES : changed) {
        mesh->animated = !make_static(mesh, l);
        for (u32 i = 0; i < mesh->use_count; i++) {
            set_source(&mesh->uses[i]);
        }
    }
    if (!mesh->animated) {
        record_reserve(l->attributes, 0, 0);
        state_apply(l->attributes, FALSE);
        record_static(mesh->page, l->attributes, mesh->first, mesh->indices);
        return;
    }
    Room room = record_reserve(l->attributes, mesh->distinct_count, mesh->indices);
    state_apply(l->attributes, FALSE);
    write_model(l, mesh->distinct, mesh->distinct_count, room.vertices);
    v128_t base = wasm_u32x4_splat(room.base);
    for (u32 i = 0; i < mesh->indices; i += 4) {
        wasm_v128_store(room.indices + i, wasm_i32x4_add(base, wasm_u32x4_load16x4(mesh->order + i)));
    }
    record_triangles(l->attributes, mesh->distinct_count, mesh->indices);
}

const u8 *vertices_draw(const u8 *p, const u8 *end, BOOL32 cached) {
    u32 command = p[-1];
    const Layout *l = layout_for(command & 7);
    u32 count = *(const u16 *)(p - 3);
    const u8 *next = p - 3 - count * l->bytes;
    if (gpu.skip || count == 0 || !l->position.mode) {
        return next;
    }
    const Plan *plan = state_plan();
    if (plan->hidden) {
        return next;
    }
    // Culling both sides leaves only lines and points.
    BOOL32 lines = (command >> 3 & 7) >= LINES;
    if (!lines && bits(gpu.bp[0], 14, 2) == 3) {
        return next;
    }
    Mesh *mesh = cached && !lines ? find_mesh(l, p, end) : NULL;
    if (mesh) {
        draw_mesh(mesh, l);
        return p - mesh->list.size;
    }
    draw_once(l, plan, command >> 3 & 7, p - 3, count);
    return next;
}
