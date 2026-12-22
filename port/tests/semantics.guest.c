// The game relies on the console's byte order, its layout of structures and the results of
// PowerPC instructions. These tests cover what port/pass/GuestMemory.cpp has to keep.
#include "check.h"

#include <stdarg.h>

#include "Dolphin/os.h"
#include "guest_addresses.h"
#include "math.h"

// ---- Byte order ----

void test_byte_order(void) {
    u32 word = hide(0x11223344);
    u8* bytes = (u8*)&word;
    u16* halves = (u16*)&word;
    u8 buffer[24];
    u32 i;
    f64 number = hide_double(1.0);
    s64 wide = ((s64)hide(0x01020304) << 32) | hide(0x05060708);

    CHECK(bytes[0] == 0x11 && bytes[1] == 0x22 && bytes[2] == 0x33 && bytes[3] == 0x44);
    CHECK(halves[0] == 0x1122 && halves[1] == 0x3344);
    CHECK(((u32*)&number)[0] == 0x3FF00000 && ((u32*)&number)[1] == 0);
    CHECK(((u8*)&wide)[0] == 1 && ((u8*)&wide)[7] == 8);
    for (i = 0; i < 24; i++) {
        buffer[hide(i)] = i + 1;
    }
    // Aligned and unaligned.
    CHECK(*(u32*)(buffer + hide(0)) == 0x01020304);
    CHECK(*(u32*)(buffer + hide(5)) == 0x06070809);
    CHECK(*(u16*)(buffer + hide(3)) == 0x0405);
    CHECK(*(u64*)(buffer + hide(9)) == 0x0A0B0C0D0E0F1011ull);
    *(u32*)(buffer + hide(6)) = 0xAABBCCDD;
    CHECK(buffer[5] == 6 && buffer[6] == 0xAA && buffer[7] == 0xBB && buffer[8] == 0xCC && buffer[9] == 0xDD && buffer[10] == 11);
}

union Number {
    f32 f;
    u32 u;
    s16 h[2];
    u8 b[4];
};

void test_unions(void) {
    union Number n;
    n.f = hide_float(-2.5f);
    CHECK(n.u == 0xC0200000);
    CHECK(n.h[0] == (s16)0xC020 && n.b[1] == 0x20);
    n.b[0] = 0x40;
    CHECK(n.f == 2.5f);
}

typedef struct {
    u32 constants;
    u8 flag : 2;
    u8 unused : 2;
    u32 size : 28;
    u32 a : 1, b : 5, c : 26;
    s16 low : 4, middle : 7, high : 5;
} Fields;

void test_bitfields(void) {
    static const u8 file[] = { 0x00, 0x00, 0x04, 0x0B, 0x4A, 0xBC, 0xDE, 0xF1, 0xFC, 0x00, 0x00, 0x01, 0x9A, 0x35 };
    Fields fields;
    u8 bytes[sizeof(Fields)];
    memcpy(&fields, file, hide(sizeof(file)));
    CHECK(fields.constants == 0x40B);
    CHECK(fields.flag == 1 && fields.unused == 0 && fields.size == 0xABCDEF1);
    CHECK(fields.a == 1 && fields.b == 0x1F && fields.c == 1);
    CHECK(fields.low == -7 && fields.middle == -47 && fields.high == -11);
    fields.size = hide(0x1234567);
    fields.flag = hide(2);
    fields.b = hide(4);
    memcpy(bytes, &fields, sizeof(bytes));
    CHECK(bytes[4] == 0x81 && bytes[5] == 0x23 && bytes[6] == 0x45 && bytes[7] == 0x67);
    CHECK(bytes[8] == 0x90 && bytes[11] == 1);
}

// ---- Static data ----

typedef struct Node {
    const char* name;
    struct Node* next;
    int (*call)(int);
    u16 values[3];
    f32 number;
    f64 precise;
    s64 wide;
    u8* middle;
} Node;

static int twice(int x) { return x * 2; }
static int negative(int x) { return -x; }
static u8 block[64];
static Node second = { "second", NULL, negative, { 1, 2, 3 }, 0.5f, -1.25, -2, block + 63 };
static Node first = { "first", &second, twice, { 0x1234, 0, 0xFFFF }, 100.0f, 3.0, 0x123456789ABCDEFll, &block[16] };
static u32 zeroed[1000];
static const char* const names[] = { "zero", "one", NULL, "three" };
static u32 table[4][2] = { { 1, 2 }, { 3, 4 }, { 5, 6 }, { 7, 8 } };

void test_static_data(void) {
    Node* node = &first;
    u32 i, sum = 0;
    CHECK(strcmp(node->name, "first") == 0 && strcmp(node->next->name, "second") == 0);
    CHECK(node->call(hide(21)) == 42 && node->next->call(5) == -5);
    CHECK(node->values[0] == 0x1234 && node->values[2] == 0xFFFF && node->next->values[1] == 2);
    CHECK(node->number == 100.0f && node->next->number == 0.5f);
    CHECK(node->precise == 3.0 && node->next->precise == -1.25);
    CHECK(node->wide == 0x123456789ABCDEFll && node->next->wide == -2);
    CHECK(node->middle - block == 16 && node->next->middle == &block[63]);
    for (i = 0; i < 1000; i++) {
        sum |= zeroed[i];
    }
    CHECK(sum == 0);
    CHECK(strcmp(names[hide(3)], "three") == 0 && names[hide(2)] == NULL);
    CHECK(table[hide(2)][hide(1)] == 6 && (&table[0][0])[hide(5)] == 6);
}

// ---- Variables that the game forgets to set ----

static u32 unset(u32 choice) {
    u32 value;
    switch (choice) {
    case 1:
        value = 5;
        break;
    case 2:
        value = 9;
        break;
    }
    return value;
}

static u32 unset_in_loop(u32 rounds) {
    u32 i, sum = 0;
    for (i = 0; i < rounds; i++) {
        struct {
            u32 last, unused;
        } kept;
        if (i % 4 == 1) {
            kept.last = i;
        }
        sum += kept.last;
    }
    return sum;
}

void test_unset_variables(void) {
    CHECK(unset(hide(1)) == 5 && unset(hide(2)) == 9 && unset(hide(3)) == 0);
    CHECK(unset_in_loop(hide(8)) == 0 + 1 + 1 + 1 + 1 + 5 + 5 + 5);
}

// ---- The console's addresses, see port/tools/addresses.py ----

extern u8 lbl_800FE5D4[];
static u8* const inside = lbl_800FE5D4 + 5;
static void* const addresses[] = { (void*)0x40B, &inside, (u8*)0x1000 + 4 };

void test_console_addresses(void) {
    u8* list = lbl_800FE5D4;
    CHECK((u32)list == 0xFE5D4 && (u32)inside == 0xFE5D9 && *inside == 9);
    CHECK((u32)addresses[hide(0)] == 0x40B && (u32)addresses[hide(2)] == 0x1004 && *(u8**)addresses[hide(1)] == inside);
    // The game looks for 36 entries in this list of 12, and gets into the list that follows.
    CHECK(list[hide(11)] == 19 && list[hide(12)] == 0 && list[hide(13)] == 1 && list[hide(18)] == 1 && list[hide(19)] == 0);
    list[hide(20)] = 99;
    CHECK(((u8*)0xFE5E0)[8] == 99);
    list[hide(20)] = 2;
}

// Loading a program module resets its variables and leaves the others alone.
void test_module_loading(void) {
    OSModuleHeader header;
    u8 *data = (u8*)CHALLENGE_DATA_START, *bss = (u8*)CHALLENGE_BSS_START;
    u32 dataSize = CHALLENGE_DATA_END - CHALLENGE_DATA_START, bssSize = CHALLENGE_BSS_END - CHALLENGE_BSS_START;
    u8 before = data[-1], after = bss[bssSize];
    u32 i, sum = 0, used = 0;
    port_modules_init();
    for (i = 0; i < dataSize; i++) {
        sum += data[i] * (i + 1);
    }
    memset(data, 0x55, dataSize);
    memset(bss, 0x66, bssSize);
    data[-1] = 0x77;
    bss[bssSize] = 0x88;
    memset(&header, 0, sizeof(header));
    header.info.id = 1;
    CHECK(OSLink(&header.info, NULL) && header.prolog && header.epilog && header.prolog != header.epilog);
    for (i = 0; i < dataSize; i++) {
        sum -= data[i] * (i + 1);
    }
    for (i = 0; i < bssSize; i++) {
        used |= bss[i];
    }
    CHECK(sum == 0 && used == 0 && data[-1] == 0x77 && bss[bssSize] == 0x88);
    data[-1] = before;
    bss[bssSize] = after;
}

extern f32 sqrtf(f32 value);

void test_square_roots(void) {
    f64 root = sqrt(hide_double(-4.0));
    f32 length = sqrtf(hide_float(-4.0f));
    CHECK(root != root && length != length);
    CHECK(sqrt(hide_double(6.25)) == 2.5 && sqrtf(hide_float(6.25f)) == 2.5f && sqrt(hide_double(0.0)) == 0.0);
}

// The game's files often disagree about the sizes of a function's parameters and result. On the
// console, whoever receives such a value cuts it off. These are in bytes.guest.c.
extern s32 takes_byte(s32 value);
extern s32 takes_signed_byte(u32 value);
extern s32 takes_half(s32 value);
extern u8 gives_word(u32 value);
extern s32 gives_byte(u32 value);

void test_different_declarations(void) {
    CHECK(takes_byte(hide(0x1FF)) == 0xFF && takes_byte(hide(-2)) == 0xFE);
    CHECK(takes_signed_byte(hide(0x180)) == -128 && takes_signed_byte(hide(0x17F)) == 127);
    CHECK(takes_half(hide(0x10005)) == 1000 && takes_half(hide(0x18000)) == -0x8000);
    CHECK(gives_word(hide(0x1234)) == 0x34 && gives_byte(hide(0x1234)) == 0x34);
}

typedef struct {
    u8 far_away[0x9000];
    u32 field;
    u8 rest[0x5000];
    u16 last;
} Large;

void test_far_fields(void) {
    static Large large;
    Large* p = &large;
    u32 offset = hide(0x9000);
    p->field = 0x01020304;
    p->last = 0x0506;
    CHECK(((u8*)p)[offset] == 1 && ((u8*)p)[offset + 3] == 4);
    CHECK(p->rest[0x4FFF] == 0 && ((u8*)&p->last)[1] == 6);
    CHECK(*(u32*)((u8*)&p->last - (0x5000 + 4)) == 0x01020304);
}

void test_pointers(void) {
    u32 values[8];
    u32 *p, *end = values + 8;
    u32 i, sum = 0;
    s32 back = -(s32)hide(3);
    for (i = 0; i < 8; i++) {
        values[i] = i * i;
    }
    for (p = values; p < end; p++) {
        sum += *p;
    }
    CHECK(sum == 140);
    CHECK(end[back] == 25 && end - &values[hide(2)] == 6);
    CHECK((u32)&values[1] - (u32)&values[0] == 4 && &values[1] > &values[0]);
    p = &values[hide(4)];
    *--p = 7;
    *p++ += 1;
    CHECK(values[3] == 8 && *p == 16);
}

// ---- Loops that the compiler turns into SIMD code ----

void test_vector_loops(void) {
    static u8 bytes[100];
    static s16 shorts[100];
    static f32 floats[100];
    static u32 words[100];
    static u8 colors[25][4];
    u32 i, n = hide(97), sum = 0;
    f32 total = 0.0f;
    for (i = 0; i < n; i++) {
        bytes[i] = i * 3;
    }
    for (i = 0; i < n; i++) {
        shorts[i] = bytes[i] - 100;
    }
    for (i = 0; i < n; i++) {
        floats[i] = shorts[i] * 0.5f;
    }
    for (i = 0; i < n; i++) {
        words[n - 1 - i] = (u32)(floats[i] + 1000.0f);
    }
    for (i = 0; i < 24; i++) {
        colors[i][0] = i;
        colors[i][1] = i + 1;
        colors[i][2] = i + 2;
        colors[i][3] = 255;
    }
    for (i = 0; i < n; i++) {
        sum += words[i];
        total += floats[i];
    }
    for (i = 0; i < n; i++) {
        s32 value = (s32)((i * 3) & 0xFF) - 100;
        if (bytes[i] != ((i * 3) & 0xFF) || shorts[i] != value || floats[i] != value * 0.5f ||
            words[n - 1 - i] != (u32)(value * 0.5f + 1000.0f)) {
            CHECK(!"wrong element");
            break;
        }
    }
    CHECK(*(u32*)colors[7] == 0x070809FF);
    CHECK(bytes[97] == 0 && shorts[97] == 0 && floats[97] == 0.0f && words[97] == 0);
    CHECK(sum == 97702 && total == 726.0f);
}

void test_memory_functions(void) {
    u8 a[80], b[80];
    u32 i, size;
    struct { u32 x; u16 y; u8 z[7]; } from = { 1, 2, { 3, 4, 5, 6, 7, 8, 9 } }, to;
    for (size = 0; size <= 40; size += 1 + (size > 8) * 6) {
        for (i = 0; i < 80; i++) {
            a[i] = i;
            b[i] = 0xEE;
        }
        memcpy(b + 8, a + 3, hide(size));
        CHECK(b[7] == 0xEE && b[8 + size] == 0xEE);
        for (i = 0; i < size; i++) {
            CHECK(b[8 + i] == i + 3);
        }
        memmove(a + 5, a + 2, hide(size)); // overlap in both directions
        CHECK(size == 0 || (a[5] == 2 && a[4 + size] == size + 1));
        memmove(a + 1, a + 5, hide(size));
        CHECK(size == 0 || (a[1] == 2 && a[size] == size + 1));
        memset(b + 20, 0x55, hide(size));
        CHECK(b[20 + size] == (size + 20 < 8 + size ? b[20 + size] : 0xEE) || size + 20 < 8 + size);
        CHECK(size == 0 || (b[20] == 0x55 && b[19 + size] == 0x55));
    }
    to = from;
    CHECK(to.x == 1 && to.y == 2 && to.z[0] == 3 && to.z[6] == 9);
    CHECK(memcmp(&to.x, &from.x, 6) == 0 && memcmp("abc", "abd", 3) < 0);
}

// ---- Arithmetic ----

// The compiler knows these functions, and may put loads and stores in the place of a call.
#define COMPARE(size)                                                                                                  \
    do {                                                                                                               \
        CHECK(memcmp(one + 1, other + 1, size) == 0);                                                                  \
        CHECK(memcmp(one, other, size) == 0);                                                                          \
        other[size] ^= 1;                                                                                              \
        CHECK(memcmp(one, other, size) == 0);                                                                          \
        CHECK(memcmp(one + 1, other + 1, size) != 0);                                                                  \
        other[size] ^= 1;                                                                                              \
        CHECK(memcmp(TEXT, one, size) == 0);                                                                           \
        CHECK(memcmp(TEXT "+", one + 1, size) != 0);                                                                   \
    } while (0)

void test_known_functions(void) {
    static const char TEXT_[] = "0123456789abcdefghijklmnopqrstuvwxyz";
#define TEXT "0123456789abcdefghijklmnopqrstuvwxyz"
    static u8 one[40] ATTRIBUTE_ALIGN(32), other[40] ATTRIBUTE_ALIGN(32);
    char text[40];

    memcpy(one, TEXT_, sizeof(TEXT_));
    memcpy(other, TEXT_, sizeof(TEXT_));
    COMPARE(1);
    COMPARE(2);
    COMPARE(3);
    COMPARE(4);
    COMPARE(6);
    COMPARE(8);
    COMPARE(12);
    COMPARE(16);
    COMPARE(32);
    strcpy(text, "one");
    strcat(text, " two");
    CHECK(strlen(text) == 7 && strcmp(text, "one two") == 0 && strncmp(text, "one three", 5) == 0);
    strncpy(text, "a longer text", 8);
    CHECK(memcmp(text, "a longer", 8) == 0);
    sprintf(text, "plain");
    CHECK(strcmp(text, "plain") == 0 && strchr(text, 'i') == text + 3 && strchr(text, 'x') == NULL);
    sprintf(text, "%s", (char*)one + 30);
    CHECK(strcmp(text, "uvwxyz") == 0);
    sprintf(text, "%c", hide('Q'));
    CHECK(text[0] == 'Q' && text[1] == 0);
}

void test_division(void) {
    s32 minimum = (s32)hide(0x80000000);
    // The processor does not trap. The result comes from its documentation and tests on it.
    CHECK((s32)hide(7) / (s32)hide(0) == 0 && (s32)hide(-7) / (s32)hide(0) == -1);
    CHECK(hide(7) / hide(0) == 0 && hide(7) % hide(0) == 7);
    CHECK(minimum / (s32)hide(-1) == -1);
    CHECK((s32)hide(-7) / 2 == -3 && (s32)hide(-7) % 2 == -1 && (s32)hide(-7) >> 1 == -4);
    CHECK((s64)hide(7) / (s64)hide(0) == 0 && (u64)hide(7) % (u64)hide(0) == 7);
    CHECK(((s64)minimum << 32) / (s64)(s32)hide(-1) == -1);
    CHECK(((s64)(s32)hide(-7) << 32) / (s64)hide(2) == -7ll << 31);
}

void test_shifts(void) {
    CHECK(hide(1) << hide(31) == 0x80000000 && hide(1) << hide(32) == 0 && hide(5) >> hide(35) == 0);
    CHECK((s32)hide(-8) >> hide(40) == -1 && (s32)hide(8) >> hide(33) == 0);
    CHECK(hide(3) << hide(64) == 3);
    CHECK(((s64)hide(1) << hide(40)) == 0x10000000000ll);
}

void test_conversions(void) {
    CHECK((s32)hide_float(-1.9f) == -1 && (s32)hide_float(3.0e10f) == 0x7FFFFFFF);
    CHECK((s32)hide_float(-3.0e10f) == (s32)0x80000000);
    CHECK((s32)(hide_float(0.0f) / hide_float(0.0f)) == (s32)0x80000000 && (u32)(hide_float(0.0f) / hide_float(0.0f)) == 0xFFFFFFFF);
    CHECK((u8)(hide_float(0.0f) / hide_float(0.0f)) == 0 && (s16)(hide_float(0.0f) / hide_float(0.0f)) == 0);
    CHECK((u8)hide_float(300.0f) == 44 && (s16)hide_float(40000.0f) == (s16)40000);
    CHECK((u32)hide_float(3.0e9f) == 3000000000u && (u32)hide_double(4294967295.0) == 0xFFFFFFFF);
    CHECK((f32)(s32)hide(-5) == -5.0f && (f32)hide(0xFFFFFFFF) == 4294967296.0f);
    CHECK((char)hide(200) < 0 && sizeof(wchar_t) == 2);
    CHECK((s32)hide(0x7FFFFFFF) + 1 < 0); // integers wrap
}

// ---- Calls ----

static u32 sum_arguments(const char* kinds, ...) {
    va_list arguments;
    f64 sum = 0.0;
    va_start(arguments, kinds);
    for (; *kinds; kinds++) {
        switch (*kinds) {
        case 'i':
            sum += va_arg(arguments, int);
            break;
        case 'd':
            sum += va_arg(arguments, double);
            break;
        case 'l':
            sum += (f64)va_arg(arguments, s64);
            break;
        case 's':
            sum += strlen(va_arg(arguments, char*));
            break;
        }
    }
    va_end(arguments);
    return (u32)sum;
}

void test_variable_arguments(void) {
    char text[200];
    CHECK(sum_arguments("") == 0);
    CHECK(sum_arguments("idilsd", hide(1), 2.5, 3, (s64)4, "12345", 6.5) == 22);
    CHECK(sum_arguments("iiiiiiiiiiiidddddddddddd", 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
                        1.0, 1.0, 1.0, 1.0, 1.0, 1.0) == 24);
    sprintf(text, "%d|%5d|%-5d|%05d|%x|%08X|%c|%s|%10s|%u", -12, 34, 56, 78, 0xBEEF, 0xBEEF, 'Q', "text", "right", 4000000000u);
    CHECK(strcmp(text, "-12|   34|56   |00078|beef|0000BEEF|Q|text|     right|4000000000") == 0);
    sprintf(text, "%f|%.2f|%8.3f|%.0f|%e|%%", 1.5, 3.14159, -2.0, 7.0, 12345.678);
    CHECK(strcmp(text, "1.500000|3.14|  -2.000|7|1.234568e+04|%") == 0);
    sprintf(text, "%lld %s", 1234567890123ll, "end");
    CHECK(strcmp(text, "1234567890123 end") == 0);
}

typedef struct {
    f32 x, y, z;
    u32 id;
} Point;

static Point move(Point p, f32 by) {
    p.x += by;
    p.id++;
    return p;
}

static f32 total(Point p) { return p.x + p.y + p.z + p.id; }

void test_structures_by_value(void) {
    Point (*volatile call)(Point, f32) = move;
    Point p = { 1.0f, 2.0f, 3.0f, 4 }, q = call(p, 10.0f);
    CHECK(p.x == 1.0f && p.id == 4);
    CHECK(q.x == 11.0f && q.y == 2.0f && q.id == 5);
    CHECK(total(move(q, 0.5f)) == 11.5f + 2.0f + 3.0f + 6.0f);
}

static u32 calls;
static void count_call(void) { calls++; }
static int add3(int a, int b, int c) { return a + b * 10 + c * 100; }
static f32 scale(int a, f32 factor, int b, f32 other) { return a * factor + b * other; }
static f64 precise(f64 a, f32 b) { return a + b; }
static s64 wide(s64 a, int b) { return a + b; }
static int many(int a, int b, int c, int d, int e, int f, int g, int h) {
    return a + b + c + d + e + f + g * 100 + h * 1000;
}

// The console did not care whether the types on both sides of a call agree.
void test_indirect_calls(void) {
    void* volatile p;
    p = count_call;
    calls = 0;
    ((void (*)(int, void*))p)(1, &p);
    ((int (*)(f32))p)(1.0f);
    CHECK(calls == 2);
    p = add3;
    CHECK(((int (*)(int, int, int))p)(1, 2, 3) == 321);
    CHECK(((u8(*)(int, int, int))p)(1, 2, 3) == 65);
    ((void (*)(int, int, int, int))p)(1, 2, 3, 4);
    p = scale;
    CHECK(((f32(*)(int, f32, int, f32))p)(2, 0.5f, 3, 2.0f) == 7.0f);
    // Integers and floats have separate registers, so their order does not matter.
    CHECK(((f32(*)(int, int, f32, f32))p)(2, 3, 0.5f, 2.0f) == 7.0f);
    p = precise;
    CHECK(((f64(*)(f64, f32))p)(1.25, 2.5f) == 3.75);
    p = wide;
    CHECK(((s64(*)(s64, int))p)(0x100000000ll, 5) == 0x100000005ll);
    p = many;
    CHECK(((int (*)(int, int, int, int, int, int, int, int))p)(1, 1, 1, 1, 1, 1, 2, 3) == 3206);
}

static int (*const handlers[])(int) = { twice, negative };

void test_function_tables(void) {
    int (*call)(int) = handlers[hide(1)];
    CHECK(call == negative && call != twice && call(3) == -3);
    CHECK((u32)call != 0 && handlers[hide(0)](4) == 8);
}

// ---- Events ----

static u32 order;
static void event_a(u32 a, u32 b) { order = order * 10 + a; }
static void event_b(u32 a, u32 b) {
    order = order * 10 + b;
    if (a) {
        port_post(event_a, a, 0);
    }
}

void test_events(void) {
    order = 0;
    port_post(event_a, 1, 0);
    port_post(event_b, 7, 2);
    port_post(event_a, 3, 0);
    CHECK(order == 0);
    port_deliver();
    CHECK(order == 1237);
}
