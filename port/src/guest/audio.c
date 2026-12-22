// The audio interface. The sound library fills a buffer every 5 ms from an interrupt; here
// port_audio_frame calls it as often as fits in one frame. The sound processor's program is
// replaced by a mixer in port/src/host/mixer.c.
#include "Dolphin/ai.h"
#include "Dolphin/dsp.h"
#include "Dolphin/os.h"

#include "platform.h"

// Samples per frame have a fraction, so count in units of 1/5994 sample.
#define UNITS 5994
#define VOICE_RATE 32000
#define STREAM_RATE 48000

static AIDCallback dmaCallback;
static u32 dmaAddress, dmaLength;
static BOOL dmaRunning;
static u32 dmaUnits;

static AISCallback streamCallback;
static BOOL streamPlaying;
static u32 streamTrigger, streamSamples, streamUnits;
static u8 streamLeft, streamRight;

// ---- Sound effects and voices ----

void AIInit(u8* stack) {}

AIDCallback AIRegisterDMACallback(AIDCallback callback) {
    AIDCallback old = dmaCallback;
    dmaCallback = callback;
    return old;
}

void AIInitDMA(u32 address, u32 length) {
    dmaAddress = address;
    dmaLength = length;
}

void AIStartDMA(void) {
    dmaRunning = TRUE;
}

void AIStopDMA(void) {
    dmaRunning = FALSE;
}

u32 AIGetDMAStartAddr(void) {
    return dmaAddress;
}

u32 AIGetDSPSampleRate(void) {
    return 0; // 32 kHz
}

static DSPTaskInfo* task;
static BOOL expectCommands;

void DSPInit(void) {}

DSPTaskInfo* DSPAddTask(DSPTaskInfo* info) {
    task = info;
    port_interrupt(info->init_cb, (u32)info);
    return info;
}

DSPTaskInfo* DSPCancelTask(DSPTaskInfo* info) {
    task = NULL;
    port_interrupt(info->done_cb, (u32)info);
    return info;
}

// The sound library sends 0xBABE with the length of the first command list, then its address.
void DSPSendMailToDSP(u32 mail) {
    if (!expectCommands) {
        expectCommands = mail >> 16 == 0xBABE;
        return;
    }
    expectCommands = FALSE;
    port_dsp_run((const void*)mail);
    if (task) {
        port_interrupt(task->res_cb, (u32)task);
    }
}

u32 DSPCheckMailToDSP(void) {
    return 0;
}

// The program itself is not used, but the sound library refers to it.
u16 dspSlave[1];

// ---- Streamed music ----

static void update_stream(void) {
    port_stream_control(streamPlaying, streamLeft, streamRight);
}

AISCallback AIRegisterStreamCallback(AISCallback callback) {
    AISCallback old = streamCallback;
    streamCallback = callback;
    return old;
}

void AIResetStreamSampleCount(void) {
    streamSamples = 0;
}

void AISetStreamTrigger(u32 trigger) {
    streamTrigger = trigger;
}

void AISetStreamPlayState(u32 state) {
    streamPlaying = state;
    update_stream();
}

void AISetStreamVolLeft(u8 volume) {
    streamLeft = volume;
    update_stream();
}

void AISetStreamVolRight(u8 volume) {
    streamRight = volume;
    update_stream();
}

// ---- Clock ----

void port_audio_frame(void) {
    u32 samples = dmaRunning ? dmaLength / 4 : 160;

    dmaUnits += VOICE_RATE * 100;
    while (dmaUnits >= samples * UNITS) {
        dmaUnits -= samples * UNITS;
        port_audio_output(dmaRunning ? OSPhysicalToCached(dmaAddress) : NULL, samples);
        if (dmaRunning && dmaCallback) {
            dmaCallback();
        }
        samples = dmaRunning ? dmaLength / 4 : 160;
    }
    if (streamPlaying) {
        streamUnits += STREAM_RATE * 100;
        streamSamples += streamUnits / UNITS;
        streamUnits %= UNITS;
        if (streamCallback && streamSamples >= streamTrigger) {
            streamCallback(streamSamples);
        }
    }
}
