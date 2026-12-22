// The game's compressed files: LZSS with bit-sized fields, read from big-endian words. Used by
// the game module for data in auxiliary memory and by the disc worker (port/src/disc/unpack.c)
// for everything else.
#ifndef PORT_UNPACK_H
#define PORT_UNPACK_H

#include "host.h"

// Unpacks `length` bytes at `in`. The output goes downwards from `top`, which is the order of
// guest memory, and is exactly `unpacked` bytes long. Returns false if the data is damaged.
static BOOL32 unpack(const u8 *in, u32 length, u8 *top, u32 unpacked, u32 constants) {
    const u32 count_bits = constants >> 8 & 31, back_bits = constants & 31;
    const u32 match_bits = 1 + back_bits + count_bits;
    const u8 *in_end = in + (length & ~3u);
    u8 *out = top, *end = top - unpacked;
    u64 buffer = 0; // the next bit to read is at the top
    u32 held = 0;

    // A value that spans two words has its high bits in the first one, although each word is
    // read from its low end. So the fields cannot come from one continuous bit stream.
#define READ(value, wanted)                                                                                            \
    {                                                                                                                  \
        u32 need = (wanted);                                                                                           \
        if (held >= need) {                                                                                            \
            value = (u32)buffer & ((1u << need) - 1);                                                                  \
            buffer >>= need;                                                                                           \
            held -= need;                                                                                              \
        } else {                                                                                                       \
            if (in == in_end) {                                                                                        \
                return FALSE;                                                                                          \
            }                                                                                                          \
            u32 word = (u32)in[0] << 24 | (u32)in[1] << 16 | (u32)in[2] << 8 | in[3];                                  \
            in += 4;                                                                                                   \
            need -= held;                                                                                              \
            value = (u32)buffer << need | (word & ((1u << need) - 1));                                                 \
            buffer = word >> need;                                                                                     \
            held = 32 - need;                                                                                          \
        }                                                                                                              \
    }
    if (match_bits > 32) {
        return FALSE;
    }
    while (out > end) {
        u32 flag, value;
        READ(flag, 1)
        if (flag) {
            READ(value, 8)
            *--out = value;
            continue;
        }
        u32 back, count;
        READ(back, back_bits)
        READ(count, count_bits)
        back += 1;
        count += 2;
        if (count > (u32)(out - end) || back > (u32)(top - out)) {
            return FALSE;
        }
        // The source may overlap the bytes that this copy writes.
        if (back >= 16 && (u32)(out - end) >= count + 16) {
            for (u8 *stop = out - count; out > stop; out -= 16) {
                wasm_v128_store(out - 16, wasm_v128_load(out - 16 + back));
            }
            out += (16 - (count & 15)) & 15;
        } else {
            for (; count; count--) {
                out--;
                *out = out[back];
            }
        }
    }
    return TRUE;
#undef READ
}

#endif
