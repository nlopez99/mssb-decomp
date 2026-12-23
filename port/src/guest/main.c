// The game's main loop, cut into calls that the browser makes. This file contains the original
// unit, because the loop uses its private functions.
#include "guest_addresses.h"
#include "guest_layout.h"
#include "platform.h"

#define main original_main
#include <static_80008E00.c>
#undef main

#include "Dolphin/OS/OSBootInfo.h"

extern u32 __DVDLongFileNameFlag;
extern void port_disc_frame(void);
extern void port_movie_frame(void);
extern void port_audio_frame(void);
extern void port_video_frame(void);

s64 port_wide_result;

static u32 previousError;
static BOOL quitting;

// Lay out memory like the console's boot program. The page passes the disc's file table.
static void init_memory(u32 discHeader, u32 fileTable, u32 fileTableSize) {
    OSBootInfo* boot = (OSBootInfo*)OSPhysicalToCached(0);
    u8* low = (u8*)OSRoundUp32B(FIXED_END);
    u8* high = low + GUEST_ARENA_SIZE;

    __OSBusClock = BUS_CLOCK;
    __OSCoreClock = CORE_CLOCK;
    __DVDLongFileNameFlag = TRUE;
    port_copy_in(boot, discHeader, 0x20);
    high -= OSRoundUp32B(fileTableSize);
    port_copy_in(high, fileTable, fileTableSize);
    boot->memorySize = 0x01800000;
    boot->FSTLocation = high;
    boot->FSTMaxLength = fileTableSize;
    OSSetArenaLo(low);
    OSSetArenaHi(high);
}

// Where the game's memory ends.
u32 port_memory_end(void) {
    return OSRoundUp32B(FIXED_END) + GUEST_ARENA_SIZE;
}

void port_init(u32 discHeader, u32 fileTable, u32 fileTableSize, u32 resetCode) {
    port_modules_init();
    init_memory(discHeader, fileTable, fileTableSize);
    port_set_reset_code(resetCode);
    port_clock = (s64)((port_wall_clock() - 946684800000.0) * (TIMER_CLOCK / 1000));

    // From here on this follows the original main().
    initRenderMode(NULL, 0x40000, 0x10);
    fn_800BEC30(1);
    somethingSetTexturePointer();
    fn_800A7AD8();
    fn_800A76BC();
    fn_800A6870(0, 0x438); // disc reads do not time out
    StartThreadForReadingFromDisk();
    f_initSound();
    fn_800A983C();
    resetAllDrawingStructs_tonop();
    fn_800A7D7C(lbl_801181A0[lbl_803CBBC0], 0x10);
    fn_80021AA0();
    DrawShadows(0);
    fn_80036A3C();
    fn_800356B8();
    lbl_803CBBC2 = 0;
    lbl_803CBBC1 = 0;
    VISetPostRetraceCallback(PostRetraceCallback);
    lbl_80366158._20 = 0;
    lbl_80366158._23 = 0;
    lbl_80366158._21 = 0;
    lbl_80366158.resetCode = OSGetResetCode();
    minigamesSetSomePointers2();
    fn_8003A2EC();
    fn_8004B270();
    lbl_80366158._28 = 0;
    fn_80052188();
    fn_80064534();
}

// What the interrupts and the other threads did between two frames.
static void between_frames(void) {
    port_clock += (s64)(TIMER_CLOCK / FRAME_RATE);
    port_deliver();
    port_disc_frame();
    port_video_frame();
    port_movie_frame();
    port_audio_frame();
    port_deliver();
}

static void quit(void) {
    quitting = TRUE;
    AIRegisterStreamCallback(NULL);
    AISetStreamPlayState(0);
    soundQuit();
    fn_800A94C4();
    PADStopMotorHard(0);
    PADStopMotorHard(1);
    PADStopMotorHard(2);
    PADStopMotorHard(3);
    if (lbl_80366158._21 != 0) {
        OSResetSystem(TRUE, 0, TRUE);
    } else {
        OSResetSystem(lbl_803CBBA8 != 0, (fn_80023D3C() ? 2 : 0) | 1, FALSE);
    }
}

// One pass through the original loop.
void port_frame(void) {
    OSSemaphore* drawn = &lbl_803C7420.drawSem;
    u8 error;

    if (quitting) {
        return;
    }
    between_frames();
    if (previousError == 0) {
        fn_8001F16C();
        fn_8001AF98();
    }
    fn_800A7BAC(1);
    OSWaitSemaphore(drawn);
    if (previousError == 0) {
        fn_8001E784();
    }
    fn_800A7BAC(0);
    lbl_803CBBC0 ^= 1;
    fn_800A9520();
    fn_800A7D7C(lbl_801181A0[lbl_803CBBC0], 0x10);
    error = fn_80009028();
    if (previousError != error) {
        s32 failed;
        if (error == 0) {
            failed = fn_80021188(fn_80008E08);
            lbl_803CBBA8 = 0;
        } else {
            failed = fn_800211BC(fn_80008E08);
            lbl_803CBBA8 = 1;
        }
        if (failed != 0) {
            quit();
            return;
        }
    }
    previousError = error;
    updateSave(error);
    if (error != 0) {
        fn_8000F3E8(lbl_803CBBA0);
    } else {
        RunDrawScripts_with_stack_variables();
        fn_800B251C();
    }
    OSWaitSemaphore(drawn);
    fn_8003A090();
    GXFlush();
    if (GetDrawShadows()) {
        GXColor clear = { 0, 0, 0, 0 };
        GXSetCopyClear(clear, 0xFFFFFF);
    }
    fn_800A7DB0();
    if (lbl_803CBBB8 != NULL) {
        lbl_803CBBB8(fn_80023D3C());
    }
    lbl_803CBBB8 = NULL;
    if (checkReset(error)) {
        quit();
    }
}
