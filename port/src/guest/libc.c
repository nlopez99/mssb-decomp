// The parts of the C library that the original used PowerPC assembly for, or that wrote to the
// debugger. The rest is the original Metrowerks code.
#include "math.h"
#include "stdio.h"
#include "string.h"

#include "PowerPC_EABI_Support/MSL_C/MSL_Common/ansi_files.h"

#include "platform.h"

int errno;

size_t strlen(const char* text) {
    const char* end = text;
    while (*end) {
        end++;
    }
    return end - text;
}

char* strncpy(char* to, const char* from, size_t size) {
    size_t i = 0;
    for (; i < size && from[i]; i++) {
        to[i] = from[i];
    }
    for (; i < size; i++) {
        to[i] = 0;
    }
    return to;
}

char* strcpy(char* to, const char* from) {
    char* out = to;
    while ((*out++ = *from++)) {
    }
    return to;
}

char* strcat(char* to, const char* from) {
    strcpy(to + strlen(to), from);
    return to;
}

int strncmp(const char* a, const char* b, size_t size) {
    for (; size; size--, a++, b++) {
        if (*a != *b) {
            return *(const u8*)a - *(const u8*)b;
        }
        if (!*a) {
            break;
        }
    }
    return 0;
}

int strcmp(const char* a, const char* b) {
    return strncmp(a, b, (size_t)-1);
}

char* strchr(const char* text, int value) {
    for (; *text != (char)value; text++) {
        if (!*text) {
            return NULL;
        }
    }
    return (char*)text;
}

void* memchr(u8* at, int value, size_t size) {
    for (; size; size--, at++) {
        if (*at == (u8)value) {
            return at;
        }
    }
    return NULL;
}

int memcmp(const void* a, const void* b, size_t size) {
    const u8* x = a;
    const u8* y = b;
    for (; size; size--, x++, y++) {
        if (*x != *y) {
            return *x - *y;
        }
    }
    return 0;
}

void* memcpy(void* to, const void* from, size_t size) {
    return __builtin_memcpy(to, from, size);
}

void* memmove(void* to, const void* from, size_t size) {
    return __builtin_memmove(to, from, size);
}

void* memset(void* to, int value, size_t size) {
    return __builtin_memset(to, value, size);
}

size_t wcstombs(char* to, const wchar_t* from, size_t size) {
    size_t i;
    for (i = 0; i < size; i++) {
        to[i] = (char)from[i];
        if (!from[i]) {
            break;
        }
    }
    return i;
}

// Only the console streams exist.
FILE __files[4];

int fwide(FILE* stream, int mode) {
    return -1;
}

size_t fwrite(const void* data, size_t size, size_t count, FILE* stream) {
    port_log(data, size * count);
    return count;
}

void __begin_critical_region(int region) {}
void __end_critical_region(int region) {}

// __builtin_sqrt would call sqrt itself to report errors.
float sqrtf(float x) {
    return __builtin_elementwise_sqrt(x);
}

double sqrt(double x) {
    return __builtin_elementwise_sqrt(x);
}

// The compiler makes this of pow(2, x), so it must not call pow itself.
double exp2(double x) {
    return __ieee754_pow(2.0, x);
}

// The original wrappers jump to these with the arguments still in registers.
double atan2(double y, double x) {
    return __ieee754_atan2(y, x);
}

double fmod(double x, double y) {
    return __ieee754_fmod(x, y);
}

double pow(double x, double y) {
    return __ieee754_pow(x, y);
}
