// Memory cards. The original card library manages the file system. This file replaces the
// layer below it, which talked to the hardware, with transfers to a raw card image. The image
// has the same layout as a .raw file from other GameCube tools.
#include "Dolphin/card.h"
#include "Dolphin/exi.h"
#include "Dolphin/os.h"
#include "string.h"

#include "platform.h"

// ---- Transfers. They finish at once, but report it like the hardware did: later. ----

static void transfer_done(u32 channel, u32 result) {
    CARDControl* card = &__CARDBlock[channel];
    CARDCallback callback = card->xferCallback;

    if (card->apiCallback == NULL) {
        __CARDPutControlBlock(card, result);
    }
    if (callback) {
        card->xferCallback = NULL;
        callback(channel, result);
    }
}

// The caller continues a longer transfer from where `addr` and `buffer` point afterwards.
static BOOL start_transfer(s32 channel, u32 address, s32 length, void* memory, CARDCallback callback) {
    CARDControl* card = &__CARDBlock[channel];
    if (!card->attached) {
        return FALSE;
    }
    card->xferCallback = callback;
    card->addr = address + length;
    card->buffer = (u8*)memory + length;
    card->xferred += length;
    port_post(transfer_done, channel, CARD_RESULT_READY);
    return TRUE;
}

int __CARDRead(s32 channel, u32 address, s32 length, void* to, CARDCallback callback) {
    if (!start_transfer(channel, address, length, to, callback)) {
        return CARD_RESULT_NOCARD;
    }
    port_card_read(channel, address, to, length);
    return CARD_RESULT_READY;
}

s32 __CARDWrite(s32 channel, u32 address, s32 length, void* from, CARDCallback callback) {
    if (!start_transfer(channel, address, length, from, callback)) {
        return CARD_RESULT_NOCARD;
    }
    port_card_write(channel, address, from, length);
    return CARD_RESULT_READY;
}

s32 CARDGetXferredBytes(s32 channel) {
    return __CARDBlock[channel].xferred;
}

// The SDK's version takes no parameters, unlike its callers.
BOOL __CARDIsOpened(CARDControl* card, s32 fileNo) {
    return FALSE;
}

// The SDK's own version forgets to return the result.
s32 CARDCheckAsync(s32 channel, CARDCallback callback) {
    static s32 transferred;
    return CARDCheckExAsync(channel, &transferred, callback);
}

// Images do not need erasing before a write. The library's upper layer uses eraseCallback itself.
static void erase_done(u32 channel, u32 result) {
    CARDControl* card = &__CARDBlock[channel];
    CARDCallback callback = card->exiCallback;

    if (callback) {
        card->exiCallback = NULL;
        callback(channel, result);
    }
}

s32 __CARDEraseSector(s32 channel, u32 address, CARDCallback callback) {
    if (!__CARDBlock[channel].attached) {
        return CARD_RESULT_NOCARD;
    }
    __CARDBlock[channel].exiCallback = callback;
    port_post(erase_done, channel, CARD_RESULT_READY);
    return CARD_RESULT_READY;
}

s32 __CARDEnableInterrupt(s32 channel, BOOL enable) {
    return CARD_RESULT_READY;
}

s32 __CARDClearStatus(s32 channel) {
    return CARD_RESULT_READY;
}

s32 __CARDReadStatus(s32 channel, u8* status) {
    *status = 0x40; // unlocked
    return CARD_RESULT_READY;
}

s32 __CARDUnlock(s32 channel, u8 flashID[12]) {
    return CARD_RESULT_READY;
}

// Files belong to the game whose number is on the disc. That is at the start of memory, but the
// library takes address 0 for "no disc".
void __CARDSetDiskID(const DVDDiskID* unused) {
    static DVDDiskID id;
    id = *DVDGetCurrentDiskID();
    __CARDBlock[0].diskID = __CARDBlock[1].diskID = &id;
}

// ---- The expansion interface, as far as the card library uses it ----

static OSSram sram;
static OSSramEx sramEx;

// A card holds the number of its memory chip, scrambled with the time when it was formatted,
// and the library rejects a copy on another chip. An image has no chip, so give it the right
// number. Images from other tools then work as well.
static void adopt_card(s32 channel) {
    static CARDID id;
    OSTime random;
    u8 sum = 0;
    s32 i;

    port_card_read(channel, 0, &id, sizeof(id));
    random = *(OSTime*)&id.serial[12];
    for (i = 0; i < 12; i++) {
        random = (random * 1103515245 + 12345) >> 16;
        sramEx.flashID[channel][i] = id.serial[i] - (u8)random;
        sum += sramEx.flashID[channel][i];
        random = ((random * 1103515245 + 12345) >> 16) & 0x7FFF;
    }
    sramEx.flashIDCheckSum[channel] = ~sum;
}

s32 EXIGetID(s32 channel, u32 device, u32* id) {
    *id = port_card_size(channel); // with 8 KB sectors and the shortest delay
    return *id != 0;
}

s32 EXIProbeEx(s32 channel) {
    return port_card_size(channel) ? 1 : -1;
}

BOOL EXIProbe(s32 channel) {
    return port_card_size(channel) != 0;
}

u32 EXIGetState(s32 channel) {
    return 0;
}

BOOL EXIAttach(s32 channel, EXICallback callback) {
    if (port_card_size(channel) == 0) {
        return FALSE;
    }
    adopt_card(channel);
    return TRUE;
}

BOOL EXIDetach(s32 channel) {
    return TRUE;
}

BOOL EXILock(s32 channel, u32 device, EXICallback callback) {
    return TRUE;
}

BOOL EXIUnlock(s32 channel) {
    return TRUE;
}

EXICallback EXISetExiCallback(s32 channel, EXICallback callback) {
    return NULL;
}

// Only the parts of the card library that this file replaces used these.
BOOL EXISelect(s32 channel, u32 device, u32 frequency) {
    return FALSE;
}

BOOL EXIDeselect(s32 channel) {
    return FALSE;
}

BOOL EXIImmEx(s32 channel, void* buffer, s32 length, u32 type) {
    return FALSE;
}

BOOL EXIDma(s32 channel, void* buffer, s32 length, u32 type, EXICallback callback) {
    return FALSE;
}

// ---- Settings memory ----

OSSram* __OSLockSram(void) {
    return &sram;
}

BOOL __OSUnlockSram(BOOL commit) {
    return TRUE;
}

OSSramEx* __OSLockSramEx(void) {
    return &sramEx;
}

BOOL __OSUnlockSramEx(BOOL commit) {
    return TRUE;
}

u16 OSGetFontEncode(void) {
    return 0;
}
