// Shared by the port's replacements for the console's operating system and hardware libraries.
// They are compiled like the game (guest code). Work that needs speed or the browser is done
// by host code in port/src/host, declared at the end of this file.
#ifndef PORT_PLATFORM_H
#define PORT_PLATFORM_H

#include "types.h"

// The game was written for 59.94 frames per second and has no other time step.
#define FRAME_RATE 59.94
#define BUS_CLOCK 162000000
#define CORE_CLOCK 486000000
#define TIMER_CLOCK (BUS_CLOCK / 4)

// The console finished disc reads, memory card writes and audio transfers with interrupts. The
// port queues the callback and runs it at a point where the console could have been
// interrupted: at the start of a frame, or where the game waits.
typedef void (*Event)(u32 a, u32 b);
void port_post(void* event, u32 a, u32 b);
void port_deliver(void);
// Run events until none is left, finishing outstanding disc reads first.
void port_settle(void);

// For work that the port finishes at once: calls the interrupt handler now, or as soon as the
// game enables interrupts.
void port_interrupt(void* handler, u32 argument);

void port_modules_init(void);
u8* port_static_end(void); // where the game's static data ends and its heaps begin
void port_set_reset_code(u32 code);

// Shows a message in the browser console.
void port_print(const char* text);

#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

// Time since 1 January 2000 in timer ticks. Advances once per frame.
extern s64 port_clock;

// ---- Host functions. Pointers are guest addresses. ----

void port_log(const char* text, u32 length);
void port_fatal(const char* text, u32 length); // does not return
void port_restart(u32 reset_code);             // takes effect after the current frame
f64 port_wall_clock(void); // milliseconds since 1970, in local time

// Disc. When a read is finished the host calls port_disc_done in port/src/guest/disc.c.
enum { DISC_TO_MEMORY, DISC_TO_ARAM, DISC_UNPACK };
void port_disc_read(u32 request, u32 disc_offset, u32 length, u32 destination, u32 kind, u32 unpacked_length,
                    u32 constants);
void port_disc_cancel(u32 request);
void port_disc_wait(void); // finish every outstanding read now

// Auxiliary memory.
#define ARAM_SIZE 0x1000000
void port_aram_to_memory(void* to, u32 from, u32 length);
void port_memory_to_aram(u32 to, const void* from, u32 length);
BOOL port_aram_unpack(void* to, u32 from, u32 length, u32 unpacked_length, u32 constants);

// Tells the renderer that the game changed memory that the graphics chip may read.
void port_written(const void* address, u32 length);

// Memory cards, as raw images. The size is in megabits, 0 if the slot is empty.
u32 port_card_size(u32 slot);
void port_card_read(u32 slot, u32 offset, void* to, u32 length);
void port_card_write(u32 slot, u32 offset, const void* from, u32 length);

// Controllers, in the layout of PADStatus.
void port_pad_read(void* statuses);
void port_pad_rumble(u32 controller, u32 on);

// Graphics commands.
void port_gx_reset(void);
void port_gx_run(void);     // process all commands written so far
void port_gx_reserve(void); // the same, but only when the buffer is getting full
void port_gx_present(void); // end of a frame
void port_gx_black(BOOL black);

// Audio.
void port_dsp_run(const void* commands);
void port_audio_output(const void* samples, u32 length);
void port_stream_start(u32 disc_offset, u32 length);
void port_stream_stop(void);
void port_stream_control(u32 playing, u32 left, u32 right);
BOOL port_stream_finished(void);

// Copies from host memory, whose address the page passed in.
void port_copy_in(void* to, u32 from, u32 length);

// Copies used by OSLink to give a module fresh data every time it is loaded.
void port_module_save(u32 module, const void* data, u32 length);
void port_module_restore(u32 module, void* data, u32 length);

#endif
