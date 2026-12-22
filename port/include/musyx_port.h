// Included before every MusyX unit. The library calls these across files without prototypes,
// which WebAssembly does not allow.
#ifndef MUSYX_PORT_H
#define MUSYX_PORT_H

#include "musyx/musyx_priv.h"
#include "Dolphin/os.h"
#include "string.h"

void streamKill(u32 voice);
void streamHandle(void);
void streamCorrectLoops(void);
void vsSampleUpdates(void);
void s3dHandle(void);
void s3dKillAllEmitter(void);
void vidInit(void);
void macInit(void);
u32 macPostMessage(u32 vid, s32 mesg);
void inpFXCopyCtrl(u8 ctrl, SYNTH_VOICE* dvoice, SYNTH_VOICE* svoice);

void synthHandle(u32 deltaTime);
void synthForceLowPrecisionUpdate(SYNTH_VOICE* svoice);
void synthStartSynthJobHandling(SYNTH_VOICE* svoice);
void synthInitPortamento(SYNTH_VOICE* svoice);
void synthInitAllocationAids(void);
void synthKillAllVoices(unsigned char musiconly);
void synthKeyStateUpdate(SYNTH_VOICE* svoice);

void seqHandle(u32 deltaTime);
void seqStop(u32 seqId);
void seqPause(u32 seqId);
void seqContinue(u32 seqId);
void seqMute(u32 seqId, u32 mask1, u32 mask2);
void seqKillAllInstances(void);
void seqKillInstancesByGroupID(u16 sgid);

u32 hwFrq2Pitch(u32 frq);
void hwOff(s32 vid);
void hwSetMesgCallback(SND_MESSAGE_CALLBACK callback);
void hwSyncSampleMem(void);
void hwSetSaveSampleCallback(ARAMUploadCallback callback, unsigned long chunckSize);
void hwInitIrq(void);
void hwExitIrq(void);
void hwIRQEnterCritical(void);
void hwIRQLeaveCritical(void);

u32 salExitDspCtrl(void);
u32 salAddStudioInput(DSPstudioinfo* stp, SND_STUDIO_INPUT* desc);
unsigned long salRemoveStudioInput(DSPstudioinfo* stp, SND_STUDIO_INPUT* desc);
void salHandleAuxProcessing(void);

void aramInit(unsigned long length);
void aramExit(void);
void aramSyncTransferQueue(void);
size_t aramGetUserBytes(size_t addr);
size_t aramGetFirstUserAddress(void);
void aramSetUploadCallback(void* (*callback)(unsigned long, unsigned long), unsigned long chunkSize);

static inline f32 fmaf(f32 x, f32 y, f32 z) { return (f32)((f64)x * y + z); }

#endif
