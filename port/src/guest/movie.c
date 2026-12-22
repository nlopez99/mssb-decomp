// Movie playback. The console decoded in a background thread that waited for free buffers, for
// the disc and for the clock. The port gives the decoder one step per frame instead. This file
// contains the original unit, because the step needs its private variables.
#include "Dolphin/gx.h"

#include "platform.h"

// The original flushed each converted picture from the cache with assembly.
#define GXInitTexObj(object, data, width, height, ...) \
    (port_written(data, (width) * (height)*4), GXInitTexObj(object, data, width, height, __VA_ARGS__))

#include <movie.c>

static BOOL waitingForEnd;

static BOOL stream_has(u32 size) {
    return lbl_803C6CF8.streamDone >= size;
}

// The decoder can store a picture in any of the last four buffers that is not waiting to be
// shown. fn_800AF5FC repeats this test and would spin without a free buffer.
static BOOL buffer_free(MoviePlayer* player) {
    u32 current = 0;
    u32 i;

    if (player->playMode & 1) {
        current = player->audioBytes * 1000000 / (player->sampleRate * 4) / player->frameDuration;
    } else if (player->pausedTime != 0) {
        current = OSTicksToMicroseconds(OSGetTime() - player->pausedTime) / player->frameDuration;
    }
    for (i = 2; i < 6; i++) {
        if (player->queue[i]->state != 1 || current > player->queue[i]->number) {
            return TRUE;
        }
    }
    return FALSE;
}

static void end_movie(MoviePlayer* player) {
    updateLastFrame(player);
    if (player->currentFrame < player->frameCount) {
        return;
    }
    waitingForEnd = FALSE;
    if (!(player->playMode & 2)) {
        lbl_803CC170 = NULL;
        player->flags = 4;
    } else if (!rewindMovie(player)) {
        player->flags = 4;
        lbl_803CC170 = NULL;
    }
}

static void decode(MoviePlayer* player) {
    u32 pictures = player->decodedFrames;
    // Audio and video records alternate. One picture per frame is twice the rate of the movies.
    while (player->decodedFrames == pictures && buffer_free(player)) {
        if (lbl_803CC180 == 0 && !stream_has(sizeof(player->block)) && player->blockIndex + 1 < player->blockCount) {
            break; // the disc has not caught up
        }
        lbl_803CC19C = fn_800AF1A8(player);
        if (lbl_803CC19C == 1) {
            break;
        }
        if (lbl_803CC19C == 2) {
            OSPanic("movie.c", 637, lbl_800E7B98);
        }
        if (lbl_803CC19C == 3) {
            waitingForEnd = TRUE;
            break;
        }
    }
}

static void stop_movie(MoviePlayer* player) {
    s32 i;

    if (player != NULL) {
        player->flags = 4;
        fn_800A6C80();
        for (i = 0; i < 6; i++) {
            player->frames[i].state = 0;
        }
        resetPlayback(player);
    }
    waitingForEnd = FALSE;
    lbl_803CC170 = NULL;
}

void port_movie_frame(void) {
    OSMessage message;

    if (!lbl_803CC17F) {
        return;
    }
    while (OSReceiveMessage(&lbl_802FB870, &message, OS_MESSAGE_NOBLOCK)) {
        switch ((s32)message) {
        case 0:
            waitingForEnd = FALSE;
            if (MovStreamThread(lbl_803CC170)) {
                lbl_803CC17D = 1;
            }
            break;
        case 1:
            if (lbl_803CC170 != NULL) {
                startPlayback(lbl_803CC170);
            }
            break;
        case 2:
            stop_movie(lbl_803CC170);
            break;
        case 3:
            lbl_803CC182 = 0;
            lbl_803CC17D = 0;
            break;
        case 4:
            lbl_803CC182 = 0;
            AIRegisterDMACallback(lbl_803CC18C);
            lbl_803CC18C = NULL;
            lbl_803CC17E = 0;
            lbl_803CC17F = 0;
            return;
        }
    }
    lbl_803CC17E = !lbl_803CC17C;
    if (lbl_803CC17C || lbl_803CC170 == NULL || !(lbl_803CC170->flags & 1)) {
        return;
    }
    if (waitingForEnd) {
        end_movie(lbl_803CC170);
    } else {
        decode(lbl_803CC170);
    }
}
