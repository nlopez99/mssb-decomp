// Auxiliary memory. The host owns it; transfers are plain copies that finish at once.
#include "Dolphin/ar.h"
#include "Dolphin/os.h"

#include "platform.h"

u32 ARInit(u32* stack, u32 count) {
    return ARGetBaseAddress();
}

u32 ARGetBaseAddress(void) {
    return __AR_ARAM_USR_BASE_ADDR;
}

u32 ARGetSize(void) {
    return ARAM_SIZE;
}

void ARQInit(void) {}

void ARQFlushQueue(void) {}

void ARQSetChunkSize(u32 size) {}

u32 ARQGetChunkSize(void) {
    return ARQ_CHUNK_SIZE_DEFAULT;
}

void ARQRemoveOwnerRequest(u32 owner) {}

void ARQPostRequest(ARQRequest* request, u32 owner, u32 type, u32 priority, u32 source, u32 destination, u32 length,
                    ARQCallback callback) {
    request->next = NULL;
    request->owner = owner;
    request->type = type;
    request->priority = priority;
    request->source = source;
    request->dest = destination;
    request->length = length;
    request->callback = callback;
    if (type == ARQ_TYPE_MRAM_TO_ARAM) {
        port_memory_to_aram(destination, (const void*)source, length);
    } else {
        port_aram_to_memory((void*)destination, source, length);
    }
    port_interrupt(callback, (u32)request);
}
