// A module of its own for the disc worker, so that unpacking does not hold up the game.
#include "../host/unpack.h"

EXPORT("unpack") BOOL32 unpack_file(const u8 *in, u32 length, u8 *top, u32 unpacked, u32 constants) {
    return unpack(in, length, top, unpacked, constants);
}

// Files that are not compressed only have to be turned around.
EXPORT("reverse") void reverse(const u8 *in, u32 length, u8 *top) {
    for (; length >= 16; length -= 16, in += 16) {
        top -= 16;
        v128_t v = wasm_v128_load(in);
        wasm_v128_store(top, wasm_i8x16_shuffle(v, v, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0));
    }
    while (length--) {
        *--top = *in++;
    }
}
