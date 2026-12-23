// The product of two matrices, which the game needs about 4,000 times per frame. All other functions
// for matrices are in port/src/guest/matrix.c.
#include "host.h"

BOOL32 careful;

// Online play calls this before the game starts. `always` is for tests.
EXPORT("port_be_careful") BOOL32 port_be_careful(BOOL32 always) {
    v128_t tiny = wasm_f32x4_const_splat(0x1p-70f);
    __asm__("" : "+r"(tiny)); // keeps the compiler from multiplying by itself
    careful = always || !wasm_v128_any_true(wasm_f32x4_mul(tiny, tiny));
    return careful;
}

// In port/src/guest/plain.c.
void port_concat_plainly(guest a, guest b, guest out);

void port_concat(guest a, guest b, guest out) {
    // Products of numbers from 2^-50 are at least 2^-100. So they are multiples of 2^-123, as are their
    // sums, and none of them is small enough to be rounded to zero.
    if (careful && !(without_tiny_numbers(a) && without_tiny_numbers(b))) {
        port_concat_plainly(a, b, out);
        return;
    }
    // Memory is reversed, so lane 3 has the first column.
    v128_t left[3], right[3], result[3];
    for (u32 i = 0; i < 3; i++) {
        left[i] = wasm_v128_load(host_bytes(a + i * 16, 16));
        right[i] = wasm_v128_load(host_bytes(b + i * 16, 16));
    }
    for (u32 i = 0; i < 3; i++) {
#define LEFT(lane) wasm_i32x4_shuffle(left[i], left[i], lane, lane, lane, lane)
        v128_t sum = wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(LEFT(3), right[0]), wasm_f32x4_mul(LEFT(2), right[1])),
                                    wasm_f32x4_mul(LEFT(1), right[2]));
        // The original also adds a multiple of the translation to the third column, 0, but nothing to
        // the first two. This matters if it is infinite. Only -0 changes nothing in a sum.
        v128_t translation = wasm_f32x4_mul(LEFT(0), wasm_f32x4_const(1.0f, 0.0f, 0.0f, 0.0f));
        translation = wasm_i32x4_shuffle(translation, wasm_f32x4_const_splat(-0.0f), 0, 1, 4, 5);
        result[i] = wasm_f32x4_add(sum, translation);
    }
    mark_written(out, 1);
    mark_written(out, 48);
    for (u32 i = 0; i < 3; i++) {
        wasm_v128_store(host_bytes(out + i * 16, 16), result[i]);
    }
}
