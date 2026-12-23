// Reads the command stream and keeps the console's graphics registers.
#include "gpu.h"

// Commands are read when the game starts a new primitive and this much is waiting. That is
// often enough to stay in the CPU's cache.
#define RUN_AT 0x6000
#define COMMAND_BYTES 0x100000 // room for the largest primitive after that
#define RUN_SKIPPED_AT 0xC0000

static u8 commands[COMMAND_BYTES] __attribute__((aligned(16)));
static const u8 *unread; // the oldest command. Like guest memory, the stream runs downwards.

// The compiler pass turns the game's stores to the graphics pipe into appends here.
u8 *gx_command_next;

STATE Gpu gpu;

static void set(u32 *reg, u32 value, u32 dirty) {
    if (*reg != value) {
        *reg = value;
        gpu.dirty |= dirty;
    }
}

static inline u32 word(const u8 *p) {
    return *(const u32 *)(p - 4);
}

static void load_cp(u32 reg, u32 value) {
    u32 n = reg & 0xF;
    switch (reg >> 4) {
    case 0x3:
        if ((gpu.matrix_index[0] ^ value) >> 6) {
            gpu.dirty |= DIRTY_TEXGEN | DIRTY_PIPELINE;
        }
        set(&gpu.matrix_index[0], value, DIRTY_TRANSFORM);
        break;
    case 0x4:
        set(&gpu.matrix_index[1], value, DIRTY_TEXGEN | DIRTY_PIPELINE);
        break;
    case 0x5:
    case 0x6:
        set(&gpu.vcd[(reg >> 4) - 5], value, DIRTY_LAYOUT);
        break;
    case 0x7:
    case 0x8:
    case 0x9:
        set(&gpu.vat[n & 7][(reg >> 4) - 7], value, DIRTY_LAYOUT);
        break;
    case 0xA:
        gpu.array_base[n] = value & GUEST_MASK;
        break;
    case 0xB:
        gpu.array_stride[n] = value & 0xFF;
        break;
    }
}

// Copies registers and reports whether any changed.
static BOOL32 load_words(void *to, const u8 *p, u32 count) {
    u32 *out = to;
    u32 change = 0;
    for (u32 i = 0; i < count; i++) {
        u32 value = word(p - 4 * i);
        change |= out[i] ^ value;
        out[i] = value;
    }
    return change != 0;
}

static u32 xf_dirty(u32 reg) {
    switch (reg) {
    case XF_CHANNELS:
    case XF_COLOR_CONTROL: case XF_COLOR_CONTROL + 1:
    case XF_ALPHA_CONTROL: case XF_ALPHA_CONTROL + 1:
    case 0x12: // whether texture coordinates go through a second matrix
    case XF_TEXGENS:
        return DIRTY_PIPELINE;
    case XF_AMBIENT: case XF_AMBIENT + 1:
    case XF_MATERIAL: case XF_MATERIAL + 1:
        return DIRTY_TRANSFORM;
    default:
        if (reg >= XF_VIEWPORT && reg < XF_PROJECTION) {
            return DIRTY_VIEW | DIRTY_TRANSFORM;
        }
        if (reg >= XF_PROJECTION && reg < XF_PROJECTION + 7) {
            return DIRTY_TRANSFORM;
        }
        if (reg >= XF_TEXGEN && reg < XF_REGISTERS) {
            return DIRTY_PIPELINE | DIRTY_TEXGEN;
        }
        return 0;
    }
}

// Loads never cross from one of these areas into another.
static void load_xf(u32 address, u32 count, const u8 *p) {
    if (address < 0x100) {
        if (load_words(&gpu.matrices[0][0] + address, p, min_u32(count, 0x100 - address))) {
            gpu.dirty |= DIRTY_TRANSFORM | DIRTY_PALETTE | DIRTY_TEXGEN;
        }
    } else if (address >= 0x400 && address < 0x460) {
        if (load_words(&gpu.normals[0][0] + address - 0x400, p, min_u32(count, 0x460 - address))) {
            gpu.dirty |= DIRTY_TRANSFORM | DIRTY_PALETTE;
        }
    } else if (address >= 0x500 && address < 0x600) {
        if (load_words(&gpu.post[0][0] + address - 0x500, p, min_u32(count, 0x600 - address))) {
            gpu.dirty |= DIRTY_TEXGEN;
        }
    } else if (address >= 0x600 && address < 0x680) {
        if (load_words(&gpu.lights[0][0] + address - 0x600, p, min_u32(count, 0x680 - address))) {
            gpu.dirty |= DIRTY_LIGHTS;
        }
    } else if (address >= 0x1000 && address + count <= 0x1000 + XF_REGISTERS) {
        for (u32 i = 0; i < count; i++) {
            u32 reg = address - 0x1000 + i;
            set(&gpu.xf[reg], word(p - 4 * i), xf_dirty(reg));
        }
    }
}

static u32 bp_dirty(u32 reg) {
    switch (reg >> 4) {
    case 0x0:
        return reg == 0 ? DIRTY_PIPELINE | DIRTY_RASTER : DIRTY_INDIRECT;
    case 0x1:
        return DIRTY_PIPELINE;
    case 0x2:
        return reg < 0x22 ? DIRTY_VIEW : reg >= 0x25 ? DIRTY_PIPELINE | DIRTY_TEXTURES : 0;
    case 0x3:
        return DIRTY_TEXTURES;
    case 0x4:
        return reg <= 0x43 ? DIRTY_RASTER : 0;
    case 0x5:
        return reg == 0x59 ? DIRTY_VIEW : 0;
    case 0x8: case 0x9: case 0xA: case 0xB:
        return DIRTY_TEXTURES;
    case 0xC: case 0xD:
        return DIRTY_PIPELINE;
    case 0xE:
        return DIRTY_TEV;
    case 0xF:
        return reg == 0xF1 || reg == 0xF3 ? DIRTY_PIPELINE | DIRTY_TEV : reg == 0xF2 || reg == 0xF0 ? DIRTY_TEV : DIRTY_PIPELINE;
    }
    return 0;
}

static void load_bp(u32 command) {
    u32 reg = command >> 24;
    u32 value = (gpu.bp[reg] & ~gpu.bp_mask) | (command & gpu.bp_mask);
    if (reg == 0xFE) {
        gpu.bp_mask = command & 0xFFFFFF;
        return;
    }
    gpu.bp_mask = 0xFFFFFF;
    if (reg >= 0xE0 && reg < 0xE8) {
        u32(*bank)[2] = value & 1 << 23 ? gpu.konst : gpu.tev;
        set(&bank[(reg - 0xE0) >> 1][reg & 1], value, DIRTY_TEV);
        return;
    }
    set(&gpu.bp[reg], value, bp_dirty(reg));
    if (reg == 0x52) {
        texture_copy_frame();
    } else if (reg == 0x65) {
        texture_load_palette();
    }
}

static void run(const u8 *p, const u8 *end, BOOL32 list) {
    while (p > end) {
        u32 command = *--p;
        if (command >= 0x80) {
            p = vertices_draw(p + 1, end, list);
        } else if (command == 0x61) {
            load_bp(word(p));
            p -= 4;
        } else if (command == 0x08) {
            load_cp(p[-1], word(p - 1));
            p -= 5;
        } else if (command == 0x10) {
            u32 head = word(p);
            u32 count = (head >> 16 & 0xF) + 1;
            load_xf(head & 0xFFFF, count, p - 4);
            p -= 4 + 4 * count;
        } else if (command >= 0x20 && command < 0x40) {
            // Load from an array.
            u32 head = word(p);
            u32 array = ARRAY_INDEXED_A + ((command - 0x20) >> 3);
            guest from = gpu.array_base[array] + (head >> 16) * gpu.array_stride[array];
            load_xf(head & 0xFFF, (head >> 12 & 0xF) + 1, host_bytes(from, 0));
            p -= 4;
        } else if (command == 0x40) {
            if (!list) {
                const u8 *start = host_bytes(word(p) & GUEST_MASK, 0);
                run(start, start - word(p - 4), TRUE);
            }
            p -= 8;
        }
        // The remaining commands are 0 (padding) and 0x48 (invalidate the vertex cache).
    }
}

static void run_all(void) {
    if (gpu.skip) {
        // Nobody will see this frame. But the game may draw something only once and keep a copy,
        // like the shadows of a stadium. In that case start over and draw.
        static Gpu before;
        before = gpu;
        run(unread, gx_command_next, FALSE);
        if (gpu.missed_copy) {
            gpu = before;
            gpu.skip = FALSE;
        }
    }
    if (!gpu.skip) {
        run(unread, gx_command_next, FALSE);
    }
    unread = gx_command_next = commands + COMMAND_BYTES;
}

// The game waits for the graphics chip before it copies the picture. The commands of a skipped
// frame have to stay together even then.
void port_gx_run(void) {
    if (!gpu.skip) {
        run_all();
    }
}

// Leaves no commands for the next frame.
void gpu_finish(void) {
    if (unread != gx_command_next) {
        run_all();
    }
}

void port_gx_reserve(void) {
    if (gx_command_next < commands + COMMAND_BYTES - (gpu.skip ? RUN_SKIPPED_AT : RUN_AT)) {
        run_all();
    }
}

void port_gx_reset(void) {
    unread = gx_command_next = commands + COMMAND_BYTES;
    gpu.bp_mask = 0xFFFFFF;
    gpu.dirty = DIRTY_ALL;
    if (gpu.scale == 0) {
        gpu.scale = 1;
    }
}

// The page calls this before the first frame and when the player changes the resolution.
EXPORT("gpu_set_scale") void gpu_set_scale(f32 scale) {
    gpu.scale = scale;
    gpu.dirty = DIRTY_ALL;
}

// Leave out the next frame's drawing, for devices that cannot keep up. The game itself goes on.
EXPORT("gpu_skip_frame") void gpu_skip_frame(u32 skip) {
    gpu.skip = skip;
    gpu.missed_copy = FALSE;
}

// The page lost its WebGL context, and with it every texture and buffer. It keeps the keys of
// the shaders itself.
EXPORT("gpu_forget") void gpu_forget(void) {
    record_begin_frame();
    texture_forget();
    vertices_forget();
}

void port_gx_present(void) {
    run_all();
    record_flush();
    gpu.frame++;
    record_begin_frame();
    texture_begin_frame();
}
