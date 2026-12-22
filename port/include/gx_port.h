// Included before the graphics library's start-up code, which writes a few registers of the
// chip. The port gives it ordinary memory for that.
#ifndef GX_PORT_H
#define GX_PORT_H

#include "Dolphin/gx.h"

extern u32 port_gx_registers[64];
#undef GX_CP_ADDR
#undef GX_PE_ADDR
#undef GX_PI_ADDR
#undef GX_MEM_ADDR
#define GX_CP_ADDR ((u32)port_gx_registers)
#define GX_PE_ADDR ((u32)port_gx_registers)
#define GX_PI_ADDR ((u32)port_gx_registers)
#define GX_MEM_ADDR ((u32)port_gx_registers)

#endif
