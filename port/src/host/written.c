// Finds out which parts of guest memory changed, so that decoded vertices and textures can be
// kept from frame to frame. The console's caches needed the same information: the game calls
// DCStoreRange or DCFlushRange after writing data for the graphics processor.
#include "gpu.h"

#define PAGE_BITS 10

static u32 pages[GUEST_SPACE >> PAGE_BITS];
u32 write_clock;

void port_written(guest address, u32 size) {
    if (size == 0) {
        return;
    }
    write_clock++;
    u32 first = (address & GUEST_MASK) >> PAGE_BITS;
    u32 last = min_u32((address & GUEST_MASK) + size - 1, GUEST_MASK) >> PAGE_BITS;
    for (u32 page = first; page <= last; page++) {
        pages[page] = write_clock;
    }
}

u32 last_written(guest address, u32 size) {
    if (size == 0) {
        return 0;
    }
    u32 first = (address & GUEST_MASK) >> PAGE_BITS;
    u32 last = min_u32((address & GUEST_MASK) + size - 1, GUEST_MASK) >> PAGE_BITS;
    u32 newest = 0;
    for (u32 page = first; page <= last; page++) {
        newest = max_u32(newest, pages[page]);
    }
    return newest;
}

u32 hash_guest(guest address, u32 size) {
    const u8 *p = host_bytes(address & GUEST_MASK, size);
    v128_t hash = wasm_u32x4_make(size, 0x9E3779B9, 0x7F4A7C15, 0xF39CC060);
    const v128_t factor = wasm_u32x4_const(0x85EBCA6B, 0xC2B2AE35, 0x9E3779B1, 0x27D4EB2F);
    for (; size >= 16; p += 16, size -= 16) {
        hash = wasm_i32x4_mul(wasm_v128_xor(hash, wasm_v128_load(p)), factor);
        hash = wasm_v128_xor(hash, wasm_u32x4_shr(hash, 15));
    }
    u32 rest = 0;
    while (size--) {
        rest = (rest ^ *p++) * 0x01000193;
    }
    u32 a = wasm_u32x4_extract_lane(hash, 0) ^ rest;
    u32 b = wasm_u32x4_extract_lane(hash, 1) + (a << 7);
    u32 c = wasm_u32x4_extract_lane(hash, 2) ^ (b >> 11);
    u32 d = wasm_u32x4_extract_lane(hash, 3) + (c << 13);
    a = (a ^ b ^ c ^ d) * 0x9E3779B1;
    return a ^ a >> 16;
}

void source_set(Source *source, guest address, u32 size) {
    source->unreported &= source->address == address;
    source->address = address;
    source->size = size;
    source->clock = write_clock;
    source->hash = hash_guest(address, size);
}

// The game rewrites a few textures without telling the graphics processor. The console's cache
// wrote them to memory sooner or later. So have a look at everything about once per second, and
// at these in every frame.
#define LOOK_EVERY 64 // frames

// For tests: with `on`, always look. Returns the last address with an unreported change, or 0.
static BOOL32 look_always;
static guest unreported;

EXPORT("gpu_check_writes") guest gpu_check_writes(BOOL32 on) {
    guest found = unreported;
    look_always = on;
    unreported = 0;
    return found;
}

// Also updates the source, so a changed one reads as unchanged the next time.
BOOL32 source_changed(Source *source) {
    BOOL32 reported = last_written(source->address, source->size) > source->clock;
    if (!reported && !source->unreported && !look_always && (gpu.frame + (source->address >> 5)) % LOOK_EVERY) {
        return FALSE;
    }
    // Pages are coarse, so a neighbour may be what changed. The hash settles it.
    u32 hash = hash_guest(source->address, source->size);
    BOOL32 changed = hash != source->hash;
    if (changed && !reported) {
        source->unreported = TRUE;
        unreported = source->address;
    }
    source->clock = write_clock;
    source->hash = hash;
    return changed;
}
