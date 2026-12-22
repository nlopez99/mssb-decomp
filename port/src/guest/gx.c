// The part of the graphics library that talked to the hardware. The rest of the library is the
// original code, which writes commands to the write-gather pipe. The compiler turns those
// writes into appends to a buffer of the host, which port/src/host/commands.c reads.
#include "Dolphin/gx.h"
#include "Dolphin/hw_regs.h"
#include "Dolphin/os.h"

#include "platform.h"

static GXDrawSyncCallback syncCallback;
static GXDrawDoneCallback doneCallback;
static u16 syncToken;

// Stands in for the chip's registers. See port/include/gx_port.h.
u32 port_gx_registers[64];

// ---- The command buffer ----

void __GXFifoInit(void) {}

void GXInitFifoBase(GXFifoObj* fifo, void* base, u32 size) {
    port_gx_reset();
}

void GXSetCPUFifo(GXFifoObj* fifo) {}
void GXSetGPFifo(GXFifoObj* fifo) {}

void GXFlush(void) {
    if (gx->dirtyState) {
        __GXSetDirtyState();
    }
    port_gx_run();
}

// Between two of these calls the library writes far less than a draw call's data, so checking
// for room here is enough.
void GXBegin(GXPrimitive type, GXVtxFmt format, u16 count) {
    if (gx->dirtyState) {
        __GXSetDirtyState();
    }
    port_gx_reserve();
    GX_WRITE_U8(format | type);
    GX_WRITE_U16(count);
}

void GXCallDisplayList(void* list, u32 size) {
    if (gx->dirtyState) {
        __GXSetDirtyState();
    }
    port_gx_reserve();
    GX_WRITE_U8(GX_FIFO_CMD_CALL_DL);
    GX_WRITE_U32((u32)list);
    GX_WRITE_U32(size);
}

// Pushed register changes through a hardware bug between primitives.
void __GXSendFlushPrim(void) {
    gx->bpSentNot = GX_TRUE;
}

void __GXPEInit(void) {}
void __GXAbort(void) {}

void GXSetMisc(GXMiscToken token, u32 value) {
    switch (token) {
    case GX_MT_XF_FLUSH:
        gx->vNum = value;
        gx->vNumNot = !gx->vNum;
        gx->bpSentNot = GX_TRUE;
        if (gx->vNum) {
            gx->dirtyState |= GX_DIRTY_VCD;
        }
        break;
    case GX_MT_DL_SAVE_CONTEXT:
        gx->dlSaveContext = value != 0;
        break;
    case GX_MT_ABORT_WAIT_COPYOUT:
        gx->abtWaitPECopy = value != 0;
        break;
    default:
        break;
    }
}

// ---- Synchronization. The renderer never falls behind the game. ----

void GXSetDrawSync(u16 token) {
    GXFlush();
    syncToken = token;
    if (syncCallback) {
        port_post(syncCallback, token, 0);
    }
}

u16 GXReadDrawSync(void) {
    return syncToken;
}

GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback callback) {
    GXDrawSyncCallback old = syncCallback;
    syncCallback = callback;
    return old;
}

GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback callback) {
    GXDrawDoneCallback old = doneCallback;
    doneCallback = callback;
    return old;
}

GXBreakPtCallback GXSetBreakPtCallback(GXBreakPtCallback callback) {
    return NULL;
}

void GXSetDrawDone(void) {
    GXFlush();
    if (doneCallback) {
        port_post(doneCallback, 0, 0);
    }
}

void GXWaitDrawDone(void) {}

void GXDrawDone(void) {
    GXSetDrawDone();
}

void GXPixModeSync(void) {}

OSThread* GXSetCurrentGXThread(void) {
    return OSGetCurrentThread();
}

OSThread* GXGetCurrentGXThread(void) {
    return OSGetCurrentThread();
}

// ---- These only affect direct access to the frame buffer, which the game does not use ----

void GXPokeAlphaMode(GXCompare func, u8 threshold) {}
void GXPokeAlphaRead(GXAlphaReadMode mode) {}
void GXPokeAlphaUpdate(GXBool update) {}
void GXPokeBlendMode(GXBlendMode mode, GXBlendFactor source, GXBlendFactor destination, GXLogicOp op) {}
void GXPokeColorUpdate(GXBool update) {}
void GXPokeDstAlpha(GXBool enable, u8 alpha) {}
void GXPokeDither(GXBool dither) {}
void GXPokeZMode(GXBool compare, GXCompare func, GXBool update) {}

// ---- Performance counters ----

void GXSetGPMetric(GXPerf0 perf0, GXPerf1 perf1) {}
void GXClearGPMetric(void) {}
void GXReadGPMetric(u32* count0, u32* count1) { *count0 = *count1 = 0; }
u32 GXReadGP0Metric(void) { return 0; }
u32 GXReadGP1Metric(void) { return 0; }
void GXClearPixMetric(void) {}
void GXSetVCacheMetric(GXVCachePerf attribute) {}
void GXClearVCacheMetric(void) {}

void GXReadPixMetric(u32* topIn, u32* topOut, u32* bottomIn, u32* bottomOut, u32* clearIn, u32* copyClocks) {
    *topIn = *topOut = *bottomIn = *bottomOut = *clearIn = *copyClocks = 0;
}

void GXReadVCacheMetric(u32* check, u32* miss, u32* stall) {
    *check = *miss = *stall = 0;
}
