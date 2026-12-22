// Controllers. The page writes their state before each frame.
#include "Dolphin/pad.h"
#include "Dolphin/si.h"

#include "platform.h"

BOOL PADInit(void) {
    return TRUE;
}

// Returns a bit for each controller with a rumble motor, highest bit first.
u32 PADRead(PADStatus* status) {
    u32 motors = 0;
    u32 i;

    port_pad_read(status);
    for (i = 0; i < PAD_MAX_CONTROLLERS; i++) {
        if (status[i].err == PAD_ERR_NONE) {
            motors |= PAD_CHAN0_BIT >> i;
        }
    }
    return motors;
}

BOOL PADReset(u32 mask) {
    return TRUE;
}

BOOL PADRecalibrate(u32 mask) {
    return TRUE;
}

void PADControlMotor(s32 channel, u32 command) {
    port_pad_rumble(channel, command == PAD_MOTOR_RUMBLE);
}

void SISetSamplingRate(u32 msec) {}
