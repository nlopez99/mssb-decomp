// For the port's tests, which are compiled like the game and linked with all of it.
// port/tests/guest.test.mjs calls every function that starts with "test_".
#ifndef PORT_CHECK_H
#define PORT_CHECK_H

#include "platform.h"
#include "stdio.h"
#include "string.h"

// Fails the test, but goes on with it.
#define CHECK(condition) ((condition) ? (void)0 : check_failed(__FILE__, __LINE__, #condition))

#define CHECK_NEAR(value, expected, tolerance)                                                                         \
    do {                                                                                                               \
        f64 value_ = (value), expected_ = (expected);                                                                  \
        if (!(__builtin_fabs(value_ - expected_) <= (tolerance))) {                                                    \
            char text_[256];                                                                                           \
            sprintf(text_, "%s is %f, not %f", #value, value_, expected_);                                             \
            check_failed(__FILE__, __LINE__, text_);                                                                   \
        }                                                                                                              \
    } while (0)

static void check_failed(const char* file, int line, const char* text) {
    char message[512];
    sprintf(message, "FAILED %s:%d: %s", file, line, text);
    port_print(message);
}

// Keep the compiler from working out a result in advance.
static u32 hide(u32 value) {
    volatile u32 hidden = value;
    return hidden;
}

static f32 hide_float(f32 value) {
    volatile f32 hidden = value;
    return hidden;
}

static f64 hide_double(f64 value) {
    volatile f64 hidden = value;
    return hidden;
}

// A simple repeatable source of numbers.
static u32 check_seed;
static u32 next_random(void) {
    check_seed = check_seed * 1664525 + 1013904223;
    return check_seed >> 8;
}
static f32 next_float(f32 low, f32 high) {
    return low + (high - low) * (f32)(next_random() & 0xFFFF) / 65536.0f;
}

#endif
