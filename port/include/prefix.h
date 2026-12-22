// Included before every guest source file. Supplies the Metrowerks intrinsics the game uses.
#ifndef PORT_PREFIX_H
#define PORT_PREFIX_H

#define PORT 1

static inline int __abs(int x) { return x < 0 ? -x : x; }
static inline int __cntlzw(unsigned int x) { return x ? __builtin_clz(x) : 32; }
static inline double __fabs(double x) { return __builtin_fabs(x); }
static inline float __fabsf(float x) { return __builtin_fabsf(x); }
static inline double __fnabs(double x) { return -__builtin_fabs(x); }
static inline float __fnabsf(float x) { return -__builtin_fabsf(x); }
static inline double __fsel(double test, double a, double b) { return test >= 0.0 ? a : b; }
static inline float __fsels(float test, float a, float b) { return test >= 0.0f ? a : b; }
static inline double __frsqrte(double x) { return 1.0 / __builtin_elementwise_sqrt(x); }
static inline float __fres(float x) { return 1.0f / x; }

// Rotate `value` left and insert it under the mask that runs from bit `first` to bit `last`,
// counting from the most significant bit.
static inline unsigned int port_rotate_mask(int first, int last) {
    unsigned int low = 0xFFFFFFFFu >> first;
    unsigned int high = 0xFFFFFFFFu << (31 - last);
    return first <= last ? low & high : low | high;
}
static inline int port_rlwimi(int target, int value, int shift, int first, int last) {
    unsigned int mask = port_rotate_mask(first, last);
    unsigned int rotated = __builtin_rotateleft32((unsigned int)value, (unsigned int)shift);
    return (int)(((unsigned int)target & ~mask) | (rotated & mask));
}
#define __rlwimi port_rlwimi

#endif
