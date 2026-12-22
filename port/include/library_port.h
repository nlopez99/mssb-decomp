// Included before every SDK unit. Some of them call each other without prototypes, which
// WebAssembly does not allow.
#ifndef LIBRARY_PORT_H
#define LIBRARY_PORT_H

#include "types.h"
#include "stdio.h"

void* memset(void* to, int value, size_t size);
void* memcpy(void* to, const void* from, size_t size);

int fwide(FILE* stream, int mode);

void __GXSetVCD(void);
void __GXSetVAT(void);
void __GXCalculateVLim(void);
void __GXUpdateBPMask(void);

#endif
