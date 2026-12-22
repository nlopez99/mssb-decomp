// The disc drive and the game's file loader. The console read 32 KB at a time and unpacked in
// a second thread. Here one request covers a whole file, and the browser reads and unpacks it
// in a worker, so loading does not hold up a frame.
#include "Dolphin/dvd.h"
#include "Dolphin/os.h"
#include "Unknown/File_0x800a64e0.h"
#include "static/dvd_work.h"
#include "static/dvdsys.h"
#include "static/static_800ACF14.h"
#include "static/graphic.h"

#include "platform.h"


// ---- Requests ----

typedef struct {
    Event callback; // called with the result and `argument`
    u32 argument;
    u32 length;
    u32 serial;
    BOOL busy;
} Request;

static Request requests[16];
static s32 driveStatus;

static u32 request_read(u32 offset, u32 length, u32 destination, u32 kind, u32 unpackedLength, u32 constants,
                        void* callback, u32 argument) {
    u32 i;
    for (i = 0; requests[i].busy; i++) {
        if (i == ARRAY_COUNT(requests) - 1) {
            OSPanic("disc.c", __LINE__, "too many disc reads\n");
        }
    }
    requests[i].callback = (Event)callback;
    requests[i].argument = argument;
    requests[i].length = length;
    requests[i].serial++;
    requests[i].busy = TRUE;
    port_disc_read(i, offset, length, destination, kind, unpackedLength, constants);
    return i;
}

static void finish(u32 i, u32 serial) {
    Request* request = &requests[i];
    // The game may have cancelled the read, and even started another one in its place.
    if (request->busy && request->serial == serial) {
        request->busy = FALSE;
        request->callback(request->length, request->argument);
    }
}

// The host calls this when the data is in memory, or with FALSE if the read failed. The game
// then shows its own disc error screen.
void port_disc_done(u32 i, BOOL good) {
    if (good) {
        port_post(finish, i, requests[i].serial);
    } else {
        driveStatus = DVD_STATE_FATAL_ERROR;
    }
}

static void cancel_request(u32 i) {
    if (requests[i].busy) {
        port_disc_cancel(i);
        requests[i].busy = FALSE;
    }
}

// ---- SDK functions. Files are found by the original code in dvdfs.c. ----

extern void __DVDFSInit(void);

void DVDInit(void) {
    __DVDFSInit();
}

static void block_done(u32 length, u32 argument) {
    DVDCommandBlock* block = (DVDCommandBlock*)argument;
    block->state = DVD_STATE_END;
    block->transferredSize = length;
    if (block->callback) {
        block->callback(length, block);
    }
}

BOOL DVDReadAbsAsyncPrio(DVDCommandBlock* block, void* address, s32 length, s32 offset, DVDCBCallback callback,
                         s32 priority) {
    block->state = DVD_STATE_BUSY;
    block->offset = offset;
    block->length = length;
    block->addr = address;
    block->transferredSize = 0;
    block->callback = callback;
    request_read(offset, length, (u32)address, DISC_TO_MEMORY, 0, 0, block_done, (u32)block);
    return TRUE;
}

static void cancel_block(DVDCommandBlock* block) {
    u32 i;
    if (block->state != DVD_STATE_BUSY) {
        return;
    }
    for (i = 0; i < ARRAY_COUNT(requests); i++) {
        if (requests[i].busy && requests[i].callback == block_done && requests[i].argument == (u32)block) {
            cancel_request(i);
        }
    }
    block->state = DVD_STATE_CANCELED;
    if (block->callback) {
        block->callback(DVD_RESULT_CANCELED, block);
    }
}

s32 DVDCancel(DVDCommandBlock* block) {
    cancel_block(block);
    return DVD_RESULT_GOOD;
}

BOOL DVDCancelAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    cancel_block(block);
    port_post(callback, DVD_RESULT_GOOD, (u32)block);
    return TRUE;
}

s32 DVDGetCommandBlockStatus(const DVDCommandBlock* block) {
    return block->state;
}

s32 DVDGetDriveStatus(void) {
    return driveStatus;
}

BOOL DVDCheckDisk(void) {
    return TRUE;
}

void DVDDumpWaitingQueue(void) {}

DVDDiskID* DVDGetCurrentDiskID(void) {
    return (DVDDiskID*)OSPhysicalToCached(0);
}

// ---- Streamed music. The host decodes and mixes it. ----

BOOL DVDPrepareStreamAbsAsync(DVDCommandBlock* block, u32 length, u32 offset, DVDCBCallback callback) {
    port_stream_start(offset, length);
    port_post(callback, DVD_RESULT_GOOD, (u32)block);
    return TRUE;
}

BOOL DVDCancelStreamAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    port_stream_stop();
    port_post(callback, DVD_RESULT_GOOD, (u32)block);
    return TRUE;
}

// The host always stops at the end of the file.
BOOL DVDStopStreamAtEndAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    port_post(callback, DVD_RESULT_GOOD, (u32)block);
    return TRUE;
}

BOOL DVDGetStreamPlayAddrAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    port_post(callback, DVD_RESULT_GOOD, (u32)block);
    return TRUE;
}

// The drive answers 1 while it plays and 0 after the end of the track.
BOOL DVDGetStreamErrorStatusAsync(DVDCommandBlock* block, DVDCBCallback callback) {
    port_post(callback, !port_stream_finished(), (u32)block);
    return TRUE;
}

extern BOOL fn_800A8518(s32 command);

// The original spins until the drive has finished the previous command.
void fn_800A86B4(s32 command) {
    while (!fn_800A8518(command)) {
        port_deliver();
    }
}

// ---- The game's file loader, src/static/dvdsys.c ----

static DVDFileInfo loadFile;
static u32 loadRequest;
static u32 loadSerial;

void fn_800A76BC(void) {
    DVDInit();
    lbl_803C6CF8.transfer.status = 1;
    gDataDecompressorValues._35C = NULL;
    lbl_803C6CF8.tempBuf = NULL;
    lbl_803C6CF8.fileInfo = &loadFile;
    lbl_803C6CF8.timeoutOn = 0;
}

void StartThreadForReadingFromDisk(void) {}

static u32 file_start(void) {
    if (!DVDFastOpen(lbl_803C6CF8.entryNum, lbl_803C6CF8.fileInfo)) {
        OSPanic("disc.c", __LINE__, "no file %d on the disc\n", lbl_803C6CF8.entryNum);
    }
    return lbl_803C6CF8.fileInfo->startAddr;
}

// Stop the current load.
void fn_800A7568(void) {
    lbl_803C6CF8.transfer.command = 0;
    lbl_803C6CF8.driveStatus = 0;
    if (lbl_803C6CF8.transfer.idle != 1) {
        cancel_block(&lbl_803C6CF8.fileInfo->cBlock);
        if (loadRequest) {
            cancel_request(loadRequest - 1);
            loadRequest = 0;
        }
        loadSerial++;
        gDataDecompressorValues.ShouldWriteDataFlag = FALSE;
        lbl_803C6CF8.transfer.status = 1;
    }
}

static void load_done(u32 length, u32 serial) {
    if (serial == loadSerial) {
        loadRequest = 0;
        lbl_803C6CF8.remaining = 0;
        gDataDecompressorValues.ShouldWriteDataFlag = FALSE;
        lbl_803C6CF8.transfer.status = 1;
    }
}

void* ARAMTransfer(AssetLoadInstructions* file, void* to, u8 mode, u32 aram) {
    u32 size = (file->compressedSize + 0x1F) & ~0x1F;
    u32 unpackedSize = file->originalDiskSize;
    BOOL packed = mode == 0 || mode == 3;

    fn_800A7568();
    lbl_803C6CF8._720 = file->compressionConstants;
    lbl_803C6CF8.readOffset = 0;
    lbl_803C6CF8.diskOffset = file->diskLocation;
    lbl_803C6CF8.diskSize = ((u32*)file)[1];
    gDataDecompressorValues.compressedFlag = file->compressionFlag;
    lbl_803C6CF8.instr = file;
    lbl_803C6CF8.mode = mode;
    if (to == NULL) {
        if (mode == 2) {
            OSPanic("disc.c", __LINE__, "no auxiliary memory address\n");
        }
        to = _OSAllocFromHeap(0x20, packed ? (unpackedSize + 0x1F) & ~0x1F : size);
    }
    lbl_803C6CF8.readSize = size;
    lbl_803C6CF8.remaining = size;
    lbl_803C6CF8.chunk = size;
    lbl_803C6CF8.bufStart = to;
    lbl_803C6CF8.readPtr = to;
    lbl_803C6CF8.bufEnd = to;
    lbl_803C6CF8.transfer.status = 0x200;
    gDataDecompressorValues.ShouldWriteDataFlag = packed;
    loadSerial++;
    if (mode < 3) {
        static const u8 kinds[] = { DISC_UNPACK, DISC_TO_MEMORY, DISC_TO_ARAM };
        loadRequest = 1 + request_read(file_start() + file->diskLocation, size, (u32)to, kinds[mode], unpackedSize,
                                       file->compressionConstants, load_done, loadSerial);
    } else {
        BOOL good = TRUE;
        if (packed) {
            good = port_aram_unpack(to, aram, size, unpackedSize, file->compressionConstants);
        } else {
            port_aram_to_memory(to, aram, size);
        }
        if (!good) {
            OSPanic("disc.c", __LINE__, "damaged data in auxiliary memory at %x\n", aram);
        }
        port_post(load_done, 0, loadSerial);
    }
    return to;
}

// Streamed files, which are movies. The original read 16 KB at a time.
#define STREAM_CHUNK 0x20000

static void read_next_chunk(void) {
    DvdSys* s = &lbl_803C6CF8;
    s32 available = s->writePtr >= s->readPtr ? s->bufEnd - s->writePtr : s->readPtr - s->writePtr;

    if (available > s->remaining) {
        available = s->remaining;
    }
    if (available > STREAM_CHUNK) {
        available = STREAM_CHUNK;
    }
    if (available != 0) {
        DVDReadAsyncPrio(s->fileInfo, s->writePtr, available, s->diskOffset + s->readOffset, fn_800A6F94, 2);
    }
}

void fn_800A6F94(s32 result, DVDFileInfo* file) {
    DvdSys* s = &lbl_803C6CF8;

    if (result <= 0) {
        return;
    }
    s->streamDone += result;
    s->readOffset += result;
    s->writePtr += result;
    s->remaining -= result;
    if (s->writePtr == s->bufEnd) {
        s->writePtr = s->bufStart;
    }
    if (s->streamDone == s->streamSize) {
        s->streamEnd = 1; // the buffer is full
        s->transfer.command = 0;
    } else if (s->readOffset == s->readSize) {
        s->transfer.status = 1;
    } else {
        read_next_chunk();
    }
}

void fn_800A6E24(AssetLoadInstructions* file, u8* buffer, s32 size) {
    DvdSys* s = &lbl_803C6CF8;

    fn_800A7568();
    s->instr = file;
    s->readOffset = 0;
    s->diskOffset = file->diskLocation;
    s->remaining = s->readSize = (file->compressedSize + 0x1F) & ~0x1F;
    s->writePtr = s->readPtr = s->bufStart = buffer;
    s->streamDone = 0;
    s->streamEnd = 0;
    s->streamSize = size;
    s->bufEnd = buffer + size;
    file_start();
    s->transfer.status = 0x400;
    read_next_chunk();
}

void fn_800A6D10(s32 consumed) {
    DvdSys* s = &lbl_803C6CF8;

    s->readPtr += consumed;
    if (s->readPtr >= s->bufEnd) {
        s->readPtr -= s->streamSize;
    }
    s->streamDone -= consumed;
    if (s->streamEnd) {
        s->transfer.command = 4;
        s->streamEnd = 0;
        read_next_chunk();
    }
}

void fn_800A6C80(void) {
    fn_800A7568();
    lbl_803C6CF8.remaining = 0;
    lbl_803C6CF8.streamDone = 0;
}

// The console did this in a thread, once per frame.
void port_disc_frame(void) {
    lbl_803C6CF8.driveStatus = DVDGetDriveStatus();
}
