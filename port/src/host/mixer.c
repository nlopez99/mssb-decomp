// Sound. The console's sound processor ran a small program that mixed all voices every 5 ms.
// This file does the same from the same command lists and voice blocks, which the game's sound
// library builds in guest memory (src/Musyx/hw_dspctrl.c). It also plays the music that the disc
// drive used to stream, and brings everything to 48 kHz for the browser.
#include "host.h"

#define SAMPLES 160 // 5 ms at 32 kHz
#define PART 32     // voice settings can change every ms
#define PARTS (SAMPLES / PART)

extern const u8 *aram_at(u32 address);

enum { LEFT, RIGHT, SURROUND };
enum { MAIN, AUX_A, AUX_B };
static s32 bus[3][3][SAMPLES] __attribute__((aligned(16)));

static inline s32 clamp16(s32 value) {
    return value < -32768 ? -32768 : value > 32767 ? 32767 : value;
}

// ---- Voices. Offsets are those of struct _PB in include/musyx/musyx_priv.h. ----

enum {
    PB_NEXT = 0x00,
    PB_SOURCE_KIND = 0x08, // how to change the sample rate
    PB_FILTER_KIND = 0x0A,
    PB_MIXER = 0x0C,
    PB_STATE = 0x0E,
    PB_STREAMED = 0x10,
    PB_VOLUMES = 0x12,
    PB_DELAY = 0x36,
    PB_UPDATE_COUNTS = 0x44,
    PB_UPDATES = 0x4E,
    PB_LAST_VALUES = 0x52,
    PB_ENVELOPE = 0x64,
    PB_LOOPED = 0x6E,
    PB_FORMAT = 0x70,
    PB_LOOP = 0x72,
    PB_END = 0x76,
    PB_CURRENT = 0x7A,
    PB_COEFFICIENTS = 0x7E,
    PB_HEADER = 0xA0,
    PB_HISTORY = 0xA2,
    PB_RATIO = 0xA6,
    PB_FRACTION = 0xAA,
    PB_LAST_SAMPLES = 0xAC,
    PB_LOOP_HEADER = 0xB4,
    PB_LOOP_HISTORY = 0xB6,
    PB_LOW_PASS = 0xBA,
    PB_LOOP_COUNT = 0xC2,
};

enum { FORMAT_ADPCM = 0x00, FORMAT_16_BIT = 0x0A, FORMAT_8_BIT = 0x19 };

// Reads the next samples of a voice from auxiliary memory. Addresses count samples, or nibbles
// for ADPCM, where each group of 16 begins with a two-nibble header.
static void read_samples(guest pb, s16 *out, u32 count) {
    u32 at = load_u32(pb + PB_CURRENT), end = load_u32(pb + PB_END);
    u32 format = load_u16(pb + PB_FORMAT);
    u32 header = load_u16(pb + PB_HEADER);
    s32 y1 = load_s16(pb + PB_HISTORY), y2 = load_s16(pb + PB_HISTORY + 2);
    while (count) {
        if (at > end) {
            if (!load_u16(pb + PB_LOOPED)) {
                store_u16(pb + PB_STATE, 0);
                __builtin_memset(out, 0, count * 2);
                break;
            }
            at = load_u32(pb + PB_LOOP);
            end = load_u32(pb + PB_END);
            header = load_u16(pb + PB_LOOP_HEADER);
            if (load_u16(pb + PB_STREAMED)) {
                store_u16(pb + PB_LOOP_COUNT, load_u16(pb + PB_LOOP_COUNT) + 1);
            } else {
                y1 = load_s16(pb + PB_LOOP_HISTORY);
                y2 = load_s16(pb + PB_LOOP_HISTORY + 2);
            }
            if (at > end) { // damaged settings
                __builtin_memset(out, 0, count * 2);
                break;
            }
        }
        if (format == FORMAT_ADPCM) {
            if ((at & 15) < 2) {
                header = *aram_at(at >> 1 & ~7u);
                at = (at & ~15u) + 2;
            }
            u32 run = min_u32(min_u32(16 - (at & 15), count), max_u32(end + 1, at + 1) - at);
            s32 scale = 1 << (header & 15);
            guest c = pb + PB_COEFFICIENTS + (header >> 4 & 7) * 4;
            s32 c1 = load_s16(c), c2 = load_s16(c + 2);
            const u8 *bytes = aram_at(at >> 1 & ~7u);
            for (u32 n = at & 15, stop = n + run; n < stop; n++) {
                s32 nibble = (s32)((u32)bytes[n >> 1] << (24 + (n & 1) * 4)) >> 28;
                s32 value = clamp16(nibble * scale + ((0x400 + c1 * y1 + c2 * y2) >> 11));
                y2 = y1;
                y1 = value;
                *out++ = value;
            }
            at += run;
            count -= run;
        } else if (format == FORMAT_16_BIT) {
            const u8 *bytes = aram_at(at * 2);
            *out++ = (s16)(bytes[0] << 8 | bytes[1]);
            at++;
            count--;
        } else {
            *out++ = (s16)(*aram_at(at) << 8);
            at++;
            count--;
        }
    }
    store_u32(pb + PB_CURRENT, at);
    store_u16(pb + PB_HEADER, header);
    store_s16(pb + PB_HISTORY, y1);
    store_s16(pb + PB_HISTORY + 2, y2);
}

// Weights of four neighbouring samples at 128 positions between the middle two. The console had
// these in ROM, in three grades of smoothness. The ones here come from the usual family of cubic
// filters: B-spline, Mitchell-Netravali and Catmull-Rom.
static s16 weights[3][128][4];

static void make_weights(void) {
    static const f32 blur[3] = { 1.0f, 1.0f / 3, 0.0f };
    for (u32 kind = 0; kind < 3; kind++) {
        f32 b = blur[kind], c = (1 - b) / 2;
        for (u32 i = 0; i < 128; i++) {
            f32 f = i / 128.0f;
            for (u32 tap = 0; tap < 4; tap++) {
                f32 x = tap == 0 ? 1 + f : tap == 1 ? f : tap == 2 ? 1 - f : 2 - f;
                f32 w = x < 1 ? ((12 - 9 * b - 6 * c) * x * x * x + (-18 + 12 * b + 6 * c) * x * x + (6 - 2 * b)) / 6
                              : ((-b - 6 * c) * x * x * x + (6 * b + 30 * c) * x * x + (-12 * b - 48 * c) * x +
                                 (8 * b + 24 * c)) / 6;
                weights[kind][i][tap] = clamp16((s32)(w * 32768.0f));
            }
        }
    }
}

// Produces one part of a voice at 32 kHz.
static void resample(guest pb, s16 *out) {
    enum { NONE = 2, LINEAR = 1 };
    u32 kind = load_u16(pb + PB_SOURCE_KIND);
    if (kind == NONE) {
        read_samples(pb, out, PART);
        for (u32 i = 0; i < 4; i++) {
            store_s16(pb + PB_LAST_SAMPLES + i * 2, out[PART - 4 + i]);
        }
        return;
    }
    u32 ratio = min_u32(load_u32(pb + PB_RATIO), 0x40000);
    u32 position = load_u16(pb + PB_FRACTION);
    u32 needed = (position + ratio * PART) >> 16;
    s16 in[4 + 4 * PART + 8];
    for (u32 i = 0; i < 4; i++) {
        in[i] = load_s16(pb + PB_LAST_SAMPLES + i * 2);
    }
    read_samples(pb, in + 4, needed);
    if (kind == LINEAR) {
        for (u32 i = 0; i < PART; i++) {
            position += ratio;
            const s16 *at = in + (position >> 16) + 1;
            s32 f = (position & 0xFFFF) >> 1;
            out[i] = (at[0] * (0x8000 - f) + at[1] * f) >> 15;
        }
    } else {
        const s16(*w)[4] = weights[min_u32(load_u16(pb + PB_FILTER_KIND), 2)];
        for (u32 i = 0; i < PART; i++) {
            position += ratio;
            v128_t products = wasm_i32x4_dot_i16x8(wasm_v128_load64_zero(in + (position >> 16)),
                                                   wasm_v128_load64_zero(w[(position & 0xFFFF) >> 9]));
            out[i] = clamp16((wasm_i32x4_extract_lane(products, 0) + wasm_i32x4_extract_lane(products, 1)) >> 15);
        }
    }
    store_u16(pb + PB_FRACTION, position);
    for (u32 i = 0; i < 4; i++) {
        store_s16(pb + PB_LAST_SAMPLES + i * 2, in[needed + i]);
    }
}

// Multiplies by a volume that changes by `step` with every sample.
static inline v128_t scale4(const s16 *in, v128_t volume) {
    return wasm_i32x4_shr(wasm_i32x4_mul(wasm_i32x4_load16x4(in), volume), 15);
}

static inline v128_t ramp4(s32 volume, s32 step) {
    return wasm_i32x4_make(volume, volume + step, volume + 2 * step, volume + 3 * step);
}

static void apply_envelope(guest pb, s16 *samples) {
    s32 volume = load_u16(pb + PB_ENVELOPE), step = load_s16(pb + PB_ENVELOPE + 2);
    v128_t v = ramp4(volume, step), step4 = wasm_i32x4_splat(step * 4);
    for (u32 i = 0; i < PART; i += 8) {
        v128_t a = scale4(samples + i, v);
        v = wasm_i32x4_add(v, step4);
        v128_t b = scale4(samples + i + 4, v);
        v = wasm_i32x4_add(v, step4);
        wasm_v128_store(samples + i, wasm_i16x8_narrow_i32x4(a, b));
    }
    store_u16(pb + PB_ENVELOPE, volume + step * PART);
}

static void low_pass(guest pb, s16 *samples) {
    s32 last = load_s16(pb + PB_LOW_PASS + 2);
    s32 a = load_u16(pb + PB_LOW_PASS + 4), b = load_u16(pb + PB_LOW_PASS + 6);
    for (u32 i = 0; i < PART; i++) {
        samples[i] = last = clamp16((a * samples[i] + b * last) >> 15);
    }
    store_s16(pb + PB_LOW_PASS + 2, last);
}

// In the order of the volumes in the voice block, each followed by its change per sample.
static const struct {
    u8 bus, channel, last; // `last` is an index into the last values
    u16 on, ramp;
} OUTPUTS[] = {
    { MAIN, LEFT, 0, 0x0001, 0x0008 },     { MAIN, RIGHT, 3, 0x0002, 0x0008 },
    { AUX_A, LEFT, 1, 0x0010, 0x0040 },    { AUX_A, RIGHT, 4, 0x0020, 0x0040 },
    { AUX_B, LEFT, 2, 0x0200, 0x0800 },    { AUX_B, RIGHT, 5, 0x0400, 0x0800 },
    { AUX_B, SURROUND, 8, 0x1000, 0x2000 }, { MAIN, SURROUND, 6, 0x0004, 0x0008 },
    { AUX_A, SURROUND, 7, 0x0080, 0x0100 },
};

static void mix_part(guest pb, const s16 *const samples[3], u32 part) {
    u32 mixer = load_u16(pb + PB_MIXER);
    for (u32 i = 0; i < ARRAY_COUNT(OUTPUTS); i++) {
        if (!(mixer & OUTPUTS[i].on)) {
            continue;
        }
        const s16 *in = samples[OUTPUTS[i].channel];
        s32 *out = bus[OUTPUTS[i].bus][OUTPUTS[i].channel] + part * PART;
        guest settings = pb + PB_VOLUMES + i * 4;
        s32 volume = load_u16(settings);
        s32 step = mixer & OUTPUTS[i].ramp ? load_s16(settings + 2) : 0;
        v128_t v = ramp4(volume, step), step4 = wasm_i32x4_splat(step * 4);
        for (u32 n = 0; n < PART; n += 4) {
            wasm_v128_store(out + n, wasm_i32x4_add(wasm_v128_load(out + n), scale4(in + n, v)));
            v = wasm_i32x4_add(v, step4);
        }
        // The library fades this value out when it stops the voice, which avoids a click.
        store_s16(pb + PB_LAST_VALUES + OUTPUTS[i].last * 2, in[PART - 1] * (volume + step * (PART - 1)) >> 15);
        store_u16(settings, volume + step * PART);
    }
}

// Delays one ear by up to 32 samples. The delay moves to a new value by one sample per part.
static void delay(guest pb, const s16 *samples, s16 *left, s16 *right) {
    guest settings = pb + PB_DELAY, buffer = load_u32(settings + 2);
    s16 line[2 * PART];
    for (u32 i = 0; i < PART; i++) {
        line[i] = load_s16(buffer + i * 2);
        line[PART + i] = samples[i];
        store_s16(buffer + i * 2, samples[i]);
    }
    for (u32 ear = 0; ear < 2; ear++) {
        u32 shift = min_u32(load_u16(settings + 6 + ear * 2), PART), target = load_u16(settings + 10 + ear * 2);
        __builtin_memcpy(ear ? right : left, line + PART - shift, PART * 2);
        store_u16(settings + 6 + ear * 2, shift < target ? shift + 1 : shift > target ? shift - 1 : shift);
    }
}

static void run_voice(guest pb) {
    guest update = load_u32(pb + PB_UPDATES);
    for (u32 part = 0; part < PARTS; part++) {
        for (u32 n = load_u16(pb + PB_UPDATE_COUNTS + part * 2); n; n--, update += 4) {
            store_u16(pb + load_u16(update) * 2, load_u16(update + 2));
        }
        if (load_u16(pb + PB_STATE) != 1) {
            continue;
        }
        s16 samples[PART], left[PART], right[PART];
        resample(pb, samples);
        apply_envelope(pb, samples);
        if (load_u16(pb + PB_LOW_PASS)) {
            low_pass(pb, samples);
        }
        if (load_u16(pb + PB_DELAY)) {
            delay(pb, samples, left, right);
            mix_part(pb, (const s16 *const[]){ left, right, samples }, part);
        } else {
            mix_part(pb, (const s16 *const[]){ samples, samples, samples }, part);
        }
    }
}

// ---- Buffers in guest memory hold one channel after the other ----

static inline v128_t load_guest4(guest g) {
    v128_t v = wasm_v128_load(host_bytes(g, 16));
    return wasm_i32x4_shuffle(v, v, 3, 2, 1, 0);
}

static void store_channel(guest to, const s32 *from) {
    port_touched(to, SAMPLES * 4);
    for (u32 i = 0; i < SAMPLES; i += 4) {
        v128_t v = wasm_v128_load(from + i);
        wasm_v128_store(host_bytes(to + i * 4, 16), wasm_i32x4_shuffle(v, v, 3, 2, 1, 0));
    }
}

static void add_channel(s32 *to, guest from) {
    for (u32 i = 0; i < SAMPLES; i += 4) {
        wasm_v128_store(to + i, wasm_i32x4_add(wasm_v128_load(to + i), load_guest4(from + i * 4)));
    }
}

static void add_channel_scaled(s32 *to, guest from, s32 volume) {
    if (volume) {
        for (u32 i = 0; i < SAMPLES; i++) {
            to[i] += (s32)((s64)(s32)load_u32(from + i * 4) * volume >> 15);
        }
    }
}

#define CHANNEL_BYTES (SAMPLES * 4)

// ---- Commands ----

enum {
    LOAD_STUDIO = 0,
    MIX_INPUT = 1,
    SET_VOICE_LIST = 2,
    PROCESS_VOICES = 3,
    PROCESS_AUX_A = 4,
    PROCESS_AUX_B = 5,
    STORE_STUDIO = 6,
    MIX_MASTER = 9,
    LOAD_COMMANDS = 13,
    OUTPUT = 14,
    END = 15,
    PROCESS_AUX_B_REAR = 16,
    MIX_SURROUND = 17,
    COMPRESS = 18,
};

// Every channel starts with what is left of voices that stopped, which fades out.
static void load_studio(guest settings) {
    for (u32 b = 0; b < 3; b++) {
        for (u32 c = 0; c < 3; c++, settings += 6) {
            s32 value = load_u32(settings), step = load_s16(settings + 4);
            v128_t v = ramp4(value, value ? step : 0), step4 = wasm_i32x4_splat(value ? step * 4 : 0);
            for (u32 i = 0; i < SAMPLES; i += 4) {
                wasm_v128_store(bus[b][c] + i, v);
                v = wasm_i32x4_add(v, step4);
            }
        }
    }
}

// Lowers the volume for a few frames after a peak. The table has 11 ramps down and 10 back up.
static void compress(s32 limit, u32 release, guest table) {
    STATE static u32 position;
    BOOL32 peak = FALSE;
    for (u32 i = 0; i < SAMPLES && !peak; i++) {
        s32 l = bus[MAIN][LEFT][i], r = bus[MAIN][RIGHT][i];
        peak = l > limit || l < -limit || r > limit || r < -limit;
    }
    u32 ramp;
    if (peak) {
        ramp = position;
        position = release;
    } else if (position) {
        ramp = 11 + --position;
    } else {
        return;
    }
    table += ramp * SAMPLES * 2;
    for (u32 i = 0; i < SAMPLES; i++, table += 2) {
        s32 scale = load_u16(table);
        bus[MAIN][LEFT][i] = (s32)((s64)bus[MAIN][LEFT][i] * scale >> 15);
        bus[MAIN][RIGHT][i] = (s32)((s64)bus[MAIN][RIGHT][i] * scale >> 15);
    }
}

void port_dsp_run(guest command) {
    guest voice = 0;
    if (!weights[0][0][1]) {
        make_weights();
    }
    for (;;) {
        u32 kind = load_u16(command);
        guest a = load_u32(command + 2), b = load_u32(command + 6);
        switch (kind) {
        case LOAD_STUDIO:
            load_studio(a);
            command += 6;
            break;
        case MIX_INPUT:
            for (u32 i = 0; i < 3; i++) {
                for (u32 c = 0; c < 3; c++) {
                    add_channel_scaled(bus[i][c], a + c * CHANNEL_BYTES, load_s16(command + 6 + i * 2));
                }
            }
            command += 12;
            break;
        case SET_VOICE_LIST:
            voice = a;
            command += 6;
            break;
        case PROCESS_VOICES:
            for (; voice; voice = load_u32(voice + PB_NEXT)) {
                run_voice(voice);
            }
            command += 2;
            break;
        case PROCESS_AUX_A:
        case PROCESS_AUX_B:
            // The game's reverb works on a frame while the next one is mixed.
            for (u32 c = 0; c < 3; c++) {
                store_channel(a + c * CHANNEL_BYTES, bus[kind == PROCESS_AUX_A ? AUX_A : AUX_B][c]);
                add_channel(bus[MAIN][c], b + c * CHANNEL_BYTES);
            }
            command += 10;
            break;
        case PROCESS_AUX_B_REAR:
            for (u32 c = 0; c < 2; c++) {
                store_channel(a + c * CHANNEL_BYTES, bus[AUX_B][c]);
                add_channel(bus[MAIN][c], b + c * CHANNEL_BYTES);
            }
            command += 10;
            break;
        case STORE_STUDIO:
            for (u32 c = 0; c < 3; c++) {
                store_channel(a + c * CHANNEL_BYTES, bus[MAIN][c]);
            }
            command += 6;
            break;
        case MIX_SURROUND:
            // Out of phase on both sides, which a surround decoder sends to the rear speaker.
            for (u32 i = 0; i < SAMPLES; i++) {
                s32 value = load_u32(a + i * 4);
                bus[MAIN][LEFT][i] = -value;
                bus[MAIN][RIGHT][i] = value;
                bus[MAIN][SURROUND][i] = 0;
            }
            command += 6;
            break;
        case MIX_MASTER:
            for (u32 c = 0; c < 3; c++) {
                add_channel(bus[MAIN][c], a + c * CHANNEL_BYTES);
            }
            command += 6;
            break;
        case COMPRESS:
            compress(load_u16(command + 2), load_u16(command + 4), b);
            command += 10;
            break;
        case OUTPUT:
            store_channel(a, bus[MAIN][SURROUND]);
            for (u32 i = 0; i < SAMPLES; i++) {
                store_s16(b + i * 4, clamp16(bus[MAIN][RIGHT][i]));
                store_s16(b + i * 4 + 2, clamp16(bus[MAIN][LEFT][i]));
            }
            command += 10;
            break;
        case LOAD_COMMANDS:
            command = a;
            break;
        default:
            return;
        }
    }
}

// ---- Streamed music: 48 kHz stereo in blocks of 32 bytes, each with 28 samples per side ----

#define BLOCK 32
#define BLOCK_SAMPLES 28
#define CHUNK 0x4000
#define CHUNKS 4
#define FRAME_SIZE 915 // how many bytes play in one frame

// The page answers with stream_data when it has copied the bytes to `to`, for which it has the time
// of so many frames.
IMPORT("stream_read") void js_stream_read(u32 serial, u32 disc_offset, u32 length, u8 *to, u32 frames);

STATE static struct {
    u32 serial, offset, length;
    u32 requested, arrived, used; // bytes
    BOOL32 active, playing, waiting;
    s32 left, right; // volumes
    s32 history[2][2];
    s16 samples[BLOCK_SAMPLES][2];
    u32 next_sample;
} stream;
static u8 stream_buffer[CHUNK * CHUNKS] OWN_PAGES; // the page writes to it, see state_expect()

static void request_stream(void) {
    if (stream.active && !stream.waiting && stream.requested < stream.length &&
        stream.requested + CHUNK - stream.used <= sizeof(stream_buffer)) {
        // The music in the buffer lasts twice as long as this. So it grows after the start.
        u32 frames = (stream.arrived - stream.used) / FRAME_SIZE / 2;
        stream.waiting = TRUE;
        js_stream_read(stream.serial, stream.offset + stream.requested, min_u32(CHUNK, stream.length - stream.requested),
                       stream_buffer + stream.requested % sizeof(stream_buffer), frames);
    }
}

EXPORT("stream_data") void stream_data(u32 serial) {
    if (stream.active && serial == stream.serial) {
        stream.waiting = FALSE;
        stream.requested = stream.arrived = min_u32(stream.requested + CHUNK, stream.length);
        request_stream();
    }
}

void port_stream_start(u32 disc_offset, u32 length) {
    u32 serial = stream.serial + 1;
    s32 left = stream.left, right = stream.right;
    BOOL32 playing = stream.playing;
    __builtin_memset(&stream, 0, sizeof(stream));
    stream.serial = serial;
    stream.offset = disc_offset;
    stream.length = length & ~(BLOCK - 1);
    stream.active = TRUE;
    stream.playing = playing;
    stream.left = left;
    stream.right = right;
    stream.next_sample = BLOCK_SAMPLES;
    request_stream();
}

void port_stream_stop(void) {
    stream.active = FALSE;
}

void port_stream_control(u32 playing, u32 left, u32 right) {
    stream.playing = playing;
    stream.left = left + (left >> 7); // full volume is 256
    stream.right = right + (right >> 7);
}

BOOL32 port_stream_finished(void) {
    return !stream.active || stream.used == stream.length;
}

static void decode_block(void) {
    const u8 *block = stream_buffer + stream.used % sizeof(stream_buffer);
    for (u32 side = 0; side < 2; side++) {
        static const s32 FIRST[4] = { 0, 0x3C, 0x73, 0x62 }, SECOND[4] = { 0, 0, -0x34, -0x37 };
        u32 header = block[side], shift = header & 15;
        s32 a = FIRST[header >> 4 & 3], b = SECOND[header >> 4 & 3];
        s32 y1 = stream.history[side][0], y2 = stream.history[side][1];
        for (u32 i = 0; i < BLOCK_SAMPLES; i++) {
            u32 nibble = block[4 + i] >> (side * 4) & 15;
            s32 guess = (a * y1 + b * y2 + 0x20) >> 6;
            guess = guess < -0x200000 ? -0x200000 : guess > 0x1FFFFF ? 0x1FFFFF : guess;
            s32 value = ((s16)(nibble << 12) >> shift) * 64 + guess;
            y2 = y1;
            y1 = value;
            stream.samples[i][side] = clamp16(value >> 6);
        }
        stream.history[side][0] = y1;
        stream.history[side][1] = y2;
    }
    stream.used += BLOCK;
}

static void add_stream(s16 *out, u32 count) {
    if (!stream.active || !stream.playing) {
        return;
    }
    while (count) {
        if (stream.next_sample == BLOCK_SAMPLES) {
            if (stream.used == stream.arrived) {
                break; // the end, or the disc is too slow
            }
            decode_block();
            stream.next_sample = 0;
        }
        u32 run = min_u32(count, BLOCK_SAMPLES - stream.next_sample);
        for (u32 i = 0; i < run; i++, out += 2) {
            const s16 *in = stream.samples[stream.next_sample + i];
            out[0] = clamp16(out[0] + (in[0] * stream.left >> 8));
            out[1] = clamp16(out[1] + (in[1] * stream.right >> 8));
        }
        stream.next_sample += run;
        count -= run;
    }
    request_stream();
}

// ---- Output ----

#define OUTPUT_ROOM 8192 // samples per side, about ten frames

static s16 output[OUTPUT_ROOM][2];
static u32 output_count;

// Three output samples for two input samples. A windowed sine with 48 taps at 96 kHz, cut at
// 14.8 kHz, split into the three positions that occur.
#define TAPS 16
static const s16 UPSAMPLE[3][TAPS] = {
    { -6, 53, -204, 548, -1181, 2208, -3881, 7953, 29092, -2047, 49, 419, -413, 264, -120, 34 },
    { 4, 4, -82, 353, -1025, 2474, -5787, 20443, 20443, -5787, 2474, -1025, 353, -82, 4, 4 },
    { 34, -120, 264, -413, 419, 49, -2047, 29092, 7953, -3881, 2208, -1181, 548, -204, 53, -6 },
};

static s32 filter(const s16 *in, const s16 *taps) {
    v128_t sum = wasm_i32x4_add(wasm_i32x4_dot_i16x8(wasm_v128_load(in), wasm_v128_load(taps)),
                                wasm_i32x4_dot_i16x8(wasm_v128_load(in + 8), wasm_v128_load(taps + 8)));
    sum = wasm_i32x4_add(sum, wasm_i32x4_shuffle(sum, sum, 2, 3, 0, 1));
    return clamp16((wasm_i32x4_extract_lane(sum, 0) + wasm_i32x4_extract_lane(sum, 1) + 0x4000) >> 15);
}

// Takes `count` pairs of samples at 32 kHz, right before left, or silence if `samples` is 0.
void port_audio_output(guest samples, u32 count) {
    STATE static s16 line[2][TAPS + 512]; // the start repeats the end of the last call
    STATE static u32 phase;               // position in the input, in thirds of a sample
    count = min_u32(count, 512);
    for (u32 i = 0; i < count; i++) {
        line[1][TAPS + i] = samples ? load_s16(samples + i * 4) : 0;
        line[0][TAPS + i] = samples ? load_s16(samples + i * 4 + 2) : 0;
    }
    u32 made = 0;
    s16(*out)[2] = output + output_count;
    for (; phase < count * 3 && output_count + made < OUTPUT_ROOM; phase += 2, made++) {
        // The window of 16 samples ends just before position `phase / 3 + 1`.
        u32 at = phase / 3 + 1;
        const s16 *taps = UPSAMPLE[2 - phase % 3];
        out[made][0] = filter(line[0] + at, taps);
        out[made][1] = filter(line[1] + at, taps);
    }
    phase = phase >= count * 3 ? phase - count * 3 : 0;
    __builtin_memmove(line[0], line[0] + count, TAPS * 2);
    __builtin_memmove(line[1], line[1] + count, TAPS * 2);
    add_stream(out[0], made);
    output_count += made;
}

// How many pairs of samples the last frames have made, left before right. The page copies them
// before the next frame.
EXPORT("audio_take") u32 audio_take(void) {
    u32 count = output_count;
    output_count = 0;
    return count;
}

EXPORT("audio_buffer") s16 *audio_buffer(void) {
    return output[0];
}
