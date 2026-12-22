#include "host.h"

// Reverse a block of bytes. The guest side is addressed from its far end.
static void copy_reversed(u8 *to, const u8 *from_end, u32 size) {
    while (size >= 16) {
        from_end -= 16;
        v128_t bytes = wasm_v128_load(from_end);
        wasm_v128_store(to, wasm_i8x16_shuffle(bytes, bytes, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0));
        to += 16;
        size -= 16;
    }
    while (size--) {
        *to++ = *--from_end;
    }
}

void copy_from_guest(void *to, guest from, u32 size) {
    copy_reversed(to, host_bytes(from, 0), size);
}

void copy_to_guest(guest to, const void *from, u32 size) {
    copy_reversed(host_bytes(to, size), (const u8 *)from + size, size);
}

// The compiler may call these for host code. Guest code has its own versions, which take
// guest addresses, so these must not be exported under the usual names to guest objects.
