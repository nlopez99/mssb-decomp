// Decodes the console's texture formats and keeps the results in WebGL textures.
#include "gpu.h"

// ---- Formats ----

enum { I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CI4 = 8, CI8, CI14, CMPR = 14 };

typedef struct Format {
    u8 width, height, bytes; // of one tile
} Format;

static const Format formats[16] = {
    [I4] = { 8, 8, 32 },     [I8] = { 8, 4, 32 },     [IA4] = { 8, 4, 32 },  [IA8] = { 4, 4, 32 },
    [RGB565] = { 4, 4, 32 }, [RGB5A3] = { 4, 4, 32 }, [RGBA8] = { 4, 4, 64 }, [CI4] = { 8, 8, 32 },
    [CI8] = { 8, 4, 32 },    [CI14] = { 4, 4, 32 },   [CMPR] = { 8, 8, 32 },
};

// What the page receives. All but the last lose nothing, except CMPR in 16 bits.
enum { OUT_RGBA8, OUT_LUMINANCE_ALPHA, OUT_RGB565, OUT_RGB5A1, OUT_DXT1 };

static BOOL32 has_dxt1, full_color;

EXPORT("gpu_set_texture_options") void gpu_set_texture_options(u32 dxt1, u32 full) {
    has_dxt1 = dxt1;
    full_color = full;
}

#define REVERSE_BYTES 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0

// Eight consecutive guest bytes in guest order, in the low half. `p` is their upper end.
static inline v128_t row_bytes(const u8 *p) {
    v128_t v = wasm_v128_load64_zero(p - 8);
    return wasm_i8x16_shuffle(v, v, 7, 6, 5, 4, 3, 2, 1, 0, 8, 8, 8, 8, 8, 8, 8, 8);
}

// The same as four 16-bit values.
static inline v128_t row_shorts(const u8 *p) {
    v128_t v = wasm_v128_load64_zero(p - 8);
    return wasm_i16x8_shuffle(v, v, 3, 2, 1, 0, 4, 4, 4, 4);
}

// Eight 4-bit values, one per byte.
static inline v128_t row_nibbles(const u8 *p) {
    v128_t v = wasm_v128_load32_zero(p - 4);
    v128_t pairs = wasm_i8x16_shuffle(v, v, 3, 3, 2, 2, 1, 1, 0, 0, 8, 8, 8, 8, 8, 8, 8, 8);
    const v128_t odd = wasm_u16x8_const_splat(0xFF00);
    return wasm_v128_bitselect(wasm_v128_and(pairs, wasm_u8x16_const_splat(15)), wasm_u8x16_shr(pairs, 4), odd);
}

static inline v128_t widen_nibbles(v128_t v) {
    return wasm_v128_or(v, wasm_i8x16_shl(v, 4));
}

static inline v128_t interleave(v128_t a, v128_t b) {
    return wasm_i8x16_shuffle(a, b, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
}

// 32-bit lanes hold RGB5A3 values; the result is RGBA in byte order.
static inline v128_t expand_rgb5a3(v128_t v) {
    const v128_t m5 = wasm_u32x4_const_splat(31), m4 = wasm_u32x4_const_splat(15);
#define LANE(shift, mask) wasm_v128_and(wasm_u32x4_shr(v, shift), mask)
#define WIDEN5(x) wasm_v128_or(wasm_i32x4_shl(x, 3), wasm_u32x4_shr(x, 2))
#define WIDEN4(x) wasm_v128_or(wasm_i32x4_shl(x, 4), x)
    v128_t r = LANE(10, m5), g = LANE(5, m5), b = LANE(0, m5);
    v128_t solid = wasm_v128_or(wasm_v128_or(WIDEN5(r), wasm_i32x4_shl(WIDEN5(g), 8)),
                                wasm_v128_or(wasm_i32x4_shl(WIDEN5(b), 16), wasm_u32x4_const_splat(0xFF000000)));
    v128_t a = LANE(12, wasm_u32x4_const_splat(7));
    a = wasm_v128_or(wasm_v128_or(wasm_i32x4_shl(a, 5), wasm_i32x4_shl(a, 2)), wasm_u32x4_shr(a, 1));
    r = LANE(8, m4);
    g = LANE(4, m4);
    b = LANE(0, m4);
    v128_t clear = wasm_v128_or(wasm_v128_or(WIDEN4(r), wasm_i32x4_shl(WIDEN4(g), 8)),
                                wasm_v128_or(wasm_i32x4_shl(WIDEN4(b), 16), wasm_i32x4_shl(a, 24)));
    return wasm_v128_bitselect(solid, clear, wasm_i32x4_shr(wasm_i32x4_shl(v, 16), 31));
#undef LANE
}

static inline v128_t expand_rgb565(v128_t v) {
    const v128_t m5 = wasm_u32x4_const_splat(31), m6 = wasm_u32x4_const_splat(63);
    v128_t r = wasm_v128_and(wasm_u32x4_shr(v, 11), m5), g = wasm_v128_and(wasm_u32x4_shr(v, 5), m6), b = wasm_v128_and(v, m5);
    g = wasm_v128_or(wasm_i32x4_shl(g, 2), wasm_u32x4_shr(g, 4));
    return wasm_v128_or(wasm_v128_or(WIDEN5(r), wasm_i32x4_shl(g, 8)),
                        wasm_v128_or(wasm_i32x4_shl(WIDEN5(b), 16), wasm_u32x4_const_splat(0xFF000000)));
}

static inline v128_t expand_ia8(v128_t v) {
    v128_t i = wasm_v128_and(v, wasm_u32x4_const_splat(255));
    v128_t color = wasm_i32x4_mul(i, wasm_u32x4_const_splat(0x010101));
    return wasm_v128_or(color, wasm_i32x4_shl(wasm_u32x4_shr(v, 8), 24));
}

// ---- Palettes ----

STATE static Source palettes[1024]; // by position in texture memory

void texture_load_palette(void) {
    guest from = (gpu.bp[0x64] & 0x1FFFFF) << 5 & GUEST_MASK;
    u32 bytes = bits(gpu.bp[0x65], 10, 11) * 32;
    Source *source = &palettes[gpu.bp[0x65] & 0x3FF];
    u32 hash = source->hash;
    if (source->address != from || source->size != bytes) {
        source_set(source, from, bytes);
    } else {
        source_changed(source);
    }
    if (source->hash != hash) {
        gpu.dirty |= DIRTY_TEXTURES;
    }
}

// Colors of the palette in use, as 16-bit values or RGBA.
static u32 colors[0x4000];
static u16 short_colors[0x4000];

// Returns the output format for a texture with this palette.
static u32 expand_palette(const Source *source, u32 format, u32 count) {
    u32 entries = min_u32(count, source->size / 2);
    const u8 *p = host_bytes(source->address, 0);
    u32 out = format == 0 ? OUT_LUMINANCE_ALPHA : format == 1 ? OUT_RGB565 : OUT_RGB5A1;
    for (u32 i = 0; i < count; i++) {
        short_colors[i] = i < entries ? *(const u16 *)(p - 2 * i - 2) : 0;
        if (format == 2 && i < entries && !(short_colors[i] & 0x8000)) {
            out = OUT_RGBA8;
        }
    }
    if (out == OUT_RGB5A1) {
        for (u32 i = 0; i < count; i++) {
            short_colors[i] = short_colors[i] << 1 | 1;
        }
    }
    for (u32 i = 0; out == OUT_RGBA8 && i < count; i += 4) {
        wasm_v128_store(colors + i, expand_rgb5a3(wasm_u32x4_load16x4(short_colors + i)));
    }
    return out;
}

// ---- Tiles ----

static void decode_cmpr_block(const u8 *p, u32 pitch, u16 *out, BOOL32 alpha) {
    u32 a = *(const u16 *)(p - 2), b = *(const u16 *)(p - 4), indices = *(const u32 *)(p - 8);
    u32 ar = a >> 11, ag = a >> 5 & 63, ab = a & 31, br = b >> 11, bg = b >> 5 & 63, bb = b & 31;
    u32 c[4] = { a, b };
    if (a > b) {
        c[2] = (5 * ar + 3 * br + 4) >> 3 << 11 | (5 * ag + 3 * bg + 4) >> 3 << 5 | (5 * ab + 3 * bb + 4) >> 3;
        c[3] = (3 * ar + 5 * br + 4) >> 3 << 11 | (3 * ag + 5 * bg + 4) >> 3 << 5 | (3 * ab + 5 * bb + 4) >> 3;
    } else {
        c[2] = c[3] = (ar + br) >> 1 << 11 | (ag + bg) >> 1 << 5 | (ab + bb) >> 1;
    }
    if (alpha) {
        for (u32 i = 0; i < 4; i++) {
            c[i] = (c[i] & 0xFFC0) | (c[i] & 31) << 1 | (i < 3 || a > b);
        }
    }
    for (u32 y = 0; y < 4; y++, out += pitch) {
        for (u32 x = 0; x < 4; x++, indices <<= 2) {
            out[x] = c[indices >> 30];
        }
    }
}

static u64 cmpr_to_dxt1(const u8 *p) {
    u64 ends = *(const u16 *)(p - 2) | (u32) * (const u16 *)(p - 4) << 16;
    u32 v = *(const u32 *)(p - 8);
    // The first pixel moves from the highest bits to the lowest. Rows are bytes in both.
    v = v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
    v = (v >> 6 & 0x03030303) | (v >> 2 & 0x0C0C0C0C) | (v << 2 & 0x30303030) | (v << 6 & 0xC0C0C0C0);
    return ends | (u64)v << 32;
}

// Whether any pixel of a CMPR image is transparent.
static BOOL32 cmpr_has_alpha(const u8 *p, u32 blocks) {
    for (; blocks--; p -= 8) {
        if (*(const u16 *)(p - 2) <= *(const u16 *)(p - 4)) {
            u32 v = *(const u32 *)(p - 8);
            if (v & v >> 1 & 0x55555555) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOL32 rgb5a3_has_alpha(const u8 *p, u32 bytes) {
    v128_t all = wasm_i32x4_const_splat(-1);
    for (u32 i = 0; i < bytes; i += 16) {
        all = wasm_v128_and(all, wasm_v128_load(p - i - 16));
    }
    return wasm_i16x8_bitmask(all) != 0xFF;
}

static u32 output_size(u32 format) {
    return format == OUT_RGBA8 ? 4 : 2;
}

// Decode one row of tiles. `p` is the upper end of the first tile, `pitch` counts pixels, or
// blocks for DXT1.
static void decode_tiles(u32 format, u32 target, const u8 *p, u32 tiles, u32 pitch, u8 *out) {
    const Format *f = &formats[format];
    u32 step = f->width * output_size(target);
    u32 line = pitch * output_size(target);
#define TILES(LINES, LINE_BYTES, ...)                                                                                  \
    for (u32 t = 0; t < tiles; t++, p -= f->bytes, out += step) {                                                      \
        const u8 *in = p;                                                                                              \
        u8 *to = out;                                                                                                  \
        for (u32 y = 0; y < LINES; y++, in -= LINE_BYTES, to += line) {                                                \
            __VA_ARGS__                                                                                                \
        }                                                                                                              \
    }                                                                                                                  \
    break;
    switch (format) {
    case I4:
        TILES(8, 4, v128_t v = widen_nibbles(row_nibbles(in)); wasm_v128_store(to, interleave(v, v));)
    case I8:
        TILES(4, 8, v128_t v = row_bytes(in); wasm_v128_store(to, interleave(v, v));)
    case IA4:
        TILES(4, 8, v128_t v = row_bytes(in);
              v128_t i = widen_nibbles(wasm_v128_and(v, wasm_u8x16_const_splat(15)));
              v128_t a = widen_nibbles(wasm_u8x16_shr(v, 4)); wasm_v128_store(to, interleave(i, a));)
    case IA8:
    case RGB565:
        // The value in the console's byte order is the value that WebGL wants in this machine's.
        TILES(4, 8, wasm_v128_store64_lane(to, row_shorts(in), 0);)
    case RGB5A3:
        if (target == OUT_RGB5A1) {
            TILES(4, 8, v128_t v = wasm_v128_or(wasm_i16x8_shl(row_shorts(in), 1), wasm_u16x8_const_splat(1));
                  wasm_v128_store64_lane(to, v, 0);)
        }
        TILES(4, 8, wasm_v128_store(to, expand_rgb5a3(wasm_u32x4_extend_low_u16x8(row_shorts(in))));)
    case RGBA8:
        TILES(4, 8, wasm_v128_store(to, wasm_i8x16_shuffle(row_bytes(in), row_bytes(in - 32), 1, 16, 17, 0, 3, 18, 19, 2, 5, 20,
                                                           21, 4, 7, 22, 23, 6));)
#define LOOK_UP(LINES, LINE_BYTES, count, index)                                                                       \
    if (target == OUT_RGBA8) {                                                                                         \
        TILES(LINES, LINE_BYTES, for (u32 x = 0; x < count; x++) { ((u32 *)to)[x] = colors[index]; })                  \
    }                                                                                                                  \
    TILES(LINES, LINE_BYTES, for (u32 x = 0; x < count; x++) { ((u16 *)to)[x] = short_colors[index]; })
    case CI4:
        LOOK_UP(8, 4, 8, in[-1 - (s32)(x >> 1)] >> (x & 1 ? 0 : 4) & 15)
    case CI8:
        LOOK_UP(4, 8, 8, in[-1 - (s32)x])
    case CI14:
        LOOK_UP(4, 8, 4, *(const u16 *)(in - 2 - 2 * x) & 0x3FFF)
    case CMPR:
        for (u32 t = 0; t < tiles; t++, p -= 32) {
            for (u32 block = 0; block < 4; block++) {
                u32 x = block & 1, y = block >> 1;
                if (target == OUT_DXT1) {
                    ((u64 *)out)[y * pitch + t * 2 + x] = cmpr_to_dxt1(p - block * 8);
                } else {
                    decode_cmpr_block(p - block * 8, pitch, (u16 *)out + y * 4 * pitch + t * 8 + x * 4, target == OUT_RGB5A1);
                }
            }
        }
        break;
    }
}

// ---- Cache ----

#define TEXTURES 4096
#define SCRATCH_BYTES 0x80000

typedef struct Texture {
    u32 address, image, levels, palette; // palette is a hash, 0 for none
    Source source;
    u32 used; // frame
    u16 next; // in the same bucket
    u16 state; // 0 free, 1 in use
} Texture;

static Texture textures[TEXTURES]; // the index is the page's name for the texture. 0 is unused.
static u16 buckets[1024];
static u32 texture_count;
static u32 free_hint = 1;
static u16 deleted[TEXTURES]; // to forget after this frame was drawn
static u32 deleted_count;
static u8 scratch[SCRATCH_BYTES + 16] __attribute__((aligned(16)));

static u32 new_texture(void) {
    for (u32 i = 0; i < TEXTURES; i++) {
        u32 id = free_hint;
        free_hint = free_hint % (TEXTURES - 1) + 1;
        if (textures[id].state == 0) {
            textures[id].state = 1;
            textures[id].levels = 0; // set for textures that come from memory
            texture_count++;
            return id;
        }
    }
    return 0;
}

static u32 bucket_of(u32 address, u32 image) {
    return (address >> 5 ^ image * 0x9E3779B1 >> 12) % ARRAY_COUNT(buckets);
}

static void unlink(u32 id) {
    u16 *link = &buckets[bucket_of(textures[id].address, textures[id].image)];
    while (*link != id) {
        link = &textures[*link].next;
    }
    *link = textures[id].next;
}

static void delete_later(u32 id) {
    deleted[deleted_count++] = id;
}

static u32 level_bytes(const Format *f, u32 width, u32 height) {
    return (width + f->width - 1) / f->width * ((height + f->height - 1) / f->height) * f->bytes;
}

static u32 choose_output(u32 image, guest address, u32 bytes, const Source *palette, u32 palette_format) {
    const u8 *p = host_bytes(address, 0);
    u32 format = image >> 20 & 15;
    switch (format) {
    case I4: case I8: case IA4: case IA8:
        return OUT_LUMINANCE_ALPHA;
    case RGB565:
        return OUT_RGB565;
    case RGB5A3:
        return rgb5a3_has_alpha(p, bytes) ? OUT_RGBA8 : OUT_RGB5A1;
    case CI4: case CI8: case CI14:
        return expand_palette(palette, palette_format, format == CI4 ? 16 : format == CI8 ? 256 : 0x4000);
    case CMPR:
        // Transparent pixels in DXT1 are black, which would show at the edges of cutouts.
        if (cmpr_has_alpha(p, bytes / 8)) {
            return OUT_RGB5A1;
        }
        // WebGL wants whole blocks: width and height, less one, end in 3.
        return has_dxt1 && !full_color && (image & 0xC03) == 0xC03 ? OUT_DXT1 : OUT_RGB565;
    }
    return OUT_RGBA8;
}

static void upload(u32 id, u32 image, u32 levels, const Source *palette, u32 palette_format) {
    const Texture *texture = &textures[id];
    u32 format = image >> 20 & 15;
    const Format *f = &formats[format];
    u32 target = choose_output(image, texture->address, texture->source.size, palette, palette_format);
    const u8 *p = host_bytes(texture->address, 0);
    for (u32 level = 0; level < levels; level++) {
        u32 width = max_u32(((image & 0x3FF) + 1) >> level, 1), height = max_u32(((image >> 10 & 0x3FF) + 1) >> level, 1);
        u32 across = (width + f->width - 1) / f->width, down = (height + f->height - 1) / f->height;
        u32 pitch = target == OUT_DXT1 ? across * 2 : across * f->width;
        u32 tile_line = target == OUT_DXT1 ? pitch * 2 * 8 : pitch * f->height * output_size(target);
        u32 batch = max_u32(SCRATCH_BYTES / tile_line, 1);
        for (u32 row = 0; row < down; row += batch) {
            u32 rows = min_u32(batch, down - row);
            for (u32 i = 0; i < rows; i++, p -= across * f->bytes) {
                decode_tiles(format, target, p, across, pitch, scratch + i * tile_line);
            }
            u32 first = row * f->height;
            gl_texture(id, target, level, width, height, first, min_u32(rows * f->height, height - first), pitch, scratch);
        }
    }
}

// ---- Copies of the frame buffer ----

typedef struct Copy {
    guest address;
    u32 bytes, clock;
    u32 texture, width, height; // in pixels of the page's picture
    u32 converted, converted_key, converted_clock; // the same with a palette
    u32 used, made; // the last frames that did so
    u32 first;      // the frame that made it first
} Copy;

static Copy copies[32];

// The game probably makes a copy in every frame if it made the last one this many frames ago.
#define REGULAR 8

// How the page makes a copy.
enum { COPY_COLOR, COPY_INTENSITY, COPY_RED, COPY_ALPHA, COPY_GREEN, COPY_BLUE, COPY_ONCE = 1 << 8 };

// What the game last copied to an address.
static Copy *find_copy(guest address) {
    Copy *newest = NULL;
    for (u32 i = 0; i < ARRAY_COUNT(copies); i++) {
        if (copies[i].texture && copies[i].address == address && (!newest || copies[i].clock > newest->clock)) {
            newest = &copies[i];
        }
    }
    return newest;
}

// The game copies to the same address in several sizes, even in one frame, and the scale of the
// picture can change. Each size has its own texture: the page makes textures at once, but the
// copies only when it draws the whole frame.
static Copy *find_copy_of_size(guest address, u32 width, u32 height) {
    for (u32 i = 0; i < ARRAY_COUNT(copies); i++) {
        Copy *copy = &copies[i];
        if (copy->texture && copy->address == address && copy->width == width && copy->height == height) {
            return copy;
        }
    }
    return NULL;
}

static void drop_copy(Copy *copy) {
    delete_later(copy->texture);
    if (copy->converted) {
        delete_later(copy->converted);
    }
    *copy = (Copy){ 0 };
}

// Also drops the copies that are of no use, because the game wrote something else over them.
static Copy *new_copy(void) {
    Copy *oldest = NULL;
    for (u32 i = 0; i < ARRAY_COUNT(copies); i++) {
        Copy *copy = &copies[i];
        if (copy->texture && gpu.frame - copy->made >= REGULAR && last_written(copy->address, copy->bytes) > copy->clock) {
            drop_copy(copy);
        }
        // Or a free one, if there is any.
        if (!oldest || (oldest->texture && (!copy->texture || copy->used < oldest->used))) {
            oldest = copy;
        }
    }
    if (oldest->texture) {
        drop_copy(oldest);
    }
    return oldest;
}

static s32 scaled(u32 pixels) {
    return (s32)(pixels * gpu.scale + 0.5f);
}

extern void port_written(guest address, u32 size);

// The register write that starts a copy, to a texture or to the television's buffer.
void texture_copy_frame(void) {
    u32 control = gpu.bp[0x52];
    u32 x = bits(gpu.bp[0x49], 0, 10), y = bits(gpu.bp[0x49], 10, 10);
    u32 width = bits(gpu.bp[0x4A], 0, 10) + 1, height = bits(gpu.bp[0x4A], 10, 10) + 1;
    s32 box[4] = { scaled(x), scaled(y), scaled(x + width) - scaled(x), scaled(y + height) - scaled(y) };
    guest address = (gpu.bp[0x4B] & 0x1FFFFF) << 5 & GUEST_MASK;
    BOOL32 half = control >> 9 & 1;
    u32 to_width = scaled(half ? width / 2 : width), to_height = scaled(half ? height / 2 : height);
    Copy *copy = control & 1 << 14 ? NULL : find_copy_of_size(address, to_width, to_height);
    BOOL32 regular = copy && gpu.frame - copy->made < REGULAR;
    if (gpu.skip) {
        gpu.missed_copy |= !(control & 1 << 14) && !regular;
        return;
    }
    if (control & 1 << 14) {
        s32 *op = (s32 *)record_op(OP_PRESENT, 4);
        for (u32 i = 0; i < 4; i++) {
            op[i] = box[i];
        }
    } else {
        static const u8 kinds[16] = { [0] = COPY_RED, [1] = COPY_RED, [2] = COPY_RED, [3] = COPY_RED, [7] = COPY_ALPHA,
                                      [8] = COPY_RED, [9] = COPY_GREEN, [10] = COPY_BLUE };
        u32 format = (control >> 3 & 1) << 3 | (control >> 4 & 7);
        u32 kind = control & 1 << 15 && format < 4 ? COPY_INTENSITY : kinds[format];
        // Bytes per row of tiles times rows of tiles.
        u32 rows = half ? height / 2 : height;
        u32 bytes = (gpu.bp[0x4D] & 0x3FF) * 32 * ((rows + formats[format].height - 1) / max_u32(formats[format].height, 1));
        if (!copy) {
            copy = new_copy();
            copy->address = address;
            copy->texture = new_texture();
            copy->width = to_width;
            copy->height = to_height;
            copy->first = gpu.frame;
            gl_copy_texture(copy->texture, to_width, to_height);
        }
        copy->bytes = bytes;
        port_written(address, bytes);
        copy->clock = write_clock;
        copy->used = copy->made = gpu.frame;
        s32 *op = (s32 *)record_op(OP_COPY, 8);
        op[0] = copy->texture;
        op[1] = kind | (regular ? 0 : COPY_ONCE);
        for (u32 i = 0; i < 4; i++) {
            op[2 + i] = box[i];
        }
        op[6] = to_width;
        op[7] = to_height;
    }
    if (control & 1 << 11) {
        s32 *op = (s32 *)record_op(OP_CLEAR, 7);
        for (u32 i = 0; i < 4; i++) {
            op[i] = box[i];
        }
        // Clearing obeys the write masks.
        u32 masks = (gpu.bp[0x41] >> 3 & 1) | (gpu.bp[0x40] >> 4 & 1) << 1;
        op[4] = (gpu.bp[0x4F] & 0xFF) | (gpu.bp[0x50] >> 8 & 0xFF) << 8 | (gpu.bp[0x50] & 0xFF) << 16 |
                (gpu.bp[0x4F] >> 8 & 0xFF) << 24;
        ((f32 *)op)[5] = (gpu.bp[0x51] & 0xFFFFFF) / 16777215.0f;
        op[6] = masks;
    }
}

// A copy that the game loads with a palette has to be converted. The console kept the copy in
// a few bits, so there are only that many colors.
static u32 convert_copy(Copy *copy, u32 format, const Source *palette, u32 palette_format) {
    u32 key = palette->hash ^ format ^ palette_format << 8;
    if (copy->converted && copy->converted_key == key && copy->converted_clock == copy->clock) {
        return copy->converted;
    }
    if (!copy->converted) {
        copy->converted = new_texture();
        gl_copy_texture(copy->converted, copy->width, copy->height);
    }
    copy->converted_key = key;
    copy->converted_clock = copy->clock;
    u32 count = format == CI4 ? 16 : 256;
    u32 kind = expand_palette(palette, palette_format, count);
    u32 *op = record_op(OP_CONVERT, 3 + count);
    op[0] = copy->texture;
    op[1] = copy->converted;
    op[2] = count;
    for (u32 i = 0; i < count; i += 4) {
        v128_t v = wasm_u32x4_load16x4(short_colors + i);
        if (kind == OUT_RGB5A1) {
            v = wasm_v128_or(wasm_u32x4_shr(v, 1), wasm_u32x4_const_splat(0x8000));
        }
        wasm_v128_store(op + 3 + i, palette_format == 0 ? expand_ia8(v) : palette_format == 1 ? expand_rgb565(v) : expand_rgb5a3(v));
    }
    return copy->converted;
}

// ---- Binding ----

typedef struct Unit {
    u32 regs[5];
    u32 clock, palette_hash;
    TextureBinding binding;
    u32 id;
} Unit;

static Unit units[8];

static u32 find_texture(guest address, u32 image, u32 levels, const Source *palette, u32 palette_format) {
    const Format *f = &formats[image >> 20 & 15];
    u32 palette_key = palette ? palette->hash | 1 : 0;
    u32 bucket = bucket_of(address, image);
    for (u32 id = buckets[bucket]; id; id = textures[id].next) {
        Texture *texture = &textures[id];
        if (texture->address != address || texture->image != image || texture->levels != levels || texture->palette != palette_key) {
            continue;
        }
        if (source_changed(&texture->source)) {
            if (texture->used == gpu.frame) {
                // Earlier draws of this frame still need the old contents.
                unlink(id);
                delete_later(id);
                break;
            }
            upload(id, image, levels, palette, palette_format);
        }
        texture->used = gpu.frame;
        return id;
    }
    u32 id = new_texture();
    if (id == 0) {
        return 0;
    }
    u32 bytes = 0;
    for (u32 level = 0; level < levels; level++) {
        bytes += level_bytes(f, max_u32(((image & 0x3FF) + 1) >> level, 1), max_u32(((image >> 10 & 0x3FF) + 1) >> level, 1));
    }
    Texture *texture = &textures[id];
    texture->address = address;
    texture->image = image;
    texture->levels = levels;
    texture->palette = palette_key;
    texture->used = gpu.frame;
    texture->next = buckets[bucket];
    buckets[bucket] = id;
    source_set(&texture->source, address, min_u32(bytes, GUEST_SPACE - address));
    upload(id, image, levels, palette, palette_format);
    return id;
}

TextureBinding texture_bind(u32 map) {
    Unit *unit = &units[map];
    const u32 *regs = &gpu.bp[(map < 4 ? 0x80 : 0x9C) + map];
    u32 now[5] = { regs[0], regs[4], regs[8], regs[0x14], regs[0x18] };
    u32 format = now[2] >> 20 & 15;
    BOOL32 indexed = format >= CI4 && format <= CI14;
    const Source *palette = indexed ? &palettes[now[4] & 0x3FF] : NULL;
    if (unit->clock == write_clock && (!indexed || unit->palette_hash == palette->hash) && same_bytes(now, unit->regs, 20)) {
        textures[unit->id].used = gpu.frame;
        return unit->binding;
    }
    __builtin_memcpy(unit->regs, now, 20);
    unit->palette_hash = indexed ? palette->hash : 0;

    guest address = (now[3] & 0x1FFFFF) << 5 & GUEST_MASK;
    u32 width = (now[2] & 0x3FF) + 1, height = (now[2] >> 10 & 0x3FF) + 1;
    u32 mode = now[0] & 0xFF, levels = 1;
    if (mode & 0x60) {
        u32 most = 32 - __builtin_clz(max_u32(width, height));
        levels = min_u32(((now[1] >> 8 & 0xFF) + 15) / 16 + 1, most);
    }
    // The page makes samplers from the filter modes and the range of mipmaps.
    u32 sampler = mode | (levels > 1 ? (now[1] & 0xFFFF) << 8 : 0);
    if (levels == 1) {
        sampler &= ~0x60u;
    }
    Copy *copy = find_copy(address);
    u32 id;
    if (copy && last_written(address, copy->bytes) <= copy->clock) {
        copy->used = gpu.frame;
        id = indexed ? convert_copy(copy, format, palette, now[4] >> 10 & 3) : copy->texture;
        sampler = mode & ~0x60u;
    } else if (address == 0 || formats[format].bytes == 0) {
        id = 0;
    } else {
        id = find_texture(address, now[2] & 0xFFFFFF, levels, palette, now[4] >> 10 & 3);
    }
    unit->id = id;
    unit->clock = write_clock;
    unit->binding = (TextureBinding){ id, sampler, width, height };
    return unit->binding;
}

// Textures that were not drawn for this many frames make room for others.
#define KEEP_FRAMES 1200
#define KEEP_WHEN_FULL 60

static void forget_units(void) {
    for (u32 map = 0; map < 8; map++) {
        units[map].regs[3] = ~0u;
    }
}

void texture_begin_frame(void) {
    for (u32 i = 0; i < deleted_count; i++) {
        textures[deleted[i]].state = 0;
        texture_count--;
        gl_delete_texture(deleted[i]);
    }
    deleted_count = 0;
    static u32 next = 1;
    u32 keep = texture_count > TEXTURES * 3 / 4 ? KEEP_WHEN_FULL : KEEP_FRAMES;
    for (u32 i = 0; i < 64; i++) {
        Texture *texture = &textures[next];
        if (texture->state && texture->levels && gpu.frame - texture->used > keep) {
            unlink(next);
            texture->levels = 0;
            delete_later(next);
            forget_units();
        }
        next = next % (TEXTURES - 1) + 1;
    }
}

// The game went back to an earlier frame, so it did not make the copies since then. If it makes
// them again, they will be drawn even in a frame that nobody sees.
void texture_go_back(u32 frame) {
    for (u32 i = 0; i < ARRAY_COUNT(copies); i++) {
        if (copies[i].texture && copies[i].first >= frame) {
            drop_copy(&copies[i]);
        }
    }
    forget_units();
}

void texture_forget(void) {
    __builtin_memset(buckets, 0, sizeof(buckets));
    __builtin_memset(copies, 0, sizeof(copies));
    for (u32 id = 1; id < TEXTURES; id++) {
        textures[id].state = 0;
    }
    texture_count = deleted_count = 0;
    forget_units();
    gpu.dirty |= DIRTY_TEXTURES;
}
