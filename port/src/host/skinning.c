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

// `scale` converts the matrix offsets to the vertices' fixed-point units.
#define DEFINE_KERNELS(name, stride, load, store)                                                                      \
    void port_skin_one_##name(guest matrix, guest from, guest to, u32 count, f32 scale) {                             \
        Transform t = load_transform(matrix, scale);                                                                  \
        finished(to, count * stride);                                                                                 \
        for (; count--; from += stride, to += stride) {                                                               \
            store(to, apply(&t, load(from)));                                                                         \
        }                                                                                                             \
    }                                                                                                                 \
    void port_skin_two_##name(guest matrix0, guest matrix1, guest weights, guest from, guest to, u32 count, f32 scale) { \
        Transform t0 = load_transform(matrix0, scale), t1 = load_transform(matrix1, scale);                           \
        finished(to, count * stride);                                                                                 \
        for (; count--; from += stride, to += stride, weights += 2) {                                                 \
            Vertex v = load(from);                                                                                    \
            store(to, blend(apply(&t0, v), wasm_f32x4_splat(load_u8(weights) * (1.0f / 256)),                         \
                            apply(&t1, v), wasm_f32x4_splat(load_u8(weights + 1) * (1.0f / 256))));                   \
        }                                                                                                             \
    }                                                                                                                 \
    void port_skin_add_##name(guest matrix, guest weights, guest indices, guest from, guest to, u32 count, f32 scale) { \
        Transform t = load_transform(matrix, scale);                                                                  \
        u32 low = 0xFFFF, high = 0;                                                                                   \
        for (; count--; from += stride, weights++, indices += 2) {                                                    \
            u32 index = load_u16(indices);                                                                            \
            guest target = to + index * stride;                                                                       \
            low = min_u32(low, index);                                                                                \
            high = max_u32(high, index);                                                                              \
            store(target, blend(apply(&t, load(from)), wasm_f32x4_splat(load_u8(weights) * (1.0f / 256)),             \
                                load(target), wasm_f32x4_splat(1.0f)));                                               \
        }                                                                                                             \
        if (low <= high) {                                                                                            \
            finished(to + low * stride, (high - low + 1) * stride);                                                   \
        }                                                                                                             \
    }

DEFINE_KERNELS(floats, 24, load_floats, store_floats)
DEFINE_KERNELS(shorts, 12, load_shorts, store_shorts)
