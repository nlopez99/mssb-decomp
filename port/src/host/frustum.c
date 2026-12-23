// SIMD version of the first part of fn_800B7D3C in src/C3/frustum.c, which looks where the corners of
// a box are. The game asks this for over 200 boxes per frame, to draw only what is in the picture.
// The plain version is in port/src/guest/plain.c.
//
// Memory is reversed, so lane 3 of a vector is the first of its four numbers.
#include "host.h"

enum { PROJECTION = 0x60, NEAR_Z = 0xA0, FAR_Z = 0xA4 }; // Frustum

typedef struct Points { // four of them
    v128_t x, y, z;
} Points;

static inline Points load_points(guest at) {
    v128_t a = wasm_v128_load(host_bytes(at, 16)), b = wasm_v128_load(host_bytes(at + 16, 16));
    v128_t c = wasm_v128_load(host_bytes(at + 32, 16));
    return (Points){
        wasm_i32x4_shuffle(wasm_i32x4_shuffle(c, b, 2, 5, 0, 0), a, 0, 1, 4, 7),
        wasm_i32x4_shuffle(wasm_i32x4_shuffle(c, b, 1, 4, 7, 0), a, 0, 1, 2, 6),
        wasm_i32x4_shuffle(wasm_i32x4_shuffle(c, b, 0, 3, 6, 0), a, 0, 1, 2, 5),
    };
}

static inline v128_t number(guest at) { return wasm_v128_load32_splat(host_bytes(at, 4)); }

// PSMTXMultVecArray adds up the first two rows of a matrix in the second order.
static inline v128_t times_row(guest row, Points p) {
    v128_t z_and_x = wasm_f32x4_add(wasm_f32x4_mul(number(row + 8), p.z), wasm_f32x4_mul(number(row), p.x));
    return wasm_f32x4_add(z_and_x, wasm_f32x4_add(number(row + 12), wasm_f32x4_mul(number(row + 4), p.y)));
}

static inline v128_t times_early_row(guest row, Points p) {
    v128_t x_and_offset = wasm_f32x4_add(wasm_f32x4_mul(number(row), p.x), number(row + 12));
    return wasm_f32x4_add(wasm_f32x4_add(x_and_offset, wasm_f32x4_mul(number(row + 4), p.y)), wasm_f32x4_mul(number(row + 8), p.z));
}

static inline v128_t bit(u32 n, v128_t condition) { return wasm_v128_and(condition, wasm_i32x4_splat(1 << n)); }

s32 port_test_corners_plainly(guest matrix, guest corners, guest frustum);

s32 port_test_corners(guest matrix, guest corners, guest frustum) {
    if (careful) {
        return port_test_corners_plainly(matrix, corners, frustum);
    }
    const v128_t one = wasm_f32x4_const_splat(1.0f), minus_one = wasm_f32x4_const_splat(-1.0f);
    guest projection = frustum + PROJECTION;
    v128_t all = wasm_i32x4_const_splat(-1), any = wasm_i32x4_const_splat(0);
    for (u32 i = 0; i < 8; i += 4) {
        Points p = load_points(corners + i * 12);
        Points eye = {times_early_row(matrix, p), times_early_row(matrix + 16, p), times_row(matrix + 32, p)};
        v128_t scale = wasm_f32x4_div(one, times_row(projection + 48, eye));
        v128_t x = wasm_f32x4_mul(times_row(projection, eye), scale), y = wasm_f32x4_mul(times_row(projection + 16, eye), scale);
        // The planes that each corner is beyond.
        v128_t sides = wasm_v128_or(wasm_v128_or(bit(0, wasm_f32x4_lt(x, minus_one)), bit(1, wasm_f32x4_gt(x, one))),
                                    wasm_v128_or(bit(2, wasm_f32x4_lt(y, minus_one)), bit(3, wasm_f32x4_gt(y, one))));
        sides = wasm_v128_or(sides, wasm_v128_or(bit(4, wasm_f32x4_lt(eye.z, number(frustum + NEAR_Z))),
                                                 bit(5, wasm_f32x4_gt(eye.z, number(frustum + FAR_Z)))));
        if (!wasm_i32x4_all_true(sides)) {
            return 1;
        }
        all = wasm_v128_and(all, sides);
        any = wasm_v128_or(any, sides);
    }
    all = wasm_v128_and(all, wasm_i32x4_shuffle(all, all, 2, 3, 0, 1));
    u32 common = wasm_u32x4_extract_lane(all, 0) & wasm_u32x4_extract_lane(all, 1), near_or_far = common & 0x30;
    BOOL32 is_far = wasm_v128_any_true(bit(5, any));
    return near_or_far == 0x10 || near_or_far == 0x20 ||
           (!is_far && ((common & 3) == 1 || (common & 3) == 2 || (common & 12) == 4 || (common & 12) == 8)) ? 0 : -1;
}
