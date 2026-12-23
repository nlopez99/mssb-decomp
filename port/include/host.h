// Shared by host code: the parts of the port that work on guest memory directly instead of
// going through the compiler pass, so they can use SIMD. See port/README.md#memory.
#ifndef PORT_HOST_H
#define PORT_HOST_H

#include <stddef.h>
#include <stdint.h>
#include <wasm_simd128.h>

#include "guest_layout.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef float f32;
typedef double f64;
typedef u32 BOOL32;
enum { FALSE, TRUE };

// The address of an object in guest memory. Host code never dereferences one directly.
typedef u32 guest;

// Host address of the `size` bytes that start at guest address `g`. Guest memory runs
// backwards here: the last guest byte comes first. A scalar read through this address has
// its normal value, and consecutive guest elements are found at descending host addresses.
static inline u8 *host_bytes(guest g, u32 size) {
    return (u8 *)((uintptr_t)(g ^ GUEST_MASK) + GUEST_REACH + 1 - size);
}

#define HOST(type, g) (*(type *)host_bytes((g), sizeof(type)))

static inline u8 load_u8(guest g) { return HOST(u8, g); }
static inline u16 load_u16(guest g) { return HOST(u16, g); }
static inline s16 load_s16(guest g) { return HOST(s16, g); }
static inline u32 load_u32(guest g) { return HOST(u32, g); }
static inline f32 load_f32(guest g) { return HOST(f32, g); }

// The build for online play remembers which pages of memory were written, see
// port/src/host/states.c. Host code that writes in another way than with the functions below has
// to say so.
#ifdef PORT_ONLINE
extern u8 written_pages[GUEST_MEMORY_SIZE >> WRITTEN_PAGE_BITS];
void port_touched(guest address, u32 size);
void state_before(const void *address, u32 size);
static inline void mark_written(guest g, u32 size) {
    written_pages[(uintptr_t)host_bytes(g, size) >> WRITTEN_PAGE_BITS] = 1;
}
#else
static inline void port_touched(guest address, u32 size) { (void)address, (void)size; }
static inline void state_before(const void *address, u32 size) { (void)address, (void)size; }
static inline void mark_written(guest g, u32 size) { (void)g, (void)size; }
#endif

static inline void store_u8(guest g, u8 value) { mark_written(g, 1); HOST(u8, g) = value; }
static inline void store_u16(guest g, u16 value) { mark_written(g, 2); HOST(u16, g) = value; }
static inline void store_s16(guest g, s16 value) { mark_written(g, 2); HOST(s16, g) = value; }
static inline void store_u32(guest g, u32 value) { mark_written(g, 4); HOST(u32, g) = value; }
static inline void store_f32(guest g, f32 value) { mark_written(g, 4); HOST(f32, g) = value; }

// Variables that belong to the game's state, see port/src/host/states.c. The others only help to
// draw it, are set again in every frame, or use state_before().
#define STATE __attribute__((section("state")))

// For arrays that use state_before(), because it keeps whole pages.
#define OWN_PAGES __attribute__((aligned(1 << WRITTEN_PAGE_BITS)))

#define EXPORT(name) __attribute__((export_name(name)))
#define IMPORT(name) __attribute__((import_module("env"), import_name(name)))
#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

// Vector instructions of 32-bit ARM round numbers below 2^-126 to zero, and browsers use them there.
// Other processors do not. For online play every computer has to get the same results, so where they
// round, this is set. Functions here that change the game's state then calculate without vectors,
// most of them in port/src/guest/plain.c, unless they know that no number is that small.
extern BOOL32 careful;

// Whether the numbers of a 3x4 matrix are all zero or at least 2^-50, and so multiples of 2^-73.
static inline BOOL32 without_tiny_numbers(guest matrix) {
    v128_t smallest = wasm_i32x4_const_splat(-1);
    for (u32 i = 0; i < 3; i++) {
        v128_t sizes = wasm_i32x4_shl(wasm_v128_load(host_bytes(matrix + i * 16, 16)), 1); // the bits without the sign
        smallest = wasm_u32x4_min(smallest, wasm_i32x4_sub(sizes, wasm_i32x4_const_splat(1))); // zero becomes the largest
    }
    return wasm_i32x4_all_true(wasm_u32x4_ge(smallest, wasm_i32x4_const_splat((0x26800000 << 1) - 1)));
}

static inline u32 min_u32(u32 a, u32 b) { return a < b ? a : b; }
static inline u32 max_u32(u32 a, u32 b) { return a > b ? a : b; }

static inline BOOL32 same_bytes(const void *a, const void *b, u32 size) {
    const u8 *x = a, *y = b;
    for (; size >= 16; size -= 16, x += 16, y += 16) {
        if (!wasm_i8x16_all_true(wasm_i8x16_eq(wasm_v128_load(x), wasm_v128_load(y)))) {
            return FALSE;
        }
    }
    for (u32 i = 0; i < size; i++) {
        if (x[i] != y[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

// Copies between the two kinds of memory. Bytes keep their guest order.
void copy_from_guest(void *to, guest from, u32 size);
void copy_to_guest(guest to, const void *from, u32 size);

#endif
