// SIMD replacements for the paired-single skinning loops in src/C3/static_800BF074.c.
//
// A vertex is a position and a normal, six components side by side. In reversed memory they
// load as nz ny nx pz py px, so vectors here keep x in lane 3, y in lane 2 and z in lane 1.
#include "host.h"

extern void port_written(guest address, u32 size);

// The console sent the finished vertices from its locked cache to memory, where the graphics
// processor sees them at once.
static void finished(guest to, u32 size) {
    port_touched(to, size);
    port_written(to, size);
}

typedef struct Transform {
    v128_t x, y, z; // matrix columns
    v128_t offset;
} Transform;

static Transform load_transform(guest matrix, f32 scale) {
    v128_t column[4];
    for (u32 n = 0; n < 4; n++) {
        column[n] = wasm_f32x4_make(0, load_f32(matrix + 32 + n * 4), load_f32(matrix + 16 + n * 4), load_f32(matrix + n * 4));
    }
    return (Transform){column[0], column[1], column[2], wasm_f32x4_mul(column[3], wasm_f32x4_splat(scale))};
}

static inline v128_t rotate(const Transform *t, v128_t x, v128_t y, v128_t z) {
    return wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(t->x, x), wasm_f32x4_mul(t->y, y)), wasm_f32x4_mul(t->z, z));
}

typedef struct Vertex {
    v128_t position, normal;
} Vertex;

static inline Vertex apply(const Transform *t, Vertex v) {
    return (Vertex){
        wasm_f32x4_add(rotate(t, wasm_i32x4_shuffle(v.position, v.position, 3, 3, 3, 3),
                              wasm_i32x4_shuffle(v.position, v.position, 2, 2, 2, 2),
                              wasm_i32x4_shuffle(v.position, v.position, 1, 1, 1, 1)), t->offset),
        rotate(t, wasm_i32x4_shuffle(v.normal, v.normal, 3, 3, 3, 3), wasm_i32x4_shuffle(v.normal, v.normal, 2, 2, 2, 2),
               wasm_i32x4_shuffle(v.normal, v.normal, 1, 1, 1, 1)),
    };
}

static inline Vertex blend(Vertex a, v128_t weightA, Vertex b, v128_t weightB) {
    return (Vertex){
        wasm_f32x4_add(wasm_f32x4_mul(a.position, weightA), wasm_f32x4_mul(b.position, weightB)),
        wasm_f32x4_add(wasm_f32x4_mul(a.normal, weightA), wasm_f32x4_mul(b.normal, weightB)),
    };
}

static inline Vertex load_floats(guest g) {
    const u8 *p = host_bytes(g, 24);
    // Lane 0 of the normal is never used, so zero it rather than read the next vertex.
    v128_t low = wasm_v128_load(p);
    return (Vertex){wasm_v128_load(p + 8), wasm_i32x4_shuffle(low, wasm_i32x4_const_splat(0), 4, 0, 1, 2)};
}

static inline void store_floats(guest g, Vertex v) {
    u8 *p = host_bytes(g, 24);
    wasm_v128_store(p + 8, v.position);
    wasm_v128_store(p, wasm_i32x4_shuffle(v.normal, v.position, 1, 2, 3, 5));
    // The second store ends with the position's z, which the shuffle put back.
}

static inline Vertex load_shorts(guest g) {
    const u8 *p = host_bytes(g, 12);
    v128_t low = wasm_v128_load64_zero(p);      // nz ny nx pz
    v128_t high = wasm_v128_load64_zero(p + 4); // nx pz py px
    v128_t normal = wasm_f32x4_convert_i32x4(wasm_i32x4_extend_low_i16x8(low));
    return (Vertex){wasm_f32x4_convert_i32x4(wasm_i32x4_extend_low_i16x8(high)),
                    wasm_i32x4_shuffle(normal, normal, 0, 0, 1, 2)};
}

// The console truncates and saturates when it stores fixed-point components.
static inline void store_shorts(guest g, Vertex v) {
    u8 *p = host_bytes(g, 12);
    v128_t packed = wasm_i16x8_narrow_i32x4(wasm_i32x4_trunc_sat_f32x4(v.normal), wasm_i32x4_trunc_sat_f32x4(v.position));
    packed = wasm_i16x8_shuffle(packed, packed, 1, 2, 3, 5, 6, 7, 0, 0);
    wasm_v128_store64_lane(p, packed, 0);
    wasm_v128_store32_lane(p + 8, packed, 2);
}

// ---- Four vertices at once ----
//
// One vector for each component, with the first vertex in lane 3. Every operation is the same as
// for a single vertex and in the same order, so the results are equal in every bit. The shuffles
// only interleave halves, which x86 and ARM do in one instruction.

#define LOW_16(a, b) wasm_i16x8_shuffle(a, b, 0, 8, 1, 9, 2, 10, 3, 11)
#define HIGH_16(a, b) wasm_i16x8_shuffle(a, b, 4, 12, 5, 13, 6, 14, 7, 15)
#define LOW_32(a, b) wasm_i32x4_shuffle(a, b, 0, 4, 1, 5)
#define HIGH_32(a, b) wasm_i32x4_shuffle(a, b, 2, 6, 3, 7)

typedef struct Four {
    v128_t position[3], normal[3]; // x, y, z
} Four;

typedef struct Splats {
    v128_t column[3][3], offset[3];
} Splats;

static inline Splats splat_transform(guest matrix, f32 scale) {
    Splats t;
    for (u32 row = 0; row < 3; row++) {
        for (u32 n = 0; n < 3; n++) {
            t.column[n][row] = wasm_f32x4_splat(load_f32(matrix + row * 16 + n * 4));
        }
        t.offset[row] = wasm_f32x4_splat(load_f32(matrix + row * 16 + 12) * scale);
    }
    return t;
}

static inline v128_t rotate_row(const Splats *t, u32 row, const v128_t v[3]) {
    return wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(t->column[0][row], v[0]), wasm_f32x4_mul(t->column[1][row], v[1])),
                          wasm_f32x4_mul(t->column[2][row], v[2]));
}

static inline Four apply_four(const Splats *t, const Four *v) {
    return (Four){
        { wasm_f32x4_add(rotate_row(t, 0, v->position), t->offset[0]), wasm_f32x4_add(rotate_row(t, 1, v->position), t->offset[1]),
          wasm_f32x4_add(rotate_row(t, 2, v->position), t->offset[2]) },
        { rotate_row(t, 0, v->normal), rotate_row(t, 1, v->normal), rotate_row(t, 2, v->normal) },
    };
}

static inline v128_t low_floats(v128_t shorts) { return wasm_f32x4_convert_i32x4(wasm_i32x4_extend_low_i16x8(shorts)); }
static inline v128_t high_floats(v128_t shorts) { return wasm_f32x4_convert_i32x4(wasm_i32x4_extend_high_i16x8(shorts)); }

// Vectors as in load_shorts: nz ny nx pz py px and two that belong to a neighbour. Reads four bytes
// in front of the first vertex, too.
static inline Four from_shorts(v128_t first, v128_t second, v128_t third, v128_t fourth) {
    v128_t low0 = LOW_16(second, first), high0 = HIGH_16(second, first);
    v128_t low1 = LOW_16(fourth, third), high1 = HIGH_16(fourth, third);
    v128_t nz_ny = LOW_32(low1, low0), nx_pz = HIGH_32(low1, low0), py_px = LOW_32(high1, high0);
    return (Four){ { high_floats(py_px), low_floats(py_px), high_floats(nx_pz) },
                   { low_floats(nx_pz), high_floats(nz_ny), low_floats(nz_ny) } };
}

static inline Four load_four_shorts(guest g) {
    return from_shorts(wasm_v128_load(host_bytes(g, 12)), wasm_v128_load(host_bytes(g + 12, 12)),
                       wasm_v128_load(host_bytes(g + 24, 12)), wasm_v128_load(host_bytes(g + 36, 12)));
}

static inline v128_t to_shorts(v128_t low, v128_t high) {
    return wasm_i16x8_narrow_i32x4(wasm_i32x4_trunc_sat_f32x4(low), wasm_i32x4_trunc_sat_f32x4(high));
}

static inline void store_four_shorts(guest g, const Four *v) {
    v128_t nz_ny = to_shorts(v->normal[2], v->normal[1]), nx_pz = to_shorts(v->normal[0], v->position[2]);
    v128_t low = LOW_16(nz_ny, nx_pz), high = HIGH_16(nz_ny, nx_pz); // nz nx and ny pz of each
    v128_t second = LOW_16(low, high), first = HIGH_16(low, high);   // nz ny nx pz of two vertices
    v128_t y = wasm_i32x4_trunc_sat_f32x4(v->position[1]), x = wasm_i32x4_trunc_sat_f32x4(v->position[0]);
    v128_t ends = LOW_16(wasm_i16x8_narrow_i32x4(y, y), wasm_i16x8_narrow_i32x4(x, x)); // py px of each
    u8 *p = host_bytes(g + 36, 12);
    wasm_v128_store64_lane(p, second, 0);
    wasm_v128_store32_lane(p + 8, ends, 0);
    wasm_v128_store64_lane(p + 12, second, 1);
    wasm_v128_store32_lane(p + 20, ends, 1);
    wasm_v128_store64_lane(p + 24, first, 0);
    wasm_v128_store32_lane(p + 32, ends, 2);
    wasm_v128_store64_lane(p + 36, first, 1);
    wasm_v128_store32_lane(p + 44, ends, 3);
}

static inline v128_t weighted(v128_t a, v128_t weightA, v128_t b, v128_t weightB) {
    return wasm_f32x4_add(wasm_f32x4_mul(a, weightA), wasm_f32x4_mul(b, weightB));
}

// These handle as many fours as there are and return the number of vertices.
static u32 skin_one_fours(guest matrix, guest from, guest to, u32 count, f32 scale) {
    Splats t = splat_transform(matrix, scale);
    u32 done = 0;
    for (; done + 4 <= count; done += 4) {
        Four v = load_four_shorts(from + done * 12), out = apply_four(&t, &v);
        store_four_shorts(to + done * 12, &out);
    }
    return done;
}

static u32 skin_two_fours(guest matrix0, guest matrix1, guest weights, guest from, guest to, u32 count, f32 scale) {
    Splats t0 = splat_transform(matrix0, scale), t1 = splat_transform(matrix1, scale);
    u32 done = 0;
    for (; done + 4 <= count; done += 4) {
        Four v = load_four_shorts(from + done * 12), a = apply_four(&t0, &v), b = apply_four(&t1, &v);
        v128_t both = wasm_u32x4_load16x4(host_bytes(weights + done * 2, 8)), unit = wasm_f32x4_const_splat(1.0f / 256);
        v128_t weightA = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_u32x4_shr(both, 8)), unit);
        v128_t weightB = wasm_f32x4_mul(wasm_f32x4_convert_i32x4(wasm_v128_and(both, wasm_i32x4_const_splat(0xFF))), unit);
        Four out;
        for (u32 n = 0; n < 3; n++) {
            out.position[n] = weighted(a.position[n], weightA, b.position[n], weightB);
            out.normal[n] = weighted(a.normal[n], weightA, b.normal[n], weightB);
        }
        store_four_shorts(to + done * 12, &out);
    }
    return done;
}

// ---- The kernels ----

// In port/src/guest/plain.c.
void port_skin_one_plainly(guest matrix, guest from, guest to, u32 count, f32 scale, BOOL32 shorts);
void port_skin_two_plainly(guest matrix0, guest matrix1, guest weights, guest from, guest to, u32 count, f32 scale, BOOL32 shorts);
void port_skin_add_plainly(guest matrix, guest weights, guest indices, guest from, guest to, u32 count, f32 scale, BOOL32 shorts);

// Whether vectors are exact on all processors. Here, the components and the scale are integers. So
// all products and sums are multiples of 2^-73, and with the weights of 2^-81: none of them is small
// enough to be rounded to zero.
static BOOL32 exact_shorts(guest matrix) { return without_tiny_numbers(matrix); }

static BOOL32 exact_floats(guest matrix) {
    (void)matrix;
    return FALSE; // because the components can be small, too
}

// `scale` converts the matrix offsets to the vertices' fixed-point units. The last two parameters
// return how many vertices they have already done.
#define DEFINE_KERNELS(name, stride, load, store, one_fours, two_fours)                                                \
    void port_skin_one_##name(guest matrix, guest from, guest to, u32 count, f32 scale) {                             \
        finished(to, count * stride);                                                                                 \
        if (careful && !exact_##name(matrix)) {                                                                       \
            port_skin_one_plainly(matrix, from, to, count, scale, stride == 12);                                      \
            return;                                                                                                   \
        }                                                                                                             \
        Transform t = load_transform(matrix, scale);                                                                  \
        for (u32 i = one_fours(matrix, from, to, count, scale); i < count; i++) {                                     \
            store(to + i * stride, apply(&t, load(from + i * stride)));                                               \
        }                                                                                                             \
    }                                                                                                                 \
    void port_skin_two_##name(guest matrix0, guest matrix1, guest weights, guest from, guest to, u32 count, f32 scale) { \
        finished(to, count * stride);                                                                                 \
        if (careful && !(exact_##name(matrix0) && exact_##name(matrix1))) {                                           \
            port_skin_two_plainly(matrix0, matrix1, weights, from, to, count, scale, stride == 12);                   \
            return;                                                                                                   \
        }                                                                                                             \
        Transform t0 = load_transform(matrix0, scale), t1 = load_transform(matrix1, scale);                           \
        for (u32 i = two_fours(matrix0, matrix1, weights, from, to, count, scale); i < count; i++) {                  \
            Vertex v = load(from + i * stride);                                                                       \
            store(to + i * stride, blend(apply(&t0, v), wasm_f32x4_splat(load_u8(weights + i * 2) * (1.0f / 256)),    \
                                         apply(&t1, v), wasm_f32x4_splat(load_u8(weights + i * 2 + 1) * (1.0f / 256)))); \
        }                                                                                                             \
    }                                                                                                                 \
    void port_skin_add_##name(guest matrix, guest weights, guest indices, guest from, guest to, u32 count, f32 scale) { \
        u32 low = 0xFFFF, high = 0;                                                                                   \
        for (u32 i = 0; i < count; i++) {                                                                             \
            u32 index = load_u16(indices + i * 2);                                                                    \
            low = min_u32(low, index);                                                                                \
            high = max_u32(high, index);                                                                              \
        }                                                                                                             \
        if (count == 0) {                                                                                             \
            return;                                                                                                   \
        }                                                                                                             \
        finished(to + low * stride, (high - low + 1) * stride);                                                       \
        if (careful && !exact_##name(matrix)) {                                                                       \
            port_skin_add_plainly(matrix, weights, indices, from, to, count, scale, stride == 12);                    \
            return;                                                                                                   \
        }                                                                                                             \
        Transform t = load_transform(matrix, scale);                                                                  \
        for (u32 i = 0; i < count; i++) {                                                                             \
            guest target = to + load_u16(indices + i * 2) * stride;                                                   \
            store(target, blend(apply(&t, load(from + i * stride)), wasm_f32x4_splat(load_u8(weights + i) * (1.0f / 256)), \
                                load(target), wasm_f32x4_splat(1.0f)));                                               \
        }                                                                                                             \
    }

#define NONE(...) 0
DEFINE_KERNELS(floats, 24, load_floats, store_floats, NONE, NONE)
DEFINE_KERNELS(shorts, 12, load_shorts, store_shorts, skin_one_fours, skin_two_fours)
