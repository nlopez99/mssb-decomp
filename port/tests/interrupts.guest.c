// Interrupts. Handlers run while interrupts are off, and returning from one brings back the state
// from before. The sound library stops for good without this.
#include "check.h"

#include "Dolphin/os.h"

static u32 order; // a digit for each step, the first one first

static void step(u32 digit) {
    order = order * 10 + digit;
}

static BOOL enabled(void) {
    BOOL result = OSDisableInterrupts();
    OSRestoreInterrupts(result);
    return result;
}

// Lets others interrupt it for a while, like the sound library's handler.
static void handler(u32 digit) {
    CHECK(!enabled());
    port_interrupt(step, digit + 2);
    step(digit);
    OSEnableInterrupts();
    step(digit + 3);
    OSDisableInterrupts();
    port_interrupt(step, digit + 5);
    step(digit + 4);
}

void test_interrupts_are_on_after_a_handler(void) {
    port_interrupt(handler, 1);
    CHECK(order == 13456);
    CHECK(enabled());
}

void test_events_are_handled_like_interrupts(void) {
    port_post(handler, 1, 0);
    CHECK(order == 0);
    port_deliver();
    CHECK(order == 13456);
    CHECK(enabled());
}

void test_interrupts_wait_while_they_are_off(void) {
    BOOL on = OSDisableInterrupts();
    CHECK(on);
    port_interrupt(step, 1);
    port_interrupt(handler, 2);
    CHECK(order == 0);
    OSRestoreInterrupts(on);
    CHECK(order == 124567);
    CHECK(enabled());
}

// Waiting works in places where interrupts are off, and leaves them off.
void test_waiting_with_interrupts_off(void) {
    BOOL on = OSDisableInterrupts();
    port_post(handler, 1, 0);
    port_deliver();
    CHECK(order == 1345);
    CHECK(!enabled());
    OSRestoreInterrupts(on);
    CHECK(order == 13456);
    CHECK(enabled());
}
