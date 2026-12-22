// The console's locked cache: 16 KB inside the processor that the original's assembly uses as
// fast memory. The port does without it, so only the comparison needs these functions.
#include "types.h"

#define BLOCK 32
#define MOST_BLOCKS 128 // in one transfer

void* port_original_cache(void); // where port/src/original/powerpc.c keeps it

static void* place(void* address) {
    return (u32)address >= 0xE0000000 ? (u8*)port_original_cache() + ((u32)address & 0x3FFF) : address;
}

static void move(void* to, void* from, u32 size) {
    u32* target = place(to);
    u32* source = place(from);
    for (; size != 0; size -= 4) {
        *target++ = *source++;
    }
}

void LCEnable(void) {}
void LCQueueWait(u32 length) {}
void LCLoadBlocks(void* to, void* from, u32 blocks) { move(to, from, (blocks ? blocks : MOST_BLOCKS) * BLOCK); }
void LCStoreBlocks(void* to, void* from, u32 blocks) { move(to, from, (blocks ? blocks : MOST_BLOCKS) * BLOCK); }

u32 LCLoadData(void* to, void* from, u32 size) {
    u32 blocks = (size + BLOCK - 1) / BLOCK;
    move(to, from, blocks * BLOCK);
    return (blocks + MOST_BLOCKS - 1) / MOST_BLOCKS;
}

u32 LCStoreData(void* to, void* from, u32 size) { return LCLoadData(to, from, size); }
