// Everything the game needs from the page, except graphics and sound. The guest side of these
// functions is declared in port/include/platform.h.
#include "gpu.h"
#include "unpack.h"

#define SCRATCH 0x2000
static u8 scratch[SCRATCH];

extern void port_written(guest address, u32 size);
extern void port_disc_done(u32 request, u32 good); // guest code

// ---- Messages ----

IMPORT("log") void js_log(const u8 *text, u32 length);
IMPORT("fatal") void js_fatal(const u8 *text, u32 length);
IMPORT("restart") void js_restart(u32 code);
IMPORT("clock") f64 js_clock(void);
IMPORT("black") void js_black(u32 on);

void port_log(guest text, u32 length) {
    length = min_u32(length, SCRATCH);
    copy_from_guest(scratch, text, length);
    js_log(scratch, length);
}

void port_fatal(guest text, u32 length) {
    length = min_u32(length, SCRATCH);
    copy_from_guest(scratch, text, length);
    js_fatal(scratch, length);
    __builtin_trap();
}

void port_restart(u32 code) {
    js_restart(code);
}

f64 port_wall_clock(void) {
    return js_clock();
}

STATE static u32 black;

void port_gx_black(u32 on) {
    black = on;
    js_black(on);
}

// ---- Memory ----

// Room for what the page has to hand over before the game starts: the disc's header and table
// of files.
static u8 handover[0x40000];

EXPORT("handover") u8 *get_handover(u32 size) {
    return size <= sizeof(handover) ? handover : NULL;
}

void port_copy_in(guest to, u32 from, u32 length) {
    copy_to_guest(to, (const u8 *)(uintptr_t)from, length);
    port_written(to, length);
}

IMPORT("save_module") void js_save_module(u32 module, const u8 *data, u32 length);
IMPORT("restore_module") void js_restore_module(u32 module, u8 *data, u32 length);

void port_module_save(u32 module, guest data, u32 length) {
    js_save_module(module, host_bytes(data, length), length);
}

void port_module_restore(u32 module, guest data, u32 length) {
    port_touched(data, length);
    js_restore_module(module, host_bytes(data, length), length);
    port_written(data, length);
}

// ---- Auxiliary memory ----

#define ARAM_BYTES 0x1000000

// In the console's byte order. Some code reads up to 16 bytes too many.
static u8 aram[ARAM_BYTES + (1 << WRITTEN_PAGE_BITS)] OWN_PAGES;

const u8 *aram_at(u32 address) {
    return aram + (address & (ARAM_BYTES - 1));
}

static u32 aram_room(u32 address) {
    return address < ARAM_BYTES ? ARAM_BYTES - address : 0;
}

void port_aram_to_memory(guest to, u32 from, u32 length) {
    length = min_u32(length, aram_room(from));
    copy_to_guest(to, aram_at(from), length);
    port_written(to, length);
}

void port_memory_to_aram(u32 to, guest from, u32 length) {
    length = min_u32(length, aram_room(to));
    state_before(aram_at(to), length);
    copy_from_guest(aram + min_u32(to, ARAM_BYTES), from, length);
}

BOOL32 port_aram_unpack(guest to, u32 from, u32 length, u32 unpacked, u32 constants) {
    port_touched(to, unpacked);
    BOOL32 good = unpack(aram_at(from), min_u32(length, aram_room(from)), host_bytes(to, 0), unpacked, constants);
    port_written(to, unpacked);
    return good;
}

// ---- Disc ----

enum { DISC_TO_MEMORY, DISC_TO_ARAM, DISC_UNPACK };

// The page puts the data at `to`. For memory it arrives turned around already.
IMPORT("disc_read") void js_disc_read(u32 request, u32 offset, u32 length, u8 *to, u32 kind, u32 unpacked, u32 constants);
IMPORT("disc_cancel") void js_disc_cancel(u32 request);
IMPORT("disc_wait") void js_disc_wait(void);

STATE static struct {
    guest to;
    u32 length;
} reads[16];

void port_disc_read(u32 request, u32 offset, u32 length, u32 to, u32 kind, u32 unpacked, u32 constants) {
    u32 size = kind == DISC_UNPACK ? unpacked : length;
    reads[request].to = to;
    reads[request].length = kind == DISC_TO_ARAM ? 0 : size;
    u8 *place = kind == DISC_TO_ARAM ? aram + min_u32(to, ARAM_BYTES - min_u32(size, ARAM_BYTES)) : host_bytes(to, size);
    js_disc_read(request, offset, length, place, kind, unpacked, constants);
}

EXPORT("disc_done") void disc_done(u32 request, u32 good) {
    port_written(reads[request].to, reads[request].length);
    port_disc_done(request, good);
}

void port_disc_cancel(u32 request) {
    js_disc_cancel(request);
}

void port_disc_wait(void) {
    js_disc_wait();
}

// ---- Controllers ----

// The page writes these before each frame. The fields match the console's.
typedef struct Pad {
    u16 buttons;
    s8 x, y, right_x, right_y;
    u8 left, right, a, b;
    s8 error; // 0, or -1 for a controller that is not there
    u8 unused;
} Pad;

static Pad pads[4] = { { .error = 0 }, { .error = -1 }, { .error = -1 }, { .error = -1 } };

EXPORT("pads") Pad *get_pads(void) {
    return pads;
}

void port_pad_read(guest to) {
    for (u32 i = 0; i < 4; i++, to += 12) {
        const u8 *bytes = (const u8 *)&pads[i];
        store_u16(to, pads[i].buttons);
        for (u32 b = 2; b < 12; b++) {
            store_u8(to + b, bytes[b]);
        }
    }
}

IMPORT("rumble") void js_rumble(u32 controller, u32 on);

STATE static u32 rumbling[4];

void port_pad_rumble(u32 controller, u32 on) {
    rumbling[controller & 3] = on;
    js_rumble(controller, on);
}

// The game went back to an earlier frame.
void platform_go_back(void) {
    js_black(black);
    for (u32 i = 0; i < 4; i++) {
        js_rumble(i, rumbling[i]);
    }
}

// ---- Memory cards ----

IMPORT("card_size") u32 js_card_size(u32 slot);
IMPORT("card_read") void js_card_read(u32 slot, u32 offset, u8 *to, u32 length);
IMPORT("card_write") void js_card_write(u32 slot, u32 offset, const u8 *from, u32 length);

u32 port_card_size(u32 slot) {
    return js_card_size(slot);
}

void port_card_read(u32 slot, u32 offset, guest to, u32 length) {
    for (u32 done = 0, part; done < length; done += part) {
        part = min_u32(length - done, SCRATCH);
        js_card_read(slot, offset + done, scratch, part);
        copy_to_guest(to + done, scratch, part);
    }
}

void port_card_write(u32 slot, u32 offset, guest from, u32 length) {
    for (u32 done = 0, part; done < length; done += part) {
        part = min_u32(length - done, SCRATCH);
        copy_from_guest(scratch, from + done, part);
        js_card_write(slot, offset + done, scratch, part);
    }
}
