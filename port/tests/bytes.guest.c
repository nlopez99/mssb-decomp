// All constants in this file are bytes and the first one is a text. The linker could take such
// data for a list of texts and merge equal ones, which would tear the tables apart.
#include "check.h"

// semantics.guest.c declares these functions with other types.
s32 takes_byte(u8 value) { return value; }
s32 takes_signed_byte(s8 value) { return value; }
s32 takes_half(s16 value) { return value == 5 ? 1000 : value; }
u32 gives_word(u32 value) { return value; }
u8 gives_byte(u32 value) { return value; }

void test_tables_of_bytes(void) {
    CHECK(strlen("text") == hide(4));
    {
        static const u8 table[] = { 1, 2, 0, 2, 0, 1, 0, 3, 0, 1, 0, 3 };
        u32 i, sum = 0;

        for (i = 0; i < 12; i++) {
            sum = sum * 4 + table[hide(i)];
        }
        CHECK(sum == 0x621313);
    }
}
