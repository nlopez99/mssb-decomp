// The console's operating system. The port has one thread: port/src/guest/main.c runs the
// game's other threads as function calls, so waiting means running queued events.
#include "Dolphin/os.h"
#include "stdio.h"
#include "string.h"

#include "platform.h"

extern int vsprintf(char* to, const char* format, va_list arguments);

// ---- Events ----

#define EVENT_COUNT 256

static struct {
    Event event;
    u32 a, b;
} events[EVENT_COUNT];
static u32 firstEvent, lastEvent;

void port_post(void* event, u32 a, u32 b) {
    if (!event) {
        return;
    }
    if (lastEvent - firstEvent == EVENT_COUNT) {
        OSPanic("os.c", __LINE__, "too many events\n");
    }
    events[lastEvent % EVENT_COUNT].event = (Event)event;
    events[lastEvent % EVENT_COUNT].a = a;
    events[lastEvent % EVENT_COUNT].b = b;
    lastEvent++;
}

static void handle(Event handler, u32 a, u32 b);

void port_deliver(void) {
    while (firstEvent != lastEvent) {
        u32 i = firstEvent++ % EVENT_COUNT;
        handle(events[i].event, events[i].a, events[i].b);
    }
}

void port_settle(void) {
    do {
        port_disc_wait();
        port_deliver();
    } while (firstEvent != lastEvent);
}

// ---- Interrupts ----

static BOOL interruptsDisabled;
static struct {
    Event handler;
    u32 argument;
} pending[32];
static u32 pendingCount;

// Handlers run with interrupts off. Returning from one brings back the state from before, which
// the sound library needs: its handler switches them on and off again.
static void handle(Event handler, u32 a, u32 b) {
    BOOL enabled = OSDisableInterrupts();
    handler(a, b);
    OSRestoreInterrupts(enabled);
}

void port_interrupt(void* handler, u32 argument) {
    if (!handler) {
        return;
    }
    if (!interruptsDisabled) {
        handle((Event)handler, argument, 0);
    } else if (pendingCount < ARRAY_COUNT(pending)) {
        pending[pendingCount].handler = (Event)handler;
        pending[pendingCount++].argument = argument;
    } else {
        OSPanic("os.c", __LINE__, "too many interrupts\n");
    }
}

BOOL OSDisableInterrupts(void) {
    BOOL enabled = !interruptsDisabled;
    interruptsDisabled = TRUE;
    return enabled;
}

BOOL OSEnableInterrupts(void) {
    BOOL enabled = !interruptsDisabled;
    interruptsDisabled = FALSE;
    while (pendingCount && !interruptsDisabled) {
        Event handler = pending[0].handler;
        u32 argument = pending[0].argument;
        pendingCount--;
        memmove(&pending[0], &pending[1], pendingCount * sizeof(pending[0]));
        handle(handler, argument, 0);
    }
    return enabled;
}

BOOL OSRestoreInterrupts(BOOL enable) {
    if (enable) {
        return OSEnableInterrupts();
    }
    return OSDisableInterrupts();
}

// ---- Messages ----

void port_print(const char* text) {
    port_log(text, strlen(text));
}

void OSReport(const char* format, ...) {
    char text[1024];
    va_list arguments;
    va_start(arguments, format);
    vsprintf(text, format, arguments);
    va_end(arguments);
    port_print(text);
}

void OSPanic(const char* file, int line, const char* format, ...) {
    char text[1024];
    va_list arguments;
    int length = sprintf(text, "%s:%d: ", file, line);
    va_start(arguments, format);
    vsprintf(text + length, format, arguments);
    va_end(arguments);
    port_fatal(text, strlen(text));
}

void OSRegisterVersion(const char* version) {}

// ---- Time ----

// Ticks since 1 January 2000. It advances once per frame, so a slow device slows the game
// down evenly, and the same input always gives the same result.
s64 port_clock;

OSTime OSGetTime(void) {
    return port_clock;
}

OSTick OSGetTick(void) {
    return (OSTick)port_clock;
}

OSTime __OSGetSystemTime(void) {
    return port_clock;
}

// ---- Threads ----

static OSThread onlyThread;

BOOL OSCreateThread(OSThread* thread, OSThreadStartFunction function, void* argument, void* stack, u32 size,
                    OSPriority priority, u16 attributes) {
    return TRUE;
}

s32 OSResumeThread(OSThread* thread) {
    return 0;
}

s32 OSSuspendThread(OSThread* thread) {
    return 0;
}

void OSCancelThread(OSThread* thread) {}

BOOL OSIsThreadSuspended(OSThread* thread) {
    return FALSE;
}

OSThread* OSGetCurrentThread(void) {
    return &onlyThread;
}

void OSInitThreadQueue(OSThreadQueue* queue) {
    queue->head = queue->tail = NULL;
}

void OSWakeupThread(OSThreadQueue* queue) {}

// Callers loop until what they wait for has happened.
void OSSleepThread(OSThreadQueue* queue) {
    port_settle();
}

s32 __OSReschedule(void) {
    return 0;
}

// The card library times out with these when the hardware does not answer.
void OSInitAlarm(void) {}
void OSCreateAlarm(OSAlarm* alarm) {}
void OSSetAlarm(OSAlarm* alarm, OSTime time, OSAlarmHandler handler) {}
void OSCancelAlarm(OSAlarm* alarm) {}

// ---- Settings ----

static u32 soundMode = OS_SOUND_MODE_STEREO;
static u32 progressiveMode;

u32 OSGetSoundMode(void) {
    return soundMode;
}

void OSSetSoundMode(u32 mode) {
    soundMode = mode;
}

u32 OSGetProgressiveMode(void) {
    return progressiveMode;
}

void OSSetProgressiveMode(u32 on) {
    progressiveMode = on;
}

// ---- Reset ----

static u32 resetCode;

BOOL OSGetResetButtonState(void) {
    return FALSE;
}

u32 OSGetResetCode(void) {
    return resetCode;
}

void port_set_reset_code(u32 code) {
    resetCode = code;
}

// The page starts a new instance of the game, which gets the code.
void OSResetSystem(int reset, u32 code, BOOL forceMenu) {
    port_restart(reset ? 0 : code | 0x80000000);
}

void OSRegisterResetFunction(OSResetFunctionInfo* info) {}

// ---- Processor ----

void DCInvalidateRange(void* address, u32 length) {}

void DCFlushRange(void* address, u32 length) {
    port_written(address, length);
}

void DCStoreRange(void* address, u32 length) {
    port_written(address, length);
}

void DCFlushRangeNoSync(void* address, u32 length) {
    port_written(address, length);
}

void DCStoreRangeNoSync(void* address, u32 length) {
    port_written(address, length);
}

void ICInvalidateRange(void* address, u32 length) {}

void PPCSync(void) {}

u32 PPCMfhid2(void) {
    return 0;
}

void PPCMthid2(u32 value) {}

void PPCMtwpar(u32 value) {}

// ---- Program modules ----

// The console loaded menus.rel, game.rel and challenge.rel from the disc. Here their code is
// part of the program. Loading one still has to reset its variables.
#define DECLARE_MODULE(name)                                                                                           \
    extern u8 __start_guest_##name##_data[], __stop_guest_##name##_data[];                                             \
    extern u8 __start_guest_##name##_bss[], __stop_guest_##name##_bss[];                                               \
    void name##_prolog(void);                                                                                          \
    void name##_epilog(void);
#define MODULE(name)                                                                                                   \
    {                                                                                                                  \
        __start_guest_##name##_data, __stop_guest_##name##_data, __start_guest_##name##_bss,                           \
            __stop_guest_##name##_bss, name##_prolog, name##_epilog,                                                   \
    }

DECLARE_MODULE(main)
DECLARE_MODULE(challenge)
DECLARE_MODULE(menus)
DECLARE_MODULE(game)

// In the order of the original module numbers, which start at 1.
static const struct {
    u8* data;
    u8* dataEnd;
    u8* bss;
    u8* bssEnd;
    void (*prolog)(void);
    void (*epilog)(void);
} modules[] = { MODULE(challenge), MODULE(menus), MODULE(game) };

u8* port_static_end(void) {
    u8* end = __stop_guest_main_data > __stop_guest_main_bss ? __stop_guest_main_data : __stop_guest_main_bss;
    u32 i;
    for (i = 0; i < ARRAY_COUNT(modules); i++) {
        end = modules[i].dataEnd > end ? modules[i].dataEnd : end;
        end = modules[i].bssEnd > end ? modules[i].bssEnd : end;
    }
    return end;
}

void port_modules_init(void) {
    u32 i;
    for (i = 0; i < ARRAY_COUNT(modules); i++) {
        port_module_save(i, modules[i].data, modules[i].dataEnd - modules[i].data);
    }
}

BOOL OSLink(OSModuleInfo* info, void* bss) {
    OSModuleHeader* header = (OSModuleHeader*)info;
    u32 i = info->id - 1;

    if (i >= ARRAY_COUNT(modules)) {
        OSPanic("os.c", __LINE__, "unknown program module %d\n", info->id);
    }
    port_module_restore(i, modules[i].data, modules[i].dataEnd - modules[i].data);
    memset(modules[i].bss, 0, modules[i].bssEnd - modules[i].bss);
    header->prolog = (u32)modules[i].prolog;
    header->epilog = (u32)modules[i].epilog;
    return TRUE;
}

BOOL OSUnlink(OSModuleInfo* info) {
    return TRUE;
}
