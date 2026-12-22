// Included before the SDK's memory card units, which call each other without prototypes.
#ifndef CARD_PORT_H
#define CARD_PORT_H

#include "Dolphin/card.h"
#include "Dolphin/exi.h"
#include "string.h"

int memcmp(const void* a, const void* b, size_t size);

int __CARDRead(s32 channel, u32 addr, s32 length, void* dst, CARDCallback callback);
s32 __CARDWrite(s32 channel, u32 addr, s32 length, void* dst, CARDCallback callback);
s32 __CARDUpdateFatBlock(s32 channel, CARDFatBlock* fat, CARDCallback callback);
s32 __CARDAllocBlock(s32 channel, u32 count, CARDCallback callback);
s32 __CARDFreeBlock(s32 channel, u16 block, CARDCallback callback);
s32 __CARDVerify(CARDControl* card);
s32 __CARDFormatRegionAsync(s32 channel, u16 encode, CARDCallback callback);
BOOL __CARDCompareFileName(CARDDir* entry, const char* name);
s32 __CARDAccess(CARDControl* card, CARDDir* entry);
s32 __CARDIsWritable(CARDControl* card, CARDDir* entry);
s32 __CARDIsReadable(CARDControl* card, CARDDir* entry);
BOOL __CARDIsOpened();
s32 __CARDSeek(CARDFileInfo* file, s32 length, s32 offset, CARDControl** card);
s32 __CARDUnlock(s32 channel, u8 flashID[12]);
u16 OSGetFontEncode(void);

#endif
