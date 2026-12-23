// Remembers the game's last states, so that it can go back a few frames and run them again with
// other inputs. Online play needs this, because each computer guesses what the other player does.
// Only the build of `port/build.py online` contains this file. See port/README.md#online-play.
//
// The state is all of the game's memory, the host variables that are marked with STATE, and the
// parts of host memory that call state_before() before they change. The compiler pass marks every
// page that the game writes to, so only these pages can differ from the last state. What the
// graphics code made from the game's memory is not part of the state: it finds out by itself which
// parts changed, see written.c.
#include "gpu.h"

#define PAGE (1u << WRITTEN_PAGE_BITS)
#define STATES 32         // a power of two. All but one can be gone back to.
#define ENTRIES 0x10000   // a power of two
#define GROW_BY 64        // units of 64 KB
#define STACK_TOP 0x40000 // the game's stack runs down from here
#define STACK_USED 0x10000

u8 written_pages[GUEST_MEMORY_SIZE >> WRITTEN_PAGE_BITS]; // by host address

extern u8 __start_state[], __stop_state[]; // The linker puts the variables with STATE between them.
extern u8 __heap_base[];
extern u32 port_memory_end(void); // guest code
extern void port_written(guest address, u32 size);
extern void gpu_finish(void);
extern void texture_go_back(u32 frame);
extern void platform_go_back(void);

// The memory has grown, so the page has to look for it again.
IMPORT("grown") void js_grown(void);

// What a page contained in one state, if it was different in the next one.
typedef struct Entry {
    u32 page;
    u8 *old;
} Entry;

typedef struct State {
    u32 end;   // of the entries of all states before it
    u32 frame; // of the graphics code
} State;

static State states[STATES];
static u32 newest, oldest, most; // numbers of states, and how many the oldest can be behind
static Entry entries[ENTRIES];
static u32 entries_end;
static u8 *free_pages; // each begins with the address of the next one
static u8 *variables;  // of each state

// The game's memory as it was in the newest state: a copy of each page. When a page changes, the
// copy moves to an entry, and the page gets a new one.
static u32 first_page, end_page;
static u8 **copies;
static BOOL32 incomplete; // memory ran out, so it is not possible to go back to the newest state

// Of the copies, for state_sum(). Most states are never compared, so it looks at a page only then.
static u64 *hashes;
static u8 *outdated;
static u64 sum;

static u8 *page_at(u32 page) {
    return (u8 *)((uintptr_t)page << WRITTEN_PAGE_BITS);
}

static u32 variables_size(void) {
    return ((u32)(__stop_state - __start_state) + 15) & ~15u;
}

static u8 *variables_of(u32 state) {
    return variables + state % STATES * variables_size();
}

// The compiler does not know that this reads or writes the variables with STATE. The two empty
// instructions keep it from moving or removing its own reads and writes of them.
static void copy_variables(u8 *to, const u8 *from) {
    __asm__ volatile("" : : : "memory");
    __builtin_memcpy(to, from, (u32)(__stop_state - __start_state));
    __asm__ volatile("" : : : "memory");
}

static BOOL32 same_page(const void *a, const void *b) {
    const v128_t *p = a, *q = b;
    for (u32 i = 0; i < PAGE / 16; i += 4) {
        v128_t different = wasm_v128_or(wasm_v128_or(wasm_v128_xor(p[i], q[i]), wasm_v128_xor(p[i + 1], q[i + 1])),
                                        wasm_v128_or(wasm_v128_xor(p[i + 2], q[i + 2]), wasm_v128_xor(p[i + 3], q[i + 3])));
        if (wasm_v128_any_true(different)) {
            return FALSE;
        }
    }
    return TRUE;
}

// ---- Comparing two computers ----

// The sign of a result that does not exist, like 0.0 / 0.0, depends on the processor. The game
// stores such numbers, but nothing that it does depends on the sign. So take the console's.
static inline v128_t same_nan(v128_t words) {
    v128_t single = wasm_i32x4_eq(words, wasm_u32x4_const_splat(0xFFC00000));
    v128_t high = wasm_i32x4_eq(words, wasm_u32x4_const_splat(0xFFF80000)); // of a double
    return wasm_v128_xor(words, wasm_v128_and(wasm_v128_or(single, high), wasm_u32x4_const_splat(0x80000000)));
}

// Every word changes two of the four numbers in `hash`, so the next words cannot undo it by chance.
static inline v128_t mix(v128_t hash, v128_t words) {
    words = same_nan(words);
    hash = wasm_i32x4_mul(wasm_v128_xor(hash, words), wasm_u32x4_const_splat(0x9E3779B1));
    hash = wasm_v128_xor(hash, wasm_u32x4_shr(hash, 15));
    return wasm_i32x4_add(hash, wasm_i32x4_shuffle(words, words, 1, 2, 3, 0));
}

static inline u64 mix_all(u64 hash, v128_t part) {
    hash = (hash ^ wasm_u64x2_extract_lane(part, 0)) * 0x9E3779B97F4A7C15;
    hash = (hash ^ hash >> 32 ^ wasm_u64x2_extract_lane(part, 1)) * 0xC2B2AE3D27D4EB4F;
    return hash ^ hash >> 29;
}

static u64 hash_page(u32 number, const void *page) {
    const v128_t *p = page;
    v128_t a = wasm_u32x4_splat(number), b = a, c = a, d = a;
    for (u32 i = 0; i < PAGE / 16; i += 4) {
        a = mix(a, p[i]);
        b = mix(b, p[i + 1]);
        c = mix(c, p[i + 2]);
        d = mix(d, p[i + 3]);
    }
    return mix_all(mix_all(mix_all(mix_all(number, a), b), c), d);
}

// The next page from `page` on that has a mark, or `end`. Most pages have none.
static u32 next_mark(const u8 *marks, u32 page, u32 end) {
    for (; page < end; page++) {
        if (page + 16 <= end && !wasm_v128_any_true(wasm_v128_load(marks + page))) {
            page += 15;
        } else if (marks[page]) {
            return page;
        }
    }
    return end;
}

// Two computers with the same newest state get the same number.
EXPORT("state_sum") u32 state_sum(void) {
    u32 pages = end_page - first_page;
    for (u32 i = 0; (i = next_mark(outdated, i, pages)) < pages; i++) {
        outdated[i] = 0;
        u64 now = hash_page(first_page + i, copies[i]);
        sum += now - hashes[i];
        hashes[i] = now;
    }
    return (u32)(sum ^ sum >> 32);
}

// ---- Room for old pages ----

static void free_page(u8 *page) {
    *(u8 **)page = free_pages;
    free_pages = page;
}

static void forget_oldest(void) {
    oldest++;
    for (u32 i = states[(oldest - 1) % STATES].end; i != states[oldest % STATES].end; i++) {
        free_page(entries[i % ENTRIES].old);
    }
}

static BOOL32 more_pages(void) {
    u32 at = __builtin_wasm_memory_grow(0, GROW_BY);
    if (at == ~0u) {
        return FALSE;
    }
    js_grown();
    for (u32 i = GROW_BY << 16 >> WRITTEN_PAGE_BITS; i--;) {
        free_page((u8 *)((uintptr_t)at << 16) + (i << WRITTEN_PAGE_BITS));
    }
    return TRUE;
}

static u8 *copy_page(const u8 *from) {
    u8 *copy = free_pages;
    free_pages = *(u8 **)copy;
    __builtin_memcpy(copy, from, PAGE);
    return copy;
}

// Makes room for another entry and a new page. Returns false if that is not possible.
static BOOL32 make_room(void) {
    while (entries_end - states[oldest % STATES].end >= ENTRIES || (!free_pages && !more_pages())) {
        if (oldest == newest) {
            incomplete = TRUE;
            return FALSE;
        }
        forget_oldest();
    }
    return TRUE;
}

// ---- Marks ----

// Host code that writes to guest memory calls this, and so does the game before it writes a block
// of unknown size.
EXPORT("port_touched") void port_touched(guest address, u32 size) {
    if (size == 0) {
        return;
    }
    u32 first = (uintptr_t)host_bytes(address, size) >> WRITTEN_PAGE_BITS;
    u32 last = (uintptr_t)host_bytes(address, 1) >> WRITTEN_PAGE_BITS;
    __builtin_memset(written_pages + first, 1, last - first + 1);
}

// Before something is written to host memory that belongs to the state.
void state_before(const void *address, u32 size) {
    if (!most || size == 0) {
        return;
    }
    u32 first = (uintptr_t)address >> WRITTEN_PAGE_BITS, last = ((uintptr_t)address + size - 1) >> WRITTEN_PAGE_BITS;
    for (u32 page = first; page <= last; page++) {
        if (!written_pages[page] && make_room()) {
            written_pages[page] = 1;
            entries[entries_end++ % ENTRIES] = (Entry){ page, copy_page(page_at(page)) };
        }
    }
}

// The page is about to write to this part of the memory.
EXPORT("state_expect") void state_expect(const u8 *address, u32 size) {
    if (!most || size == 0) {
        return;
    }
    u32 first = (uintptr_t)address >> WRITTEN_PAGE_BITS, last = ((uintptr_t)address + size - 1) >> WRITTEN_PAGE_BITS;
    if (first >= first_page) {
        __builtin_memset(written_pages + first, 1, last - first + 1);
    } else {
        state_before(address, size);
    }
}

// ---- States ----

static void end_state(void) {
    copy_variables(variables_of(newest), __start_state);
    states[newest % STATES] = (State){ entries_end, gpu.frame };
}

// What functions leave on the stack must not make a difference to the next ones.
static void clear_stack(void) {
    u8 *end = host_bytes(STACK_TOP - STACK_USED, STACK_USED); // guest memory runs backwards
    __builtin_memset(end, 0, STACK_USED);
    __builtin_memset(written_pages + ((uintptr_t)end >> WRITTEN_PAGE_BITS), 0, STACK_USED >> WRITTEN_PAGE_BITS);
}

// After a frame: remembers the present state and returns its number, which is one more than the
// last one.
EXPORT("state_keep") u32 state_keep(void) {
    gpu_finish();
    clear_stack();
    for (u32 page = first_page; (page = next_mark(written_pages, page, end_page)) < end_page; page++) {
        written_pages[page] = 0;
        u8 **copy = &copies[page - first_page];
        if (same_page(page_at(page), *copy)) {
            continue;
        }
        if (make_room()) {
            entries[entries_end++ % ENTRIES] = (Entry){ page, *copy };
            *copy = copy_page(page_at(page));
        } else {
            __builtin_memcpy(*copy, page_at(page), PAGE);
        }
        outdated[page - first_page] = 1;
    }
    for (u32 i = states[newest % STATES].end; i != entries_end; i++) {
        written_pages[entries[i % ENTRIES].page] = 0; // from state_before()
    }
    newest++;
    if (newest - oldest > most) {
        forget_oldest();
    }
    end_state();
    if (incomplete) {
        incomplete = FALSE;
        while (oldest != newest) {
            forget_oldest();
        }
    }
    return newest;
}

// Remembers the present state as number 0. Besides the newest state there will be up to `count`
// older ones. Returns false if there is not enough memory.
EXPORT("state_start") BOOL32 state_start(u32 count) {
    first_page = (u32)(uintptr_t)host_bytes(port_memory_end() - 1, 1) >> WRITTEN_PAGE_BITS;
    end_page = GUEST_MEMORY_SIZE >> WRITTEN_PAGE_BITS;
    u32 pages = end_page - first_page;
    u32 bytes = (pages << WRITTEN_PAGE_BITS) + STATES * variables_size() + pages * (sizeof(u8 *) + sizeof(u64) + sizeof(u8));
    u32 at = __builtin_wasm_memory_grow(0, (bytes + 0xFFFF) >> 16);
    if (__heap_base > page_at(first_page) || at == ~0u || !more_pages()) {
        return FALSE;
    }
    u8 *copy = (u8 *)((uintptr_t)at << 16);
    variables = copy + (pages << WRITTEN_PAGE_BITS);
    hashes = (u64 *)(variables + STATES * variables_size());
    copies = (u8 **)(hashes + pages);
    outdated = (u8 *)(copies + pages);
    gpu_finish();
    clear_stack();
    __builtin_memcpy(copy, page_at(first_page), pages << WRITTEN_PAGE_BITS);
    for (u32 i = 0; i < pages; i++) {
        copies[i] = copy + (i << WRITTEN_PAGE_BITS);
        outdated[i] = 1;
    }
    __builtin_memset(written_pages, 0, sizeof(written_pages));
    most = min_u32(count, STATES - 1);
    end_state();
    state_sum(); // the first one takes longest
    return TRUE;
}

static void go_back(u32 page, const u8 *old) {
    __builtin_memcpy(page_at(page), old, PAGE);
    if (page >= first_page) {
        port_written(((page << WRITTEN_PAGE_BITS) - GUEST_REACH) ^ (GUEST_MASK & -PAGE), PAGE);
    }
}

// Goes back to the state with this number. Returns false if it is not there any more.
EXPORT("state_back") BOOL32 state_back(u32 number) {
    if (!most || number - oldest > newest - oldest || incomplete) {
        return FALSE;
    }
    for (u32 page = first_page; (page = next_mark(written_pages, page, end_page)) < end_page; page++) {
        written_pages[page] = 0;
        go_back(page, copies[page - first_page]);
    }
    for (u32 i = states[newest % STATES].end; i != entries_end; i++) {
        written_pages[entries[i % ENTRIES].page] = 0;
    }
    newest = number;
    const State *state = &states[newest % STATES];
    // The oldest entry of a page counts.
    for (u32 i = state->end; i != entries_end; i++) {
        Entry entry = entries[i % ENTRIES];
        if (!written_pages[entry.page]) {
            written_pages[entry.page] = 1;
            go_back(entry.page, entry.old);
            if (entry.page >= first_page) {
                u8 **copy = &copies[entry.page - first_page], *newer = *copy;
                *copy = entry.old;
                entry.old = newer;
                outdated[entry.page - first_page] = 1;
            }
        }
        free_page(entry.old);
    }
    for (u32 i = state->end; i != entries_end; i++) {
        written_pages[entries[i % ENTRIES].page] = 0;
    }
    entries_end = state->end;
    // These registers are not the console's.
    f32 scale = gpu.scale;
    u32 frame = gpu.frame, skip = gpu.skip;
    copy_variables(__start_state, variables_of(newest));
    gpu.scale = scale;
    gpu.frame = frame;
    gpu.skip = skip;
    gpu.dirty = DIRTY_ALL;
    texture_go_back(state->frame);
    platform_go_back();
    return TRUE;
}

// For tests: the number of a page that is not as in the newest state and has no mark, or 0.
EXPORT("state_unmarked") u32 state_unmarked(void) {
    clear_stack();
    for (u32 page = first_page; page < end_page; page++) {
        if (!written_pages[page] && !same_page(page_at(page), copies[page - first_page])) {
            return page;
        }
    }
    return 0;
}
