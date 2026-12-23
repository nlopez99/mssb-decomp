// SIMD version of the reverb in the sound library, which took more time than any other function of
// the game. HandleReverb in src/Musyx/reverb.c is the original.
//
// The original takes one sample through all filters and then the next one. Here every filter goes
// through the whole block, four samples at a time. All results are the same: a filter needs only its
// input and what it stored 47 or more samples earlier. The exception is the low-pass filter in the
// middle, which needs its last result.
//
// The end of a sound becomes smaller and smaller. So where vectors are not exact, see `careful`, all
// filters calculate one sample at a time.
//
// Memory is reversed, so lane 3 of a vector is the first of its four samples.
#include "host.h"

#define SAMPLES 160
#define GROUPS (SAMPLES / 4)

// _SND_REVHI_DELAYLINE. The two points and the length are byte offsets.
enum { IN_POINT = 0x0, OUT_POINT = 0x4, LENGTH = 0x8, INPUTS = 0xC, LAST_OUTPUT = 0x10, LINE_SIZE = 0x14 };

// _SND_REVHI_WORK. Every channel has three lines of each kind.
enum { ALL_PASS_LINES = 0x0, COMB_LINES = 0xB4, ALL_PASS_COEFFICIENT = 0x168, COMB_COEFFICIENTS = 0x16C, LOW_PASS_OUTPUTS = 0x190,
       LEVEL = 0x19C, DAMPING = 0x1A0, PRE_DELAY_TIME = 0x1A4, PRE_DELAY_LINES = 0x1AC, PRE_DELAY_POINTERS = 0x1B8 };

typedef enum Kind { COMB, ALL_PASS } Kind;

static inline v128_t scaled(v128_t a, f32 factor) {
    return wasm_f32x4_mul(a, wasm_f32x4_splat(factor));
}

// The samples of a vector and the one before them, without the last of them.
static inline v128_t one_earlier(v128_t samples, v128_t before) {
    return wasm_i32x4_shuffle(samples, before, 1, 2, 3, 4);
}

// Keeps the compiler from calculating several of these at once.
static inline f32 alone(f32 value) {
    __asm__("" : "+r"(value));
    return value;
}

static inline u32 next_point(u32 point, u32 length) {
    return point + 4 == length ? 0 : point + 4;
}

__attribute__((always_inline)) static inline void filter(Kind kind, guest line, f32 coefficient, const v128_t *input, v128_t *output) {
    guest inputs = load_u32(line + INPUTS);
    u32 in = load_u32(line + IN_POINT), out = load_u32(line + OUT_POINT), length = load_u32(line + LENGTH);
    v128_t last = wasm_f32x4_splat(load_f32(line + LAST_OUTPUT));
    // Reads are always two samples ahead of writes, so four reads can come before four writes.
    BOOL32 fours = !careful && (out == in + 8 || out + length == in + 8);
    for (u32 i = 0; i < GROUPS;) {
        u32 run = fours ? min_u32(GROUPS - i, (length - max_u32(in, out)) / 16) : 0;
        if (run) {
            const u8 *from = host_bytes(inputs + out, 16);
            u8 *to = host_bytes(inputs + in, 16);
            port_touched(inputs + in, run * 16);
            in = in + run * 16 == length ? 0 : in + run * 16;
            out = out + run * 16 == length ? 0 : out + run * 16;
            for (u32 end = i + run; i < end; i++, from -= 16, to -= 16) {
                v128_t next = wasm_v128_load(from), before = one_earlier(next, last);
                v128_t stored = wasm_f32x4_add(scaled(before, coefficient), input[i]);
                wasm_v128_store(to, stored);
                output[i] = kind == COMB ? wasm_f32x4_add(output[i], next) : wasm_f32x4_sub(before, scaled(stored, coefficient));
                last = next;
            }
            continue;
        }
        // One by one, also if the line ends within these four.
        const f32 *x = (const f32 *)&input[i];
        f32 *y = (f32 *)&output[i], before = wasm_f32x4_extract_lane(last, 0);
        for (u32 lane = 4; lane-- > 0;) {
            f32 stored = alone(coefficient * before + x[lane]);
            store_f32(inputs + in, stored);
            f32 next = load_f32(inputs + out);
            y[lane] = alone(kind == COMB ? y[lane] + next : before - coefficient * stored);
            before = next;
            in = next_point(in, length);
            out = next_point(out, length);
        }
        last = wasm_f32x4_splat(before);
        i++;
    }
    store_u32(line + IN_POINT, in);
    store_u32(line + OUT_POINT, out);
    store_f32(line + LAST_OUTPUT, wasm_f32x4_extract_lane(last, 0));
}

// The original stores the new pointer 0x1B8 bytes into the delay line, not in the work area. So the
// line never advances, and the delay is one sample.
static void delay(guest work, u32 channel, const v128_t *input, v128_t *delayed) {
    guest line = load_u32(work + PRE_DELAY_LINES + channel * 4), at = load_u32(work + PRE_DELAY_POINTERS + channel * 4);
    v128_t last = wasm_f32x4_splat(load_f32(at));
    for (u32 i = 0; i < GROUPS; i++) {
        delayed[i] = one_earlier(input[i], last);
        last = input[i];
    }
    store_f32(at, wasm_f32x4_extract_lane(last, 0));
    store_u32(line + 0x1B8, at + 4 == line + (load_u32(work + PRE_DELAY_TIME) - 1) * 4 ? line : at + 4);
}

void port_reverb(guest samples, guest work, u32 channel) {
    v128_t dry[GROUPS], delayed[GROUPS], wet[GROUPS];
    const v128_t *input = dry;
    for (u32 i = 0; i < GROUPS; i++) {
        dry[i] = wasm_f32x4_convert_i32x4(wasm_v128_load(host_bytes(samples + i * 16, 16)));
    }
    if (load_u32(work + PRE_DELAY_TIME) != 0) {
        delay(work, channel, dry, delayed);
        input = delayed;
    }

    guest combs = work + COMB_LINES + channel * 3 * LINE_SIZE, coefficients = work + COMB_COEFFICIENTS + channel * 3 * 4;
    for (u32 i = 0; i < GROUPS; i++) {
        wet[i] = wasm_f32x4_const_splat(-0.0f); // the only number that changes nothing in a sum
    }
    for (u32 n = 0; n < 3; n++) {
        filter(COMB, combs + n * LINE_SIZE, load_f32(coefficients + n * 4), input, wet);
    }

    guest passes = work + ALL_PASS_LINES + channel * 3 * LINE_SIZE;
    f32 coefficient = load_f32(work + ALL_PASS_COEFFICIENT);
    filter(ALL_PASS, passes, coefficient, wet, wet);
    filter(ALL_PASS, passes + LINE_SIZE, coefficient, wet, wet);

    f32 damping = load_f32(work + DAMPING), last = load_f32(work + LOW_PASS_OUTPUTS + channel * 4);
    for (u32 i = 0; i < SAMPLES; i++) {
        f32 *sample = (f32 *)wet + (i ^ 3);
        *sample = last = alone(*sample * 0.3f + damping * last);
    }
    store_f32(work + LOW_PASS_OUTPUTS + channel * 4, last);

    filter(ALL_PASS, passes + 2 * LINE_SIZE, coefficient, wet, wet);

    f32 level = load_f32(work + LEVEL) * 0.6f, rest = 0.6f - level;
    port_touched(samples, SAMPLES * 4);
    for (u32 i = 0; i < GROUPS; i++) { // tiny numbers do not matter here: they become 0
        v128_t mixed = wasm_f32x4_add(scaled(wet[i], level), scaled(dry[i], rest));
        wasm_v128_store(host_bytes(samples + i * 16, 16), wasm_i32x4_trunc_sat_f32x4(mixed));
    }
}
