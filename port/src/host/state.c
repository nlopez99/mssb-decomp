// Turns the console's registers into WebGL state: which shader, which uniforms, which blend mode.
#include "gpu.h"

// Texture coordinate matrices that the library always loads with the identity.
#define IDENTITY 60
#define POST_IDENTITY 61

// ---- What the texture stages use ----

// Inputs of a texture stage.
enum { COLOR_TEXTURE = 8, TEXTURE_ALPHA, COLOR_RASTER, RASTER_ALPHA, COLOR_KONST = 14 };
enum { ALPHA_TEXTURE = 4, ALPHA_RASTER, ALPHA_KONST };

typedef struct Stages {
    u32 count;
    u32 words[16][4]; // for the shader key
    u32 indirect;     // number of indirect stages
    u32 alpha_test;
    BOOL32 constants; // reads registers or constants
    BOOL32 alpha;     // the alpha result matters
} Stages;

static Stages stages;
static Plan plan;
static u32 planned_vcd[2] = { ~0u, ~0u };

static u32 swap_table(u32 table) {
    return (gpu.bp[0xF6 + table * 2] & 0xF) | (gpu.bp[0xF7 + table * 2] & 0xF) << 4;
}

enum { GREATER = 4, ALWAYS = 7, TEST_ALWAYS = ALWAYS | ALWAYS << 3 };

// The alpha test in its simplest form. A test costs more than it looks: it keeps the graphics
// processor from skipping hidden pixels early.
static u32 alpha_test(BOOL32 blend_by_alpha, BOOL32 writes_depth) {
    u32 reg = gpu.bp[0xF3];
    u32 first = bits(reg, 16, 3), second = bits(reg, 19, 3), join = bits(reg, 22, 2);
    // "Greater than 0" only removes pixels that blending would not show anyway.
    if (blend_by_alpha && !writes_depth) {
        first = first == GREATER && bits(reg, 0, 8) == 0 ? ALWAYS : first;
        second = second == GREATER && bits(reg, 8, 8) == 0 ? ALWAYS : second;
    }
    if ((join == 1 && (first == ALWAYS || second == ALWAYS)) || (join == 0 && first == ALWAYS && second == ALWAYS)) {
        return TEST_ALWAYS;
    }
    return first | second << 3 | join << 6;
}

static void analyze(void) {
    u32 blend = gpu.bp[0x41];
    u32 source = bits(blend, 8, 3), target = bits(blend, 5, 3);
    BOOL32 blending = blend & 1;
    BOOL32 stores_alpha = bits(gpu.bp[0x43], 0, 3) == 1 && (blend & 0x10);
    u32 depth = gpu.bp[0x40];

    stages.alpha = stores_alpha || (blending && ((source & 6) == 4 || (target & 6) == 4));
    stages.alpha_test = alpha_test(blending && source == 4 && target == 5 && !(blend & 0x800), (depth & 0x11) == 0x11);
    stages.count = bits(gpu.bp[0], 10, 4) + 1;
    stages.indirect = bits(gpu.bp[0], 16, 3);
    stages.constants = stages.alpha_test != TEST_ALWAYS || bits(gpu.bp[0xF1], 21, 3) != 0;
    plan.coords = plan.maps = plan.channels = 0;

    u32 color_ready = 0, alpha_ready = 0; // registers that earlier stages have set
    for (u32 s = 0; s < stages.count; s++) {
        u32 color = gpu.bp[0xC0 + s * 2] & 0xFFFFFF;
        u32 alpha = gpu.bp[0xC1 + s * 2] & 0xFFFFFF;
        u32 order = gpu.bp[0x28 + s / 2] >> (s & 1 ? 12 : 0) & 0x3FF;
        u32 constant = gpu.bp[0xF6 + s / 2] >> (s & 1 ? 14 : 4) & 0x3FF;
        u32 indirect = stages.indirect ? gpu.bp[0x10 + s] & 0x1FFFFF : 0;
        BOOL32 texture = FALSE, raster = FALSE, konst_color = FALSE, konst_alpha = FALSE;

        for (u32 i = 0; i < 4; i++) {
            u32 input = color >> (4 * i) & 0xF;
            if (input < COLOR_TEXTURE) {
                u32 ready = input & 1 ? alpha_ready : color_ready;
                stages.constants |= !(ready >> (input >> 1) & 1);
            }
            texture |= input == COLOR_TEXTURE || input == TEXTURE_ALPHA;
            raster |= input == COLOR_RASTER || input == RASTER_ALPHA;
            konst_color |= input == COLOR_KONST;
            input = alpha >> (4 + 3 * i) & 7;
            if (input < ALPHA_TEXTURE) {
                stages.constants |= !(alpha_ready >> input & 1);
            }
            texture |= input == ALPHA_TEXTURE;
            raster |= input == ALPHA_RASTER;
            konst_alpha |= input == ALPHA_KONST;
        }
        color_ready |= 1 << bits(color, 22, 2);
        alpha_ready |= 1 << bits(alpha, 22, 2);

        texture = texture && order & 0x40;
        u32 used = 0;
        if (texture) {
            plan.maps |= 1 << (order & 7);
            used = (order & 7) | 0x40 | swap_table(alpha >> 2 & 3) << 18;
        }
        if (texture || indirect) {
            plan.coords |= 1 << (order >> 3 & 7);
            used |= order & 0x38;
        }
        if (raster) {
            u32 channel = order >> 7;
            if (channel < 2) {
                plan.channels |= 1 << channel;
            }
            used |= channel << 7 | swap_table(alpha & 3) << 10;
        }
        u32 color_select = konst_color ? constant & 0x1F : 0;
        u32 alpha_select = konst_alpha ? constant >> 5 : 0;
        stages.constants |= color_select >= 12 || alpha_select >= 16;
        stages.words[s][0] = color;
        stages.words[s][1] = alpha >> 4 | color_select << 20;
        stages.words[s][2] = used | alpha_select << 26;
        stages.words[s][3] = indirect;
    }
    for (u32 s = 0; s < stages.indirect; s++) {
        u32 order = gpu.bp[0x27] >> (6 * s);
        plan.maps |= 1 << (order & 7);
        plan.coords |= 1 << (order >> 3 & 7);
    }
}

static u32 texture_matrix(u32 coord) {
    return coord < 4 ? gpu.matrix_index[0] >> (6 + 6 * coord) & 63 : gpu.matrix_index[1] >> (6 * (coord - 4)) & 63;
}

static BOOL32 has_post_matrix(u32 coord) {
    return (gpu.xf[0x12] & 1) && (gpu.xf[XF_POST + coord] & 63) != POST_IDENTITY;
}

// Coordinates and channels beyond the number that the vertex stage makes read as nothing.
static void plan_vertices(void) {
    u32 coords = gpu.xf[XF_TEXGENS] & 0xF, channels = gpu.xf[XF_CHANNELS] & 3;
    plan.coords &= (1 << coords) - 1;
    for (u32 c = coords; c-- > 0;) {
        u32 reg = gpu.xf[XF_TEXGEN + c], type = reg >> 4 & 7;
        if (plan.coords >> c & 1 && type != 0) {
            // Embossing moves another coordinate, the other types take a color.
            plan.coords |= type == 1 ? 1 << (reg >> 12 & 7) : 0;
            plan.channels |= type == 1 ? 0 : 1 << (type & 1);
        }
    }
    plan.channels &= (1 << max_u32(channels, 1)) - 1;
    BOOL32 writes_alpha = bits(gpu.bp[0x43], 0, 3) == 1 && gpu.bp[0x41] & 0x10;
    plan.hidden = !(gpu.bp[0x41] & 8) && !writes_alpha && (gpu.bp[0x40] & 0x11) != 0x11;
    plan.flat = !(gpu.vcd[0] & 0x1FF);
    for (u32 c = 0; c < channels; c++) {
        if ((gpu.xf[XF_COLOR_CONTROL + c] | gpu.xf[XF_ALPHA_CONTROL + c]) & 2) {
            plan.flat = FALSE;
        }
    }
    for (u32 c = 0; c < coords; c++) {
        if (!(plan.coords >> c & 1)) {
            continue;
        }
        u32 reg = gpu.xf[XF_TEXGEN + c], row = reg >> 7 & 31;
        if (reg & 0x72 || row < 5 || has_post_matrix(c) || (gpu.xf[XF_POST + c] & 0x100)) {
            plan.flat = FALSE;
        }
        plan.source[c] = row >= 5 && row < 13 ? row - 5 : 255;
        plan.matrix[c] = texture_matrix(c) == IDENTITY ? -1 : (s8)texture_matrix(c);
    }
}

static BOOL32 stale_pipeline, stale_raster;

const Plan *state_plan(void) {
    BOOL32 changed = (gpu.dirty & (DIRTY_PIPELINE | DIRTY_RASTER)) != 0;
    if (changed) {
        analyze();
        stale_pipeline = TRUE;
        stale_raster |= gpu.dirty & DIRTY_RASTER;
        gpu.dirty &= ~(DIRTY_PIPELINE | DIRTY_RASTER);
    }
    if (changed || planned_vcd[0] != gpu.vcd[0] || planned_vcd[1] != gpu.vcd[1]) {
        plan_vertices();
        planned_vcd[0] = gpu.vcd[0];
        planned_vcd[1] = gpu.vcd[1];
    }
    return &plan;
}

// ---- Shaders ----

// The page makes a shader from these words. port/web/shaders.js documents them.
#define KEY_WORDS 96
#define PIPELINES 2048
#define KEY_STORE 0x10000

typedef struct Pipeline {
    u32 hash, start, words;
    u32 blocks; // uniform blocks that it reads
} Pipeline;

static Pipeline pipelines[PIPELINES]; // 0 is unused
static u32 pipeline_count = 1;
static u32 keys[KEY_STORE], keys_used;
static u16 pipeline_table[PIPELINES * 2];

static u32 scaled_maps, biased_maps; // textures whose coordinates need adjustment

static u32 find_pipeline(const u32 *key, u32 words, u32 blocks) {
    u32 hash = words;
    for (u32 i = 0; i < words; i++) {
        hash = (hash ^ key[i]) * 0x9E3779B1;
        hash ^= hash >> 15;
    }
    u32 slot = hash % ARRAY_COUNT(pipeline_table);
    for (; pipeline_table[slot]; slot = (slot + 1) % ARRAY_COUNT(pipeline_table)) {
        const Pipeline *found = &pipelines[pipeline_table[slot]];
        if (found->hash == hash && found->words == words && same_bytes(keys + found->start, key, words * 4)) {
            return pipeline_table[slot];
        }
    }
    if (pipeline_count == PIPELINES || keys_used + words > KEY_STORE) {
        return 1; // cannot happen with the game's data
    }
    u32 id = pipeline_count++;
    pipelines[id] = (Pipeline){ hash, keys_used, words, blocks };
    for (u32 i = 0; i < words; i++) {
        keys[keys_used++] = key[i];
    }
    pipeline_table[slot] = id;
    gl_pipeline(id, keys + pipelines[id].start, words);
    return id;
}

enum { TEXGEN_IDENTITY = 1 << 20, TEXGEN_POST = 1 << 21, TEXGEN_NORMALIZE = 1 << 22 };

static u32 build_pipeline(u32 attributes, BOOL32 flat) {
    u32 key[KEY_WORDS];
    u32 n = 0;
    u32 coords = gpu.xf[XF_TEXGENS] & 0xF, channels = gpu.xf[XF_CHANNELS] & 3;
    u32 fog = gpu.bp[0xF1];
    u32 blocks = 0;

    key[n++] = coords | channels << 4 | (stages.count - 1) << 6 | stages.indirect << 10 | flat << 13 | stages.alpha << 14;
    key[n++] = stages.alpha_test | (bits(fog, 21, 3) ? bits(fog, 20, 4) : 0) << 8 | (scaled_maps & plan.maps) << 12 |
               (biased_maps & plan.maps) << 20;
    key[n++] = plan.coords | plan.channels << 8;
    if (!flat) {
        BOOL32 lit = FALSE, moved = FALSE;
        key[n++] = attributes;
        for (u32 c = 0; c < channels; c++) {
            u32 color = gpu.xf[XF_COLOR_CONTROL + c] & 0x7FFF, alpha = gpu.xf[XF_ALPHA_CONTROL + c] & 0x7FFF;
            // Without lighting only the source matters.
            color = color & 2 ? color : color & 1;
            alpha = alpha & 2 ? alpha : alpha & 1;
            lit |= (color | alpha) & 2;
            key[n++] = color | alpha << 16;
        }
        for (u32 c = 0; c < coords; c++) {
            u32 reg = 0;
            if (plan.coords >> c & 1) {
                reg = gpu.xf[XF_TEXGEN + c] & 0x3FFFE;
                u32 type = reg >> 4 & 7;
                if (type == 0) {
                    if (texture_matrix(c) == IDENTITY) {
                        reg |= TEXGEN_IDENTITY;
                    } else {
                        moved = TRUE;
                    }
                    if (has_post_matrix(c)) {
                        reg |= TEXGEN_POST;
                        moved = TRUE;
                    }
                    if (gpu.xf[XF_POST + c] & 0x100) {
                        reg |= TEXGEN_NORMALIZE;
                    }
                }
                lit |= type == 1;
            }
            key[n++] = reg;
        }
        blocks |= 1 << BLOCK_TRANSFORM | (attributes & HAS_MATRIX ? 1 << BLOCK_PALETTE : 0) | (lit ? 1 << BLOCK_LIGHTS : 0) |
                  (moved ? 1 << BLOCK_TEXGEN : 0);
    }
    for (u32 s = 0; s < stages.count; s++) {
        for (u32 i = 0; i < 4; i++) {
            key[n++] = stages.words[s][i];
        }
    }
    if (stages.indirect) {
        key[n++] = gpu.bp[0x27] & 0xFFFFFF;
        key[n++] = (gpu.bp[0x25] & 0xFFFF) | gpu.bp[0x26] << 16;
    }
    blocks |= (stages.constants ? 1 << BLOCK_TEV : 0) |
              (stages.indirect || (scaled_maps | biased_maps) & plan.maps ? 1 << BLOCK_INDIRECT : 0);
    return find_pipeline(key, n, blocks);
}

// ---- Uniforms ----

static u32 pending; // uniform blocks that changed since they were last written
static f32 clip_matrix[4][4];
static BOOL32 clip_ready;

// The projection in WebGL's terms: depth from -w to w, and the first row of pixels on top,
// which is how copies of the frame buffer have to be stored to work as textures.
static void projection_rows(f32 rows[4][4]) {
    const f32 *p = (const f32 *)&gpu.xf[XF_PROJECTION];
    const f32 *view = (const f32 *)&gpu.xf[XF_VIEWPORT];
    BOOL32 flat = gpu.xf[XF_PROJECTION + 6] & 1;
    u32 slope = flat ? 3 : 2; // column of the second factor
    f32 x[4] = { p[0], 0, 0, 0 }, y[4] = { 0, p[2], 0, 0 }, z[4] = { 0, 0, p[4], p[5] }, w[4] = { 0, 0, flat ? 0 : -1, flat };
    x[slope] = p[1];
    y[slope] = p[3];
    // The console samples a pixel at 7/12 of its size, WebGL in the middle.
    f32 shift_x = view[0] != 0 ? (1.0f / 12) / (__builtin_fabsf(view[0]) * gpu.scale) : 0;
    f32 shift_y = view[1] != 0 ? (1.0f / 12) / (__builtin_fabsf(view[1]) * gpu.scale) : 0;
    f32 flip = view[1] <= 0 ? -1 : 1;
    for (u32 i = 0; i < 4; i++) {
        rows[0][i] = x[i] - shift_x * w[i];
        rows[1][i] = flip * y[i] - shift_y * w[i];
        rows[2][i] = 2 * z[i] + w[i];
        rows[3][i] = w[i];
    }
}

static void multiply(f32 out[4][4], f32 a[4][4], const f32 b[3][4]) {
    v128_t b0 = wasm_v128_load(b[0]), b1 = wasm_v128_load(b[1]), b2 = wasm_v128_load(b[2]);
    v128_t b3 = wasm_f32x4_const(0, 0, 0, 1);
    for (u32 i = 0; i < 4; i++) {
        v128_t row = wasm_f32x4_mul(wasm_v128_load32_splat(&a[i][0]), b0);
        row = wasm_f32x4_add(row, wasm_f32x4_mul(wasm_v128_load32_splat(&a[i][1]), b1));
        row = wasm_f32x4_add(row, wasm_f32x4_mul(wasm_v128_load32_splat(&a[i][2]), b2));
        row = wasm_f32x4_add(row, wasm_f32x4_mul(wasm_v128_load32_splat(&a[i][3]), b3));
        wasm_v128_store(out[i], row);
    }
}

static const f32 (*model_matrix(void))[4] {
    return (const f32(*)[4])gpu.matrices[min_u32(gpu.matrix_index[0] & 63, 61)];
}

const f32 *state_clip_matrix(void) {
    if (gpu.dirty & DIRTY_TRANSFORM) {
        gpu.dirty &= ~DIRTY_TRANSFORM;
        pending |= 1 << BLOCK_TRANSFORM;
        clip_ready = FALSE;
    }
    if (!clip_ready) {
        f32 rows[4][4];
        projection_rows(rows);
        multiply(clip_matrix, rows, model_matrix());
        clip_ready = TRUE;
    }
    return &clip_matrix[0][0];
}

static f32 *put(f32 *out, const f32 *values, u32 count) {
    for (u32 i = 0; i < 4; i++) {
        out[i] = i < count ? values[i] : 0;
    }
    return out + 4;
}

static f32 *put_color(f32 *out, u32 rgba) {
    v128_t bytes = wasm_u32x4_make(rgba >> 24, rgba >> 16 & 0xFF, rgba >> 8 & 0xFF, rgba & 0xFF);
    wasm_v128_store(out, wasm_f32x4_mul(wasm_f32x4_convert_i32x4(bytes), wasm_f32x4_const_splat(1.0f / 255)));
    return out + 4;
}

static void write_transform(BOOL32 palette) {
    f32 *out = record_uniforms(BLOCK_TRANSFORM, 14);
    if (palette) {
        projection_rows((f32(*)[4])out);
    } else {
        const f32 *clip = state_clip_matrix();
        for (u32 i = 0; i < 16; i++) {
            out[i] = clip[i];
        }
    }
    out += 16;
    const f32(*model)[4] = model_matrix();
    u32 row = gpu.matrix_index[0] & 31;
    for (u32 i = 0; i < 3; i++) {
        out = put(out, model[i], 4);
    }
    for (u32 i = 0; i < 3; i++) {
        out = put(out, gpu.normals[min_u32(row + i, 31)], 3);
    }
    for (u32 i = 0; i < 4; i++) {
        out = put_color(out, gpu.xf[XF_AMBIENT + i]);
    }
}

static void write_palette(void) {
    f32 *out = record_uniforms(BLOCK_PALETTE, 60);
    for (u32 row = 0; row < 30; row++) {
        out = put(out, gpu.matrices[row], 4);
    }
    for (u32 row = 0; row < 30; row++) {
        out = put(out, gpu.normals[row], 3);
    }
}

static void write_lights(void) {
    f32 *out = record_uniforms(BLOCK_LIGHTS, 40);
    for (u32 i = 0; i < 8; i++) {
        const u32 *light = gpu.lights[i];
        out = put_color(out, light[3]);
        for (u32 part = 4; part < 16; part += 3) {
            out = put(out, (const f32 *)light + part, 3);
        }
    }
}

static void write_texgen(void) {
    u32 coords = gpu.xf[XF_TEXGENS] & 0xF;
    BOOL32 post = FALSE;
    for (u32 c = 0; c < coords; c++) {
        post |= (plan.coords >> c & 1) && has_post_matrix(c);
    }
    f32 *out = record_uniforms(BLOCK_TEXGEN, coords * (post ? 6 : 3));
    for (u32 c = 0; c < coords; c++) {
        for (u32 i = 0; i < 3; i++) {
            out = put(out, gpu.matrices[min_u32(texture_matrix(c) + i, 63)], 4);
        }
    }
    for (u32 c = 0; post && c < coords; c++) {
        for (u32 i = 0; i < 3; i++) {
            out = put(out, gpu.post[min_u32((gpu.xf[XF_POST + c] & 63) + i, 63)], 4);
        }
    }
}

static s32 signed_11(u32 value) {
    return (s32)(value << 21) >> 21;
}

static f32 *put_register(f32 *out, const u32 reg[2]) {
    const f32 unit = 1.0f / 255;
    out[0] = signed_11(reg[0]) * unit;
    out[1] = signed_11(reg[1] >> 12) * unit;
    out[2] = signed_11(reg[1]) * unit;
    out[3] = signed_11(reg[0] >> 12) * unit;
    return out + 4;
}

// 20-bit floating point: 11 bits of fraction, 8 of exponent, sign.
static f32 fog_float(u32 reg) {
    return as_f32((reg & 0x80000) << 12 | (reg & 0x7F800) << 12 | (reg & 0x7FF) << 12);
}

static void write_tev(void) {
    f32 *out = record_uniforms(BLOCK_TEV, 11);
    for (u32 i = 0; i < 4; i++) {
        out = put_register(out, gpu.tev[i]);
    }
    for (u32 i = 0; i < 4; i++) {
        out = put_register(out, gpu.konst[i]);
    }
    out[0] = (gpu.bp[0xF3] & 0xFF) / 255.0f;
    out[1] = (gpu.bp[0xF3] >> 8 & 0xFF) / 255.0f;
    out[2] = out[3] = 0;
    out += 4;
    // Distance is a / (b - depth) with perspective and a * depth without, less c.
    f32 shift = gpu.bp[0xF1] >> 20 & 1 ? 1 : (f32)(1u << (gpu.bp[0xF0] & 31));
    out[0] = fog_float(gpu.bp[0xEE]) * shift;
    out[1] = (gpu.bp[0xEF] & 0xFFFFFF) / 16777216.0f * shift;
    out[2] = fog_float(gpu.bp[0xF1]);
    out[3] = 0;
    out += 4;
    u32 color = gpu.bp[0xF2];
    out[0] = (color >> 16 & 0xFF) / 255.0f;
    out[1] = (color >> 8 & 0xFF) / 255.0f;
    out[2] = (color & 0xFF) / 255.0f;
    out[3] = 0;
}

static TextureBinding bound[8];

static void write_indirect(void) {
    f32 *out = record_uniforms(BLOCK_INDIRECT, 22);
    for (u32 i = 0; i < 3; i++) {
        const u32 *m = &gpu.bp[0x06 + i * 3];
        s32 exponent = (s32)(bits(m[0], 22, 2) | bits(m[1], 22, 2) << 2 | bits(m[2], 22, 2) << 4) - 17;
        f32 scale = 1.0f / 1024;
        for (; exponent > 0; exponent--) {
            scale *= 2;
        }
        for (; exponent < 0; exponent++) {
            scale *= 0.5f;
        }
        for (u32 row = 0; row < 2; row++) {
            for (u32 column = 0; column < 3; column++) {
                out[column] = signed_11(m[column] >> (11 * row)) * scale;
            }
            out[3] = scale * 1024; // for the matrices that scale the coordinate itself
            out += 4;
        }
    }
    for (u32 map = 0; map < 8; map++, out += 4) {
        // Which coordinate goes with the texture.
        u32 coord = 0;
        for (u32 s = 0; s < stages.count; s++) {
            if ((stages.words[s][2] & 0x47) == (map | 0x40)) {
                coord = stages.words[s][2] >> 3 & 7;
            }
        }
        for (u32 s = 0; s < stages.indirect; s++) {
            if ((gpu.bp[0x27] >> (6 * s) & 7) == map) {
                coord = gpu.bp[0x27] >> (6 * s + 3) & 7;
            }
        }
        f32 width = max_u32(bound[map].width, 1), height = max_u32(bound[map].height, 1);
        u32 mode = gpu.bp[(map < 4 ? 0x80 : 0x9C) + map];
        out[0] = ((gpu.bp[0x30 + coord * 2] & 0xFFFF) + 1) / width;
        out[1] = ((gpu.bp[0x31 + coord * 2] & 0xFFFF) + 1) / height;
        out[2] = (s8)(mode >> 9 & 0xFF) / 32.0f;
        out[3] = 0;
        out[32] = 1 / width;
        out[33] = 1 / height;
        out[34] = out[35] = 0;
    }
}

// ---- Fixed state ----

static u32 last_raster = ~0u, last_pipeline;
static u32 pipeline_attributes = ~0u;
static BOOL32 pipeline_flat;
static u32 textures_clock;

static void apply_raster(void) {
    u32 blend = gpu.bp[0x41], depth = gpu.bp[0x40];
    u32 raster = (blend & 8) << 5; // color writes
    if (bits(gpu.bp[0x43], 0, 3) == 1 && blend & 0x10) {
        raster |= 1 << 9;
    }
    if (blend & 1) {
        raster |= 1 << 6 | bits(blend, 8, 3) | bits(blend, 5, 3) << 3 | (blend & 0x800 ? 1 << 7 : 0);
    } else if (blend & 2) {
        switch (bits(blend, 12, 4)) { // logic operations have no equivalent, except these
        case 0: raster |= 1 << 6; break;                 // clear
        case 5: raster &= ~(1 << 8); break;              // leave the pixel alone
        }
    }
    if (depth & 1) {
        raster |= 1 << 10 | bits(depth, 1, 3) << 11 | (depth & 0x10) << 10;
    }
    raster |= bits(gpu.bp[0], 14, 2) << 15;
    if (raster != last_raster) {
        *record_op(OP_RASTER, 1) = last_raster = raster;
    }
}

static s32 pixels(f32 value) {
    return (s32)__builtin_floorf(value * gpu.scale + 0.5f);
}

static void apply_view(void) {
    static s32 last_view[4], last_scissor[4];
    static f32 last_depth[2];
    const f32 *view = (const f32 *)&gpu.xf[XF_VIEWPORT];
    f32 offset_x = (f32)(gpu.bp[0x59] & 0x3FF) * 2, offset_y = (f32)(gpu.bp[0x59] >> 10 & 0x3FF) * 2;
    f32 width = __builtin_fabsf(view[0]), height = __builtin_fabsf(view[1]);
    s32 left = pixels(view[3] - offset_x - width), top = pixels(view[4] - offset_y - height);
    s32 box[4] = { left, top, pixels(view[3] - offset_x + width) - left, pixels(view[4] - offset_y + height) - top };
    f32 depth[2] = { (view[5] - view[2]) / 16777215.0f, view[5] / 16777215.0f };
    BOOL32 fresh = last_raster == ~0u;
    if (fresh || !same_bytes(box, last_view, sizeof(box)) || !same_bytes(depth, last_depth, sizeof(depth))) {
        s32 *op = (s32 *)record_op(OP_VIEWPORT, 6);
        for (u32 i = 0; i < 4; i++) {
            op[i] = last_view[i] = box[i];
        }
        ((f32 *)op)[4] = last_depth[0] = depth[0];
        ((f32 *)op)[5] = last_depth[1] = depth[1];
    }
    s32 x0 = (s32)bits(gpu.bp[0x20], 12, 11) - (s32)offset_x, y0 = (s32)bits(gpu.bp[0x20], 0, 11) - (s32)offset_y;
    s32 x1 = (s32)bits(gpu.bp[0x21], 12, 11) - (s32)offset_x + 1, y1 = (s32)bits(gpu.bp[0x21], 0, 11) - (s32)offset_y + 1;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    left = pixels(x0);
    top = pixels(y0);
    s32 scissor[4] = { left, top, x1 > x0 ? pixels(x1) - left : 0, y1 > y0 ? pixels(y1) - top : 0 };
    if (fresh || !same_bytes(scissor, last_scissor, sizeof(scissor))) {
        s32 *op = (s32 *)record_op(OP_SCISSOR, 4);
        for (u32 i = 0; i < 4; i++) {
            op[i] = last_scissor[i] = scissor[i];
        }
    }
}

static void apply_textures(void) {
    u32 scaled = 0, biased = 0;
    for (u32 map = 0; map < 8; map++) {
        if (!(plan.maps >> map & 1)) {
            continue;
        }
        TextureBinding next = texture_bind(map);
        if (next.width != bound[map].width || next.height != bound[map].height) {
            pending |= 1 << BLOCK_INDIRECT;
        }
        if (next.texture != bound[map].texture || next.sampler != bound[map].sampler) {
            u32 *op = record_op(OP_TEXTURE, 3);
            op[0] = map;
            op[1] = next.texture;
            op[2] = next.sampler;
        }
        bound[map] = next;
        // Sampler mode without mipmaps ignores the level of detail bias.
        u32 mode = gpu.bp[(map < 4 ? 0x80 : 0x9C) + map];
        biased |= (mode & 0x60 && mode & 0x1FE00) << map;
    }
    for (u32 s = 0; s < stages.count + stages.indirect; s++) {
        u32 order = s < stages.count ? stages.words[s][2] : gpu.bp[0x27] >> (6 * (s - stages.count)) | 0x40;
        if (order & 0x40) {
            u32 map = order & 7, coord = order >> 3 & 7;
            if ((gpu.bp[0x30 + coord * 2] & 0xFFFF) + 1 != bound[map].width ||
                (gpu.bp[0x31 + coord * 2] & 0xFFFF) + 1 != bound[map].height) {
                scaled |= 1 << map;
            }
        }
    }
    if ((scaled | biased) & plan.maps) {
        pending |= 1 << BLOCK_INDIRECT;
    }
    if (scaled != scaled_maps || biased != biased_maps) {
        scaled_maps = scaled;
        biased_maps = biased;
        stale_pipeline = TRUE;
    }
}

void state_apply(u32 attributes, BOOL32 flat) {
    static const u8 block_of[][2] = {
        { 4, BLOCK_TRANSFORM }, { 5, BLOCK_PALETTE }, { 6, BLOCK_LIGHTS }, { 7, BLOCK_TEXGEN }, { 8, BLOCK_TEV }, { 9, BLOCK_INDIRECT },
    };
    state_plan();
    u32 dirty = gpu.dirty;
    if (dirty & DIRTY_VIEW) {
        apply_view();
    }
    if (stale_raster) {
        apply_raster();
        stale_raster = FALSE;
    }
    if (dirty & DIRTY_TEXTURES || stale_pipeline || textures_clock != write_clock) {
        apply_textures();
        textures_clock = write_clock;
    }
    if (stale_pipeline || pipeline_attributes != attributes || pipeline_flat != flat) {
        u32 pipeline = build_pipeline(attributes, flat);
        stale_pipeline = FALSE;
        pipeline_attributes = attributes;
        pipeline_flat = flat;
        if (pipeline != last_pipeline) {
            *record_op(OP_PIPELINE, 1) = last_pipeline = pipeline;
        }
    }
    for (u32 i = 0; i < ARRAY_COUNT(block_of); i++) {
        pending |= (dirty >> block_of[i][0] & 1) << block_of[i][1];
    }
    if (dirty & DIRTY_TRANSFORM) {
        clip_ready = FALSE;
    }
    gpu.dirty &= DIRTY_LAYOUT;

    u32 write = pending & pipelines[last_pipeline].blocks;
    pending &= ~write;
    if (write & 1 << BLOCK_TRANSFORM) {
        write_transform((attributes & HAS_MATRIX) != 0);
    }
    if (write & 1 << BLOCK_PALETTE) {
        write_palette();
    }
    if (write & 1 << BLOCK_LIGHTS) {
        write_lights();
    }
    if (write & 1 << BLOCK_TEXGEN) {
        write_texgen();
    }
    if (write & 1 << BLOCK_TEV) {
        write_tev();
    }
    if (write & 1 << BLOCK_INDIRECT) {
        write_indirect();
    }
}

// The page's state is unknown after a playback, so send everything again.
void state_reset(void) {
    gpu.dirty |= DIRTY_ALL & ~DIRTY_LAYOUT;
    pending = (1 << BLOCKS) - 1;
    last_raster = ~0u;
    last_pipeline = 0;
    for (u32 map = 0; map < 8; map++) {
        bound[map].texture = ~0u;
    }
}
