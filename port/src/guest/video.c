// The video interface and the game's draw thread. There is no scan-out to wait for: the browser
// asks for a frame and gets a finished one.
struct _GXRenderModeObj; // vi.h uses it without declaring it

#include "Dolphin/gx.h"
#include "Dolphin/os.h"
#include "Dolphin/vi.h"
#include "static/graphic.h"

#include "platform.h"

static VIRetraceCallback postRetrace;
static u32 retraceCount;

void VIInit(void) {}
void VIFlush(void) {}
void VIConfigure(const struct _GXRenderModeObj* mode) {}
void VISetNextFrameBuffer(void* buffer) {}

void VISetBlack(BOOL black) {
    port_gx_black(black);
}

// Everything that a frame would have brought has happened already.
void VIWaitForRetrace(void) {
    port_deliver();
}

u32 VIGetRetraceCount(void) {
    return retraceCount;
}

u32 VIGetNextField(void) {
    return VI_FIELD_ABOVE;
}

u32 VIGetTvFormat(void) {
    return VI_NTSC;
}

u32 VIGetDTVStatus(void) {
    return 0;
}

VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback callback) {
    return NULL; // only woke the threads
}

VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback callback) {
    VIRetraceCallback old = postRetrace;
    postRetrace = callback;
    return old;
}

void port_video_frame(void) {
    retraceCount++;
    if (postRetrace) {
        postRetrace(retraceCount);
    }
}

// ---- src/static/graphic.c ----

typedef struct DrawNode {
    u32 link; // the next node, with two flags in the low bits
    void (*draw)(struct DrawNode* node);
} DrawNode;

// The console woke a second thread here, which ran before this one could go on.
void fn_800A7BAC(u8 first) {
    GXRenderModeObj* mode = lbl_803C7420.rmode;
    DrawNode* node = (DrawNode*)lbl_803C7420.drawList;

    lbl_803C7420.field = first ? 2 : 0;
    lbl_803C7420.drawing = 1;
    GXSetViewport(0.0f, 0.0f, mode->fbWidth, mode->efbHeight, 0.0f, 1.0f);
    GXInvalidateVtxCache();
    while (node->link != 0) {
        u32 link = node->link;
        if (!(link & 1) && (link & 2) == lbl_803C7420.field && node->draw != NULL) {
            node->draw(node);
        }
        node = (DrawNode*)(link & ~3);
    }
    lbl_803C7420.drawing = 0;
    OSSignalSemaphore(&lbl_803C7420.drawSem);
}

// The end of a frame. The original waited for the display here.
void fn_800A7DB0(void) {
    GXSetColorUpdate(GX_TRUE);
    GXDrawDone();
    GXCopyDisp(lbl_803C7420.xfb, GX_TRUE);
    GXFlush();
    port_gx_present();
}
