// Runs the original compiler's code inside the port, to compare the two (port/tests/compare.mjs).
//
// This is an interpreter for the console's processor, as far as the game's code uses it. It works on
// the same guest memory as the port, so either side can run any function of the game and leave the
// result to the other. port/tools/original.py links the code, and the compiler pass gives every
// function of the game a switch between the two versions. Only the comparison build contains this.
#include "host.h"

#define CODE 0x10000000u // where the code starts, outside guest memory
#define CODE_WORDS 0x100000
#define RETURN 0x1FFFFFFCu // the return address of a call from the port
#define NATIVE 1           // operation code: call the port's version of a function
#define FUNCTIONS 0x2000
#define ENTRIES 0x8000 // in the WebAssembly table
#define STACK_SIZE 0x80000
#define LOWEST 0x30000u // Below it is the part of the port's stack that is never in use.
#define CACHE 0xE0000000u // the locked cache
#define CACHE_SIZE 0x4000
#define PIPE 0xCC008000u

// What a function returns, and whether it takes a list of further arguments. The compiler pass
// uses the same numbers.
enum { RETURNS_WORD, RETURNS_FLOAT, RETURNS_LONG, KIND_MASK = 3, VARIADIC = 4, REPLACES = 8, STOPS = 16 };

typedef struct Cpu {
    u32 r[32];
    f64 f[32]; // the first half of a paired single
    f64 p[32]; // the second half
    u32 lr, ctr, cr, carry;
} Cpu;

typedef s32 (*Entry)(s32, s32, s32, s32, s32, s32, s32, s32, f64, f64, f64, f64, f64, f64, f64, f64);

IMPORT("original_fault") void fault(u32 reason, u32 pc, u32 value, u32 stack) __attribute__((noreturn));
enum { BAD_ADDRESS, BAD_INSTRUCTION, BAD_TARGET, OUT_OF_TIME, TOO_DEEP, MISSING, STOPPED };

extern u8 *gx_command_next; // see commands.c

// Behind guest memory: the comparison build has more memory than the game.
static u32 *const words = (u32 *)GUEST_MEMORY_SIZE;
static u8 *const reached = (u8 *)GUEST_MEMORY_SIZE + CODE_WORDS * 4;

static struct {
    u32 code[FUNCTIONS];   // address of the original
    u32 first[FUNCTIONS];  // its first instruction
    u32 entry[FUNCTIONS];  // number of the port's version in the table
    u8 on[FUNCTIONS];      // use the original
    u32 original[ENTRIES]; // by number in the table: address of the original if it is in use
    u8 kind[ENTRIES];
    u8 result[ENTRIES]; // the type of its result
    u32 kinds[FUNCTIONS];
    u32 params[FUNCTIONS][2]; // their types
} functions;

static struct {
    u32 fused;    // multiply and add in one step like the console, or in two like the port
    u32 estimate; // the console's inexact square roots and reciprocals
    u32 log;      // keep a list of the addresses that the game reads
    u32 limit;    // stop before this instruction of a call from the port, 0 for never
    u32 keep;     // new frames contain what earlier ones left, like on the console
    u32 garbage;  // not 0: see below
    u32 helpers, helpers_end; // code that saves and restores registers for other functions
    u32 small_data;
    guest wide_result;
} settings;

static u8 stack_bytes[STACK_SIZE] __attribute__((aligned(16)));
static u8 cache_bytes[CACHE_SIZE] __attribute__((aligned(16)));
static guest stack; // the lowest frame in use
static u32 quantizers[8] = { 0, 0, 0x00040004, 0x00050005, 0x00060006, 0x00070007 };
static u32 further[16]; // arguments that do not fit the registers
static u32 further_count, depth, executed;

// The guest address of a byte in this file. The stack grows upwards here.
static guest guest_address(const u8 *byte) { return ((u32)(uintptr_t)byte - GUEST_REACH) ^ GUEST_MASK; }
static guest stack_start(void) { return guest_address(stack_bytes + STACK_SIZE - 1); }
static guest stack_top(void) { return guest_address(stack_bytes) - 63; }

// ---- Garbage ----

// Tests can look for functions that read what nobody has set. These find random numbers in new
// frames, in registers that are not among their arguments, and after calls in those that a call may
// change. None of the numbers is a valid pointer.
enum { INTEGERS = 0xF, FLOATS = 4, RESULT = 8, KNOWN = 0x1000, SPOIL = 0x2000 };
static u16 facts[CODE_WORDS]; // for a function's first instruction: how many registers it gets, and its result

// The functions that are running, and the registers that belong to their callers.
static struct {
    u32 back, facts, r[18];
    f64 f[18], p[18];
} active[128];
static u32 active_count;

static u32 random_state, occasions;
// Each occasion has its own numbers, whether or not the ones before were for a chosen function.
static BOOL32 next_occasion(void) {
    random_state = (settings.garbage + ++occasions) * 0x9E3779B1u;
    random_state = (random_state ^ random_state >> 15) * 0x85EBCA6Bu | 1;
    return active_count && active[active_count - 1].facts & SPOIL;
}
static u32 garbage(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state < GUEST_SPACE + 0x10000 ? random_state ^ 0x55000000 : random_state;
}

static void spoil(Cpu *cpu, u32 integers, u32 floats) {
    for (u32 i = 0; i < 32; i++) {
        if (integers >> i & 1) {
            cpu->r[i] = garbage();
        }
        if (floats >> i & 1) {
            cpu->f[i] = cpu->p[i] = (f32)(s32)garbage() / 65536;
        }
    }
    cpu->cr = (cpu->cr & 0x00FFF0F0) | (garbage() & 0xFF000F0F); // without a flag for arguments
}

static u32 bits(u32 from, u32 to) { return to > from ? (1u << to) - (1u << from) : 0; }

// A function starts that will return to `back`.
static void enter(Cpu *cpu, u32 code, u32 back) {
    if (!settings.garbage || code - settings.helpers < settings.helpers_end - settings.helpers) {
        return;
    }
    if (active_count == 128) {
        fault(TOO_DEEP, code, active_count, cpu->r[1]);
    }
    u32 known = facts[(code - CODE) / 4];
    active[active_count].back = back;
    active[active_count].facts = known;
    __builtin_memcpy(active[active_count].r, cpu->r + 14, sizeof active->r);
    __builtin_memcpy(active[active_count].f, cpu->f + 14, sizeof active->f);
    __builtin_memcpy(active[active_count++].p, cpu->p + 14, sizeof active->p);
    if (next_occasion()) {
        u32 integers = known & KNOWN ? known & INTEGERS : 8, floats = known & KNOWN ? known >> FLOATS & 15 : 8;
        spoil(cpu, 0xFFFFD801 | bits(3 + integers, 11), 0xFFFFFE01 | bits(1 + floats, 9));
    }
}

// Back in a function after a call with this type of result, see TYPES in calls.mjs. It keeps every
// register that a result of this type can be in.
static void spoil_after(Cpu *cpu, u32 type) {
    if (settings.garbage && next_occasion()) {
        BOOL32 is_float = type == 7 || type == 8, is_long = type == 9;
        spoil(cpu, 0x1FE1 | (type == 0 || is_float ? 0x18 : is_long ? 0 : 0x10), 0x3FFD | (is_float || is_long ? 0 : 2));
        cpu->ctr = garbage();
    }
}

// A function returns.
static void leave(Cpu *cpu, u32 back) {
    if (active_count && active[active_count - 1].back == back) {
        __builtin_memcpy(cpu->r + 14, active[--active_count].r, sizeof active->r);
        __builtin_memcpy(cpu->f + 14, active[active_count].f, sizeof active->f);
        __builtin_memcpy(cpu->p + 14, active[active_count].p, sizeof active->p);
        spoil_after(cpu, active[active_count].facts & KNOWN ? active[active_count].facts >> RESULT & 15 : 9);
    }
}

// ---- The stack ----

// A frame starts empty unless `keep` is set. Some functions read variables that they have not set.
static void make_frame(guest start, u32 pc, guest end) {
    if (start < stack_start() + 0x100) {
        fault(TOO_DEEP, pc, start, end);
    }
    if (!settings.keep) {
        __builtin_memset(&HOST(u8, end - 1), 0, end - start);
    }
    if (settings.garbage && next_occasion()) {
        for (guest at = start; at < end; at += 4) {
            store_u32(at, garbage());
        }
    }
}

guest port_original_cache(void) { return guest_address(cache_bytes + CACHE_SIZE - 1); }

// ---- Memory ----

static inline guest where(u32 address, u32 pc, const Cpu *cpu) {
    if (address - LOWEST < GUEST_SPACE - LOWEST) {
        // Only from the current frame to the first one. Anything else on the stack is a wrong index.
        if (address - stack_start() < STACK_SIZE && address - cpu->r[1] >= stack_top() - cpu->r[1]) {
            fault(BAD_ADDRESS, pc, address, cpu->r[1]);
        }
        return address;
    }
    // Two clocks at fixed addresses, and constants. See original.mjs and original.py.
    if (address - 0xF8 < 8 || address - 0x1000 < 0x1000) {
        return address;
    }
    if (address - CACHE < CACHE_SIZE) {
        return port_original_cache() + (address - CACHE);
    }
    fault(BAD_ADDRESS, pc, address, cpu->r[1]);
}

#define AT(address) where((address), pc, cpu)

// The console would not find anything at a pointer like -1 plus an offset.
static inline u32 base(u32 pointer, u32 pc, const Cpu *cpu) {
    if (pointer >= GUEST_SPACE + 0x10000 && pointer - 0xCC000000 > 0x10000 && pointer - CACHE + 0x100 >= CACHE_SIZE + 0x200) {
        fault(BAD_ADDRESS, pc, pointer, cpu->r[1]);
    }
    return pointer;
}

// Addresses that the game has read, for tests that vary what it finds there. `how` says as what:
// u8, u16, s16, 32 bits, float or double, from 1 on. `word` is the word around it.
static struct { u32 at, how, word; } loads[4096];
static u32 load_count;
// The function pointers that it has called, so that the tests leave those alone.
static u32 called[64], called_count;

static inline guest from(u32 address, u32 how, u32 pc, const Cpu *cpu) {
    guest at = where(address, pc, cpu);
    if (settings.log && load_count < 4096) {
        loads[load_count].at = at;
        loads[load_count].how = how;
        loads[load_count++].word = load_u32(at & ~3u);
    }
    return at;
}
#define FROM(address, how) from((address), how, pc, cpu)

// The blocks of 64 KB that the game has written to, for tests that undo it.
static u8 written[GUEST_SPACE >> 16];

static inline guest into(u32 address, u32 pc, const Cpu *cpu) {
    guest at = where(address, pc, cpu);
    written[at >> 16] = 1;
    return at;
}
#define INTO(address) into((address), pc, cpu)

static inline BOOL32 is_pipe(u32 address) { return (address & 0xFFFFFFE0) == PIPE; }

#define STORE(name, type)                                                \
    static inline void name(u32 address, type value, u32 pc, Cpu *cpu) { \
        if (is_pipe(address)) {                                          \
            gx_command_next -= sizeof(type);                             \
            __builtin_memcpy(gx_command_next, &value, sizeof(type));     \
        } else {                                                         \
            HOST(type, INTO(address)) = value;                           \
        }                                                                \
    }
STORE(put_u8, u8)
STORE(put_u16, u16)
STORE(put_u32, u32)
STORE(put_f32, f32)
STORE(put_f64, f64)

// ---- Arithmetic ----

static inline u32 rotate_mask(u32 first, u32 last) {
    u32 low = 0xFFFFFFFFu >> first, high = 0xFFFFFFFFu << (31 - last);
    return first <= last ? low & high : low | high;
}

static inline void set_field(Cpu *cpu, u32 field, u32 value) {
    u32 shift = 28 - field * 4;
    cpu->cr = (cpu->cr & ~(0xFu << shift)) | value << shift;
}

static inline void compare_signed(Cpu *cpu, u32 field, s32 a, s32 b) {
    set_field(cpu, field, a < b ? 8 : a > b ? 4 : 2);
}

static inline void compare_unsigned(Cpu *cpu, u32 field, u32 a, u32 b) {
    set_field(cpu, field, a < b ? 8 : a > b ? 4 : 2);
}

static inline void compare_float(Cpu *cpu, u32 field, f64 a, f64 b) {
    set_field(cpu, field, a < b ? 8 : a > b ? 4 : a == b ? 2 : 1);
}

static inline u32 add_carry(Cpu *cpu, u32 a, u32 b, u32 carry) {
    u64 sum = (u64)a + b + carry;
    cpu->carry = (u32)(sum >> 32);
    return (u32)sum;
}

static inline u64 bits_of(f64 value) {
    u64 bits;
    __builtin_memcpy(&bits, &value, 8);
    return bits;
}

static inline f64 from_bits(u64 bits) {
    f64 value;
    __builtin_memcpy(&value, &bits, 8);
    return value;
}

static u32 to_word(f64 x, BOOL32 nearest) {
    if (x != x) {
        return 0x80000000;
    }
    x = nearest ? __builtin_rint(x) : x;
    return x >= 2147483647.0 ? 0x7FFFFFFF : x <= -2147483648.0 ? 0x80000000 : (u32)(s32)x;
}

// The estimates of the console's processor, found out by the authors of Dolphin.
static const struct { u32 base, step; } root_table[32] = {
    { 0x3FFA000, 0x7A4 }, { 0x3C29000, 0x700 }, { 0x38AA000, 0x670 }, { 0x3572000, 0x5F2 }, { 0x3279000, 0x584 },
    { 0x2FB7000, 0x524 }, { 0x2D26000, 0x4CC }, { 0x2AC0000, 0x47E }, { 0x2881000, 0x43A }, { 0x2665000, 0x3FA },
    { 0x2468000, 0x3C2 }, { 0x2287000, 0x38E }, { 0x20C1000, 0x35E }, { 0x1F12000, 0x332 }, { 0x1D79000, 0x30A },
    { 0x1BF4000, 0x2E6 }, { 0x1A7E800, 0x568 }, { 0x17CB800, 0x4F3 }, { 0x1552800, 0x48D }, { 0x130C000, 0x435 },
    { 0x10F2000, 0x3E7 }, { 0x0EFF000, 0x3A2 }, { 0x0D2E000, 0x365 }, { 0x0B7C000, 0x32E }, { 0x09E5000, 0x2FC },
    { 0x0867000, 0x2D0 }, { 0x06FF000, 0x2A8 }, { 0x05AB800, 0x283 }, { 0x046A000, 0x261 }, { 0x0339800, 0x243 },
    { 0x0218800, 0x226 }, { 0x0105800, 0x20B },
}, reciprocal_table[32] = {
    { 0x7FF800, 0x3E1 }, { 0x783800, 0x3A7 }, { 0x70EA00, 0x371 }, { 0x6A0800, 0x340 }, { 0x638800, 0x313 },
    { 0x5D6200, 0x2EA }, { 0x579000, 0x2C4 }, { 0x520800, 0x2A0 }, { 0x4CC800, 0x27F }, { 0x47CA00, 0x261 },
    { 0x430800, 0x245 }, { 0x3E8000, 0x22A }, { 0x3A2C00, 0x212 }, { 0x360800, 0x1FB }, { 0x321400, 0x1E5 },
    { 0x2E4A00, 0x1D1 }, { 0x2AA800, 0x1BE }, { 0x272C00, 0x1AC }, { 0x23D600, 0x19B }, { 0x209E00, 0x18B },
    { 0x1D8800, 0x17C }, { 0x1A9000, 0x16E }, { 0x17AE00, 0x15B }, { 0x14F800, 0x15B }, { 0x124400, 0x143 },
    { 0x0FBE00, 0x143 }, { 0x0D3800, 0x12D }, { 0x0ADE00, 0x12D }, { 0x088400, 0x11A }, { 0x065000, 0x11A },
    { 0x041C00, 0x108 }, { 0x020C00, 0x106 },
};

#define FRACTION ((1ull << 52) - 1)

EXPORT("original_root") f64 root_estimate(f64 x) {
    if (!settings.estimate || !(x > 0) || x == __builtin_inf()) {
        return 1.0 / __builtin_sqrt(x);
    }
    s64 fraction = (s64)(bits_of(x) & FRACTION), exponent = (s64)(bits_of(x) & 0x7FF0000000000000);
    if (exponent == 0) {
        for (; !(fraction & (1ll << 52)); fraction <<= 1) {
            exponent -= 1ll << 52;
        }
        fraction &= (s64)FRACTION;
        exponent += 1ll << 52;
    }
    u32 at = (u32)(fraction >> 37), odd = exponent & (1ll << 52) ? 0 : 16;
    exponent = ((0x3FFll << 52) - (exponent - (0x3FEll << 52)) / 2) & 0x7FF0000000000000;
    return from_bits((u64)exponent | (u64)(root_table[at / 2048 + odd].base - root_table[at / 2048 + odd].step * (at % 2048)) << 26);
}

EXPORT("original_reciprocal") f64 reciprocal_estimate(f64 x) {
    u64 bits = bits_of(x), exponent = bits >> 52 & 0x7FF;
    if (!settings.estimate || exponent < 895 || exponent >= 1149) {
        return (f32)(1.0 / x);
    }
    u32 at = (u32)((bits & FRACTION) >> 37);
    u64 fraction = reciprocal_table[at / 1024].base - (reciprocal_table[at / 1024].step * (at % 1024) + 1) / 2;
    return from_bits((bits & 1ull << 63) | (0x7FD - exponent) << 52 | fraction << 29);
}

// a * c + b, or a * c - b, or b - a * c. The console rounded once.
enum { ADD, SUBTRACT, SUBTRACT_FROM };

static inline f64 combine(f64 product, f64 b, u32 how) {
    return how == ADD ? product + b : how == SUBTRACT ? product - b : b - product;
}

static inline f64 multiply_add(f64 a, f64 c, f64 b, u32 how) {
    if (settings.fused) { // a product of singles is exact here
        return (f32)combine(a * c, b, how);
    }
    return (f32)combine((f32)(a * c), b, how);
}

// ---- Paired singles in memory ----

static f64 load_quantized(guest at, u32 quantizer, u32 n) {
    u32 type = quantizer >> 16 & 7;
    s32 scale = (s32)(quantizer >> 24 << 26) >> 26;
    f64 value;
    switch (type) {
    case 4: value = load_u8(at + n); break;
    case 5: value = load_u16(at + n * 2); break;
    case 6: value = (s8)load_u8(at + n); break;
    case 7: value = load_s16(at + n * 2); break;
    default: return load_f32(at + n * 4);
    }
    return (f32)(value * from_bits((u64)(1023 - scale) << 52));
}

static void store_quantized(guest at, u32 quantizer, u32 n, f64 value) {
    static const f64 low[] = { 0, 0, -128, -32768 }, high[] = { 255, 65535, 127, 32767 };
    u32 type = quantizer & 7;
    s32 scale = (s32)(quantizer >> 8 << 26) >> 26;
    if (type < 4) {
        store_f32(at + n * 4, (f32)value);
        return;
    }
    value = (f32)(value * from_bits((u64)(1023 + scale) << 52));
    value = value < low[type - 4] ? low[type - 4] : value > high[type - 4] ? high[type - 4] : value;
    s32 whole = (s32)value;
    type & 1 ? store_u16(at + n * 2, (u16)whole) : store_u8(at + n, (u8)whole);
}

// ---- Calls ----

static void call_port(Cpu *cpu, u32 entry) {
    u32 kind = functions.kind[entry];
    if (kind & STOPS) {
        fault(STOPPED, cpu->lr - 4, cpu->r[4], cpu->r[1]);
    }
    if (kind & VARIADIC) { // messages for the developers
        cpu->r[3] = 0;
        return;
    }
    guest saved = stack;
    stack = cpu->r[1];
    u32 *r = cpu->r;
    f64 *f = cpu->f;
    u32 result = (u32)((Entry)(uintptr_t)entry)((s32)r[3], (s32)r[4], (s32)r[5], (s32)r[6], (s32)r[7], (s32)r[8],
                                                (s32)r[9], (s32)r[10], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8]);
    stack = saved;
    switch (kind & KIND_MASK) {
    case RETURNS_WORD:
        r[3] = result;
        break;
    case RETURNS_FLOAT:
        f[1] = cpu->p[1] = HOST(f64, settings.wide_result);
        break;
    case RETURNS_LONG:
        r[3] = load_u32(settings.wide_result);
        r[4] = load_u32(settings.wide_result + 4);
        break;
    }
}

// Continues at `target`. Returns the address of the next instruction.
static u32 go(Cpu *cpu, u32 target, u32 pc) {
    if (target - CODE < CODE_WORDS * 4) {
        reached[(target - CODE) / 4] = 1;
        return target;
    }
    if (target == RETURN) {
        return target;
    }
    if (target - 1 >= ENTRIES - 1) {
        fault(BAD_TARGET, pc, target, cpu->r[1]);
    }
    if (functions.original[target]) {
        reached[(functions.original[target] - CODE) / 4] = 1;
        return functions.original[target];
    }
    call_port(cpu, target);
    spoil_after(cpu, functions.result[target]);
    return cpu->lr;
}

#define D (w >> 21 & 31)
#define A (w >> 16 & 31)
#define B (w >> 11 & 31)
#define C (w >> 6 & 31)
#define SIGNED ((u32)(s32)(s16)w)
#define UNSIGNED (w & 0xFFFF)
#define BASE (A ? r[A] : 0)
#define NEAR (BASE + SIGNED)
#define FIELD (A ? base(r[A], pc, cpu) + SIGNED : SIGNED) // the address in an instruction with a displacement
#define INDEXED (BASE + r[B])
#define SINGLE(value) (f[D] = p[D] = (f64)(f32)(value))
#define PAIR(first, second)             \
    do {                                \
        f64 one = (first), two = (second); \
        f[D] = (f64)(f32)one;           \
        p[D] = (f64)(f32)two;           \
    } while (0)

static void execute(Cpu *cpu, u32 pc) {
    u32 *const r = cpu->r;
    f64 *const f = cpu->f, *const p = cpu->p;
    u32 result = 0;

    pc = go(cpu, pc, pc);
    while (pc != RETURN) {
        u32 w = words[(pc - CODE) / 4], at;
        if (++executed == settings.limit) {
            fault(OUT_OF_TIME, pc, (u32)(uintptr_t)cpu, r[1]);
        }
        pc += 4;
        switch (w >> 26) {
        case NATIVE:
            at = functions.entry[w & 0xFFFFFF];
            if (at == 0) {
                fault(MISSING, pc - 4, w & 0xFFFFFF, r[1]);
            }
            call_port(cpu, at);
            pc = cpu->lr;
            leave(cpu, pc);
            break;
        case 4:
            switch (w >> 1 & 31) {
            case 0: { // compare
                u32 how = w >> 6 & 3;
                compare_float(cpu, D >> 2, how & 2 ? p[A] : f[A], how & 2 ? p[B] : f[B]);
                break;
            }
            case 6: { // psq_lx
                u32 q = quantizers[w >> 7 & 7];
                at = AT(INDEXED);
                f[D] = load_quantized(at, q, 0);
                p[D] = w >> 10 & 1 ? 1.0 : load_quantized(at, q, 1);
                break;
            }
            case 7: { // psq_stx
                u32 q = quantizers[w >> 7 & 7];
                at = INTO(INDEXED);
                store_quantized(at, q, 0, f[D]);
                if (!(w >> 10 & 1)) {
                    store_quantized(at, q, 1, p[D]);
                }
                break;
            }
            case 8: {
                f64 one = f[B], two = p[B];
                switch (w >> 6 & 31) {
                case 1: one = -one, two = -two; break;
                case 2: break;
                case 4: one = -__builtin_fabs(one), two = -__builtin_fabs(two); break;
                case 8: one = __builtin_fabs(one), two = __builtin_fabs(two); break;
                default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
                }
                f[D] = one, p[D] = two;
                break;
            }
            case 10: PAIR(f[A] + p[B], p[C]); break;
            case 11: PAIR(f[C], f[A] + p[B]); break;
            case 12: PAIR(f[A] * f[C], p[A] * f[C]); break;
            case 13: PAIR(f[A] * p[C], p[A] * p[C]); break;
            case 14: PAIR(multiply_add(f[A], f[C], f[B], ADD), multiply_add(p[A], f[C], p[B], ADD)); break;
            case 15: PAIR(multiply_add(f[A], p[C], f[B], ADD), multiply_add(p[A], p[C], p[B], ADD)); break;
            case 16: {
                u32 how = w >> 6 & 3;
                f64 one = how & 2 ? p[A] : f[A], two = how & 1 ? p[B] : f[B];
                f[D] = one, p[D] = two;
                break;
            }
            case 18: PAIR(f[A] / f[B], p[A] / p[B]); break;
            case 20: PAIR(f[A] - f[B], p[A] - p[B]); break;
            case 21: PAIR(f[A] + f[B], p[A] + p[B]); break;
            case 23: PAIR(f[A] >= 0 ? f[C] : f[B], p[A] >= 0 ? p[C] : p[B]); break;
            case 24: PAIR(reciprocal_estimate(f[B]), reciprocal_estimate(p[B])); break;
            case 25: PAIR(f[A] * f[C], p[A] * p[C]); break;
            case 26: PAIR(root_estimate(f[B]), root_estimate(p[B])); break;
            case 28: PAIR(multiply_add(f[A], f[C], f[B], SUBTRACT), multiply_add(p[A], p[C], p[B], SUBTRACT)); break;
            case 29: PAIR(multiply_add(f[A], f[C], f[B], ADD), multiply_add(p[A], p[C], p[B], ADD)); break;
            case 30: PAIR(multiply_add(f[A], f[C], f[B], SUBTRACT_FROM), multiply_add(p[A], p[C], p[B], SUBTRACT_FROM)); break;
            case 31: PAIR(-multiply_add(f[A], f[C], f[B], ADD), -multiply_add(p[A], p[C], p[B], ADD)); break;
            default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
            }
            break;
        case 7: r[D] = r[A] * SIGNED; break;
        case 8: r[D] = add_carry(cpu, ~r[A], SIGNED, 1); break;
        case 10: compare_unsigned(cpu, D >> 2, r[A], UNSIGNED); break;
        case 11: compare_signed(cpu, D >> 2, (s32)r[A], (s32)SIGNED); break;
        case 12: r[D] = add_carry(cpu, r[A], SIGNED, 0); break;
        case 13: r[D] = result = add_carry(cpu, r[A], SIGNED, 0); compare_signed(cpu, 0, (s32)result, 0); break;
        case 14: r[D] = NEAR; break;
        case 15: r[D] = BASE + (w << 16); break;
        case 16:   // bc
        case 19: { // bclr, bcctr and calculations with conditions
            u32 how = D, kind = w >> 1 & 0x3FF, target;
            if (w >> 26 == 19) {
                if (kind == 0) {
                    set_field(cpu, D >> 2, cpu->cr >> (28 - (A >> 2) * 4) & 0xF);
                    break;
                }
                if (kind == 150) { // isync
                    break;
                }
                if (kind != 16 && kind != 528) {
                    u32 a = cpu->cr >> (31 - A) & 1, b = cpu->cr >> (31 - B) & 1, bit;
                    switch (kind) {
                    case 33: bit = !(a | b); break;
                    case 129: bit = a & !b; break;
                    case 193: bit = a ^ b; break;
                    case 225: bit = !(a & b); break;
                    case 257: bit = a & b; break;
                    case 289: bit = !(a ^ b); break;
                    case 417: bit = a | !b; break;
                    case 449: bit = a | b; break;
                    default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
                    }
                    cpu->cr = (cpu->cr & ~(1u << (31 - D))) | bit << (31 - D);
                    break;
                }
                target = kind == 16 ? cpu->lr : cpu->ctr;
            } else {
                target = (w & 2 ? 0 : pc - 4) + (u32)(s32)(s16)(w & 0xFFFC);
            }
            if (!(how & 4)) {
                cpu->ctr--;
            }
            BOOL32 counted = (how & 4) || (cpu->ctr != 0) != (how >> 1 & 1);
            BOOL32 holds = (how & 16) || (cpu->cr >> (31 - A) & 1) == (how >> 3 & 1);
            if (counted && holds) {
                if (w & 1) {
                    cpu->lr = pc;
                    called[called_count++ % 64] = target;
                } else if (w >> 26 == 19 && kind == 16) {
                    leave(cpu, target);
                }
                pc = go(cpu, target, pc - 4);
                if (w & 1 && pc != cpu->lr) {
                    enter(cpu, pc, cpu->lr);
                }
            } else {
                reached[(pc - CODE) / 4] = 1;
            }
            break;
        }
        case 18:
            if (w & 1) {
                cpu->lr = pc;
            }
            pc = go(cpu, (w & 2 ? 0 : pc - 4) + (u32)((s32)(w << 6) >> 6 & ~3), pc - 4);
            if (w & 1 && pc != cpu->lr) {
                enter(cpu, pc, cpu->lr);
            }
            break;
        case 20: { // rlwimi
            u32 mask = rotate_mask(C, w >> 1 & 31);
            r[A] = result = (r[A] & ~mask) | (__builtin_rotateleft32(r[D], B) & mask);
            goto record;
        }
        case 21: r[A] = result = __builtin_rotateleft32(r[D], B) & rotate_mask(C, w >> 1 & 31); goto record;
        case 23: r[A] = result = __builtin_rotateleft32(r[D], r[B] & 31) & rotate_mask(C, w >> 1 & 31); goto record;
        case 24: r[A] = r[D] | UNSIGNED; break;
        case 25: r[A] = r[D] | w << 16; break;
        case 26: r[A] = r[D] ^ UNSIGNED; break;
        case 27: r[A] = r[D] ^ w << 16; break;
        case 28: r[A] = result = r[D] & UNSIGNED; compare_signed(cpu, 0, (s32)result, 0); break;
        case 29: r[A] = result = r[D] & w << 16; compare_signed(cpu, 0, (s32)result, 0); break;
        case 31:
            switch (w >> 1 & 0x3FF) {
            case 0: compare_signed(cpu, D >> 2, (s32)r[A], (s32)r[B]); continue;
            case 32: compare_unsigned(cpu, D >> 2, r[A], r[B]); continue;
            case 8: r[D] = result = add_carry(cpu, ~r[A], r[B], 1); break;
            case 10: r[D] = result = add_carry(cpu, r[A], r[B], 0); break;
            case 11: r[D] = result = (u32)((u64)r[A] * r[B] >> 32); break;
            case 75: r[D] = result = (u32)((s64)(s32)r[A] * (s32)r[B] >> 32); break;
            case 40: r[D] = result = r[B] - r[A]; break;
            case 104: r[D] = result = 0 - r[A]; break;
            case 136: r[D] = result = add_carry(cpu, ~r[A], r[B], cpu->carry); break;
            case 138: r[D] = result = add_carry(cpu, r[A], r[B], cpu->carry); break;
            case 200: r[D] = result = add_carry(cpu, ~r[A], 0, cpu->carry); break;
            case 202: r[D] = result = add_carry(cpu, r[A], 0, cpu->carry); break;
            case 232: r[D] = result = add_carry(cpu, ~r[A], ~0u, cpu->carry); break;
            case 234: r[D] = result = add_carry(cpu, r[A], ~0u, cpu->carry); break;
            case 235: r[D] = result = r[A] * r[B]; break;
            case 266: r[D] = result = r[A] + r[B]; break;
            case 459: r[D] = result = r[B] ? r[A] / r[B] : 0; break;
            case 491: {
                BOOL32 fine = r[B] != 0 && !(r[A] == 0x80000000 && r[B] == ~0u);
                r[D] = result = fine ? (u32)((s32)r[A] / (s32)r[B]) : (u32)((s32)r[A] >> 31);
                break;
            }
            case 24: r[A] = result = r[B] & 32 ? 0 : r[D] << (r[B] & 31); break;
            case 536: r[A] = result = r[B] & 32 ? 0 : r[D] >> (r[B] & 31); break;
            case 792:
            case 824: {
                u32 amount = (w >> 1 & 0x3FF) == 824 ? B : r[B] & 63, value = r[D];
                u32 lost = amount > 31 ? value : value & ((1u << amount) - 1);
                r[A] = result = (u32)((s32)value >> (amount > 31 ? 31 : amount));
                cpu->carry = (s32)value < 0 && lost != 0;
                break;
            }
            case 26: r[A] = result = r[D] ? (u32)__builtin_clz(r[D]) : 32; break;
            case 28: r[A] = result = r[D] & r[B]; break;
            case 60: r[A] = result = r[D] & ~r[B]; break;
            case 124: r[A] = result = ~(r[D] | r[B]); break;
            case 284: r[A] = result = ~(r[D] ^ r[B]); break;
            case 316: r[A] = result = r[D] ^ r[B]; break;
            case 412: r[A] = result = r[D] | ~r[B]; break;
            case 444: r[A] = result = r[D] | r[B]; break;
            case 476: r[A] = result = ~(r[D] & r[B]); break;
            case 922: r[A] = result = (u32)(s32)(s16)r[D]; break;
            case 954: r[A] = result = (u32)(s32)(s8)r[D]; break;
            case 19: r[D] = cpu->cr; continue;
            case 144:
                for (u32 field = 0; field < 8; field++) {
                    if (w >> (19 - field) & 1) {
                        set_field(cpu, field, r[D] >> (28 - field * 4) & 0xF);
                    }
                }
                continue;
            case 512: set_field(cpu, D >> 2, cpu->carry << 1); cpu->carry = 0; continue;
            case 23: r[D] = load_u32(FROM(INDEXED, 4)); continue;
            case 55: at = r[A] + r[B]; r[D] = load_u32(FROM(at, 4)); r[A] = at; continue;
            case 87: r[D] = load_u8(FROM(INDEXED, 1)); continue;
            case 119: at = r[A] + r[B]; r[D] = load_u8(FROM(at, 1)); r[A] = at; continue;
            case 279: r[D] = load_u16(FROM(INDEXED, 2)); continue;
            case 311: at = r[A] + r[B]; r[D] = load_u16(FROM(at, 2)); r[A] = at; continue;
            case 343: r[D] = (u32)(s32)load_s16(FROM(INDEXED, 3)); continue;
            case 375: at = r[A] + r[B]; r[D] = (u32)(s32)load_s16(FROM(at, 3)); r[A] = at; continue;
            case 151: put_u32(INDEXED, r[D], pc - 4, cpu); continue;
            case 183:
                at = r[A] + r[B];
                if (A == 1) {
                    make_frame(at, pc - 4, r[1]);
                    store_u32(at, r[D]);
                } else {
                    put_u32(at, r[D], pc - 4, cpu);
                }
                r[A] = at;
                continue;
            case 215: put_u8(INDEXED, (u8)r[D], pc - 4, cpu); continue;
            case 247: at = r[A] + r[B]; put_u8(at, (u8)r[D], pc - 4, cpu); r[A] = at; continue;
            case 407: put_u16(INDEXED, (u16)r[D], pc - 4, cpu); continue;
            case 439: at = r[A] + r[B]; put_u16(at, (u16)r[D], pc - 4, cpu); r[A] = at; continue;
            case 535: f[D] = p[D] = load_f32(FROM(INDEXED, 5)); continue;
            case 567: at = r[A] + r[B]; f[D] = p[D] = load_f32(FROM(at, 5)); r[A] = at; continue;
            case 599: f[D] = HOST(f64, FROM(INDEXED, 6)); continue;
            case 631: at = r[A] + r[B]; f[D] = HOST(f64, FROM(at, 6)); r[A] = at; continue;
            case 663: put_f32(INDEXED, (f32)f[D], pc - 4, cpu); continue;
            case 695: at = r[A] + r[B]; put_f32(at, (f32)f[D], pc - 4, cpu); r[A] = at; continue;
            case 727: put_f64(INDEXED, f[D], pc - 4, cpu); continue;
            case 759: at = r[A] + r[B]; put_f64(at, f[D], pc - 4, cpu); r[A] = at; continue;
            case 983: put_u32(INDEXED, (u32)bits_of(f[D]), pc - 4, cpu); continue;
            case 1014:
                at = INTO(INDEXED) & ~31u;
                for (u32 i = 0; i < 32; i += 4) {
                    store_u32(at + i, 0);
                }
                continue;
            case 54: // the caches
            case 86:
            case 246:
            case 278:
            case 470:
            case 598:
            case 854:
            case 982:
                continue;
            case 339:
            case 467: {
                u32 number = A | B << 5;
                u32 *special = number == 8 ? &cpu->lr : number == 9 ? &cpu->ctr
                               : number - 912 < 8 ? &quantizers[number - 912] : NULL;
                if (!special) {
                    fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
                }
                if ((w >> 1 & 0x3FF) == 339) {
                    r[D] = *special;
                } else {
                    *special = r[D];
                }
                continue;
            }
            default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
            }
        record:
            if (w & 1) {
                compare_signed(cpu, 0, (s32)result, 0);
            }
            break;
        case 32: r[D] = load_u32(FROM(FIELD, 4)); break;
        case 33: at = FIELD; r[D] = load_u32(FROM(at, 4)); r[A] = at; break;
        case 34: r[D] = load_u8(FROM(FIELD, 1)); break;
        case 35: at = FIELD; r[D] = load_u8(FROM(at, 1)); r[A] = at; break;
        case 36: put_u32(FIELD, r[D], pc - 4, cpu); break;
        case 37:
            at = FIELD;
            if (A == 1) {
                make_frame(at, pc - 4, r[1]);
                store_u32(at, r[D]);
            } else {
                put_u32(at, r[D], pc - 4, cpu);
            }
            r[A] = at;
            break;
        case 38: put_u8(FIELD, (u8)r[D], pc - 4, cpu); break;
        case 39: at = FIELD; put_u8(at, (u8)r[D], pc - 4, cpu); r[A] = at; break;
        case 40: r[D] = load_u16(FROM(FIELD, 2)); break;
        case 41: at = FIELD; r[D] = load_u16(FROM(at, 2)); r[A] = at; break;
        case 42: r[D] = (u32)(s32)load_s16(FROM(FIELD, 3)); break;
        case 43: at = FIELD; r[D] = (u32)(s32)load_s16(FROM(at, 3)); r[A] = at; break;
        case 44: put_u16(FIELD, (u16)r[D], pc - 4, cpu); break;
        case 45: at = FIELD; put_u16(at, (u16)r[D], pc - 4, cpu); r[A] = at; break;
        case 46:
            at = FIELD;
            for (u32 n = D; n < 32; n++, at += 4) {
                r[n] = load_u32(FROM(at, 4));
            }
            break;
        case 47:
            at = FIELD;
            for (u32 n = D; n < 32; n++, at += 4) {
                store_u32(INTO(at), r[n]);
            }
            break;
        case 48: f[D] = p[D] = load_f32(FROM(FIELD, 5)); break;
        case 49: at = FIELD; f[D] = p[D] = load_f32(FROM(at, 5)); r[A] = at; break;
        case 50: f[D] = HOST(f64, FROM(FIELD, 6)); break;
        case 51: at = FIELD; f[D] = HOST(f64, FROM(at, 6)); r[A] = at; break;
        case 52: put_f32(FIELD, (f32)f[D], pc - 4, cpu); break;
        case 53: at = FIELD; put_f32(at, (f32)f[D], pc - 4, cpu); r[A] = at; break;
        case 54: put_f64(FIELD, f[D], pc - 4, cpu); break;
        case 55: at = FIELD; put_f64(at, f[D], pc - 4, cpu); r[A] = at; break;
        case 56: // psq_l
        case 57:
        case 60: // psq_st
        case 61: {
            u32 q = quantizers[w >> 12 & 7], address = BASE + (u32)((s32)(w << 20) >> 20);
            if (w >> 26 < 60) {
                at = FROM(address, q >> 16 & 7 ? 2 : 5);
                f[D] = load_quantized(at, q, 0);
                p[D] = w >> 15 & 1 ? 1.0 : load_quantized(at, q, 1);
            } else {
                at = INTO(address);
                store_quantized(at, q, 0, f[D]);
                if (!(w >> 15 & 1)) {
                    store_quantized(at, q, 1, p[D]);
                }
            }
            if (w >> 26 & 1) {
                r[A] = address;
            }
            break;
        }
        case 59:
            switch (w >> 1 & 31) {
            case 18: SINGLE(f[A] / f[B]); break;
            case 20: SINGLE(f[A] - f[B]); break;
            case 21: SINGLE(f[A] + f[B]); break;
            case 24: SINGLE(reciprocal_estimate(f[B])); break;
            case 25: SINGLE(f[A] * f[C]); break;
            case 28: SINGLE(multiply_add(f[A], f[C], f[B], SUBTRACT)); break;
            case 29: SINGLE(multiply_add(f[A], f[C], f[B], ADD)); break;
            case 30: SINGLE(multiply_add(f[A], f[C], f[B], SUBTRACT_FROM)); break;
            case 31: SINGLE(-multiply_add(f[A], f[C], f[B], ADD)); break;
            default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
            }
            break;
        case 63:
            switch (w >> 1 & 31) {
            case 18: f[D] = f[A] / f[B]; break;
            case 20: f[D] = f[A] - f[B]; break;
            case 21: f[D] = f[A] + f[B]; break;
            case 23: f[D] = f[A] >= 0 ? f[C] : f[B]; break;
            case 25: f[D] = f[A] * f[C]; break;
            case 26: f[D] = root_estimate(f[B]); break;
            // One rounding would need more than 64 bits. No code of the game depends on it.
            case 28: f[D] = f[A] * f[C] - f[B]; break;
            case 29: f[D] = f[A] * f[C] + f[B]; break;
            case 30: f[D] = f[B] - f[A] * f[C]; break;
            case 31: f[D] = -(f[A] * f[C] + f[B]); break;
            default:
                switch (w >> 1 & 0x3FF) {
                case 0:
                case 32: compare_float(cpu, D >> 2, f[A], f[B]); break;
                case 12: SINGLE(f[B]); break;
                case 14: f[D] = from_bits(0xFFF8000000000000ull | to_word(f[B], TRUE)); break;
                case 15: f[D] = from_bits(0xFFF8000000000000ull | to_word(f[B], FALSE)); break;
                case 40: f[D] = -f[B]; break;
                case 72: f[D] = f[B]; break;
                case 136: f[D] = -__builtin_fabs(f[B]); break;
                case 264: f[D] = __builtin_fabs(f[B]); break;
                default: fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
                }
            }
            break;
        default:
            fault(BAD_INSTRUCTION, pc - 4, w, r[1]);
        }
    }
}

// ---- For the compiler pass ----

// Every function of the game and of the port announces itself. `id` is its line in functions.txt.
u32 port_original_register(s32 id, u32 entry, u32 kind, u32 first, u32 second) {
    functions.kind[entry] = (u8)(kind & (KIND_MASK | VARIADIC));
    functions.result[entry] = kind >> 4 & 15;
    if (id >= 0 && (!functions.entry[id] || (kind & REPLACES))) {
        functions.entry[id] = entry;
        functions.kinds[id] = kind;
        functions.params[id][0] = first;
        functions.params[id][1] = second;
    }
    return 0;
}

// The address of the original function if it is in use. Otherwise the port's version runs.
u32 port_original_code(u32 id) { return functions.on[id] ? functions.code[id] : 0; }

// Arguments beyond the registers: `at` counts words.
u32 port_original_put(u32 at, u32 value) {
    further[at] = value;
    further_count = at + 1;
    return 0;
}
u32 port_original_get(u32 at) { return load_u32(stack + 8 + at * 4); }

s32 port_original_run(u32 code, u32 kind, s32 r3, s32 r4, s32 r5, s32 r6, s32 r7, s32 r8, s32 r9, s32 r10,
                      f64 f1, f64 f2, f64 f3, f64 f4, f64 f5, f64 f6, f64 f7, f64 f8) {
    Cpu cpu = { .r = { [3] = (u32)r3, (u32)r4, (u32)r5, (u32)r6, (u32)r7, (u32)r8, (u32)r9, (u32)r10 },
                .f = { [1] = f1, f2, f3, f4, f5, f6, f7, f8 }, .p = { [1] = f1, f2, f3, f4, f5, f6, f7, f8 } };
    guest saved = stack ? stack : stack_top();
    guest frame = (saved - 128) & ~15u;
    if (depth == 0) {
        executed = 0;
    }
    if (++depth > 100) {
        fault(TOO_DEEP, code, depth, frame);
    }
    store_u32(frame, saved);
    for (u32 i = 0; i < further_count; i++) {
        store_u32(frame + 8 + i * 4, further[i]);
    }
    further_count = 0;
    cpu.r[1] = frame;
    cpu.r[2] = cpu.r[13] = settings.small_data;
    cpu.lr = RETURN;
    u32 running = active_count;
    enter(&cpu, code, RETURN);
    execute(&cpu, code);
    active_count = running;
    depth--;
    if ((kind & KIND_MASK) == RETURNS_FLOAT) {
        HOST(f64, settings.wide_result) = cpu.f[1];
    } else if ((kind & KIND_MASK) == RETURNS_LONG) {
        store_u32(settings.wide_result, cpu.r[3]);
        store_u32(settings.wide_result + 4, cpu.r[4]);
    }
    return (s32)cpu.r[3];
}

// ---- For the page ----

EXPORT("original_code") u32 *code_words(void) { return words; }
EXPORT("original_reached") u8 *reached_words(void) { return reached; }
EXPORT("original_entry") u32 entry_of(u32 id) { return functions.entry[id]; }
EXPORT("original_kind") u32 kind_of(u32 id) { return functions.kinds[id]; }
EXPORT("original_params") u32 params_of(u32 id, u32 half) { return functions.params[id][half]; }
EXPORT("original_executed") u32 executed_count(void) { return executed; }
EXPORT("original_loads") void *first_load(void) { return loads; }
EXPORT("original_load_count") u32 number_of_loads(void) { return load_count; }
EXPORT("original_called") const u32 *called_functions(void) { return called; }
EXPORT("original_called_count") u32 number_of_called_functions(void) { return called_count; }
EXPORT("original_written") const u8 *written_blocks(void) { return written; }
EXPORT("original_stack") guest lowest_stack(void) { return stack_start(); }
EXPORT("original_stack_size") u32 stack_size(void) { return STACK_SIZE; }

EXPORT("original_settings") void set(u32 small_data, guest wide_result, u32 fused, u32 estimate, u32 limit, u32 log,
                                       u32 keep, u32 garbage, u32 helpers, u32 helpers_end) {
    settings.small_data = small_data;
    settings.wide_result = wide_result;
    settings.fused = fused;
    settings.estimate = estimate;
    settings.limit = limit;
    settings.log = log;
    settings.keep = keep;
    settings.garbage = garbage;
    occasions = 0;
    settings.helpers = helpers;
    settings.helpers_end = helpers_end;
}

EXPORT("original_place") void place(u32 id, u32 code) {
    functions.code[id] = code;
    functions.first[id] = words[(code - CODE) / 4];
    u32 integers = 0, floats = 0, known = functions.entry[id] && !(functions.kinds[id] & VARIADIC);
    for (u32 i = 0; i < 16; i++) {
        u32 type = functions.params[id][i / 8] >> i % 8 * 4 & 15;
        if (type == 7 || type == 8) {
            floats++;
        } else if (type == 9) {
            integers += 2 + integers % 2;
        } else if (type) {
            integers++;
        }
    }
    integers = integers > 8 ? 8 : integers;
    floats = floats > 8 ? 8 : floats;
    facts[(code - CODE) / 4] = (u16)(integers | floats << FLOATS | (functions.kinds[id] >> 4 & 15) << RESULT | (known ? KNOWN : 0) | SPOIL);
}

// Whether garbage is for this function.
EXPORT("original_spoil") void set_spoil(u32 id, u32 on) {
    u16 *known = &facts[(functions.code[id] - CODE) / 4];
    *known = (u16)((*known & ~SPOIL) | (on ? SPOIL : 0));
}

// Chooses between the original (1) and the port's version.
EXPORT("original_use") void use(u32 id, u32 on) {
    u32 entry = functions.entry[id];
    words[(functions.code[id] - CODE) / 4] = on ? functions.first[id] : (u32)NATIVE << 26 | id;
    functions.on[id] = (u8)on;
    if (entry) {
        functions.original[entry] = on ? functions.code[id] : 0;
    }
}

// Names the function that ends the game with an error message.
EXPORT("original_stops") void set_stops(u32 id) { functions.kind[functions.entry[id]] |= STOPS; }

// Forgets a call that an error has ended.
EXPORT("original_reset") void reset(void) {
    stack = 0;
    depth = further_count = load_count = called_count = active_count = occasions = 0;
}

// Where the next command for the graphics chip will end. The commands run downwards.
EXPORT("original_commands") const u8 *next_command(void) { return gx_command_next; }

// Calls a function directly, for tests: the original if `code` is not 0, otherwise the entry.
// Arguments that do not fit the registers come from port_original_put.
EXPORT("original_put") void put(u32 at, u32 value) { port_original_put(at, value); }
EXPORT("original_call") s32 call(u32 code, u32 entry, u32 kind, s32 a, s32 b, s32 c, s32 d, s32 e, s32 g, s32 h, s32 i,
                                 f64 f1, f64 f2, f64 f3, f64 f4, f64 f5, f64 f6, f64 f7, f64 f8) {
    if (code) {
        return port_original_run(code, kind, a, b, c, d, e, g, h, i, f1, f2, f3, f4, f5, f6, f7, f8);
    }
    stack = (guest_address(stack_bytes) - 255) & ~15u;
    for (u32 n = 0; n < further_count; n++) {
        store_u32(stack + 8 + n * 4, further[n]);
    }
    further_count = 0;
    s32 result = ((Entry)(uintptr_t)entry)(a, b, c, d, e, g, h, i, f1, f2, f3, f4, f5, f6, f7, f8);
    stack = 0;
    return result;
}
