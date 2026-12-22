// The memory card, through the console's card library. Called by port/tests/card.test.mjs.
#include "check.h"

#include "Dolphin/card.h"
#include "Dolphin/dvd.h"
#include "Dolphin/os.h"

static u8 workArea[0xA000] ATTRIBUTE_ALIGN(32);
static u8 data[0x4000] ATTRIBUTE_ALIGN(32);

static void fill(u32 seed) {
    u32 i;
    check_seed = seed;
    for (i = 0; i < sizeof(data); i++) {
        data[i] = next_random();
    }
}

static BOOL holds(u32 seed) {
    u32 i;
    check_seed = seed;
    for (i = 0; i < sizeof(data); i++) {
        if (data[i] != (u8)next_random()) {
            return FALSE;
        }
    }
    return TRUE;
}

static const char* game = "GYQE01"; // the number on the disc

static void init(void) {
    __OSBusClock = BUS_CLOCK; // for the time of a new file
    memcpy(DVDGetCurrentDiskID(), game, 6);
    CARDInit();
}

static void mount(void) {
    s32 size, sector, bytes, files;
    init();
    CHECK(CARDProbeEx(0, &size, &sector) == CARD_RESULT_READY);
    CHECK(size == 4 && sector == 0x2000);
    CHECK(CARDMount(0, workArea, NULL) == CARD_RESULT_READY);
    CHECK(CARDCheck(0) == CARD_RESULT_READY);
    CHECK(CARDFreeBlocks(0, &bytes, &files) == CARD_RESULT_READY);
    CHECK(bytes == (59 - 2 * (127 - files)) * 0x2000);
}

void card_save(u32 seed) {
    CARDFileInfo file;
    CARDStat stat;
    mount();
    CHECK(CARDCreate(0, "save", sizeof(data), &file) == CARD_RESULT_READY);
    fill(seed);
    CHECK(CARDWrite(&file, data, sizeof(data), 0) == CARD_RESULT_READY);
    CHECK(CARDGetStatus(0, file.fileNo, &stat) == CARD_RESULT_READY);
    CHECK(stat.length == sizeof(data));
    CHECK(memcmp(stat.gameName, "GYQE", 4) == 0 && memcmp(stat.company, "01", 2) == 0);
    CHECK(CARDClose(&file) == CARD_RESULT_READY);
    CHECK(CARDUnmount(0) == CARD_RESULT_READY);
}

void card_load(u32 seed) {
    CARDFileInfo file;
    mount();
    CHECK(CARDOpen(0, "save", &file) == CARD_RESULT_READY);
    CHECK(CARDRead(&file, data, sizeof(data), 0) == CARD_RESULT_READY);
    CHECK(holds(seed));
    CARDClose(&file);
    CARDUnmount(0);
}

// Another game does not find the file, although it asks for the same name.
void card_of_another_game(void) {
    CARDFileInfo file;
    game = "GALE01";
    mount();
    CHECK(CARDOpen(0, "save", &file) == CARD_RESULT_NOFILE);
    CARDUnmount(0);
}

// The number that the game knows the card by. It refuses a card with 0.
void card_number(BOOL any, u32 high, u32 low) {
    u64 number = 0;
    mount();
    CHECK(CARDGetSerialNo(0, &number) == CARD_RESULT_READY);
    CHECK(any ? number != 0 : number == ((u64)high << 32 | low));
    CARDUnmount(0);
}

void card_missing(void) {
    init();
    CHECK(CARDProbeEx(0, NULL, NULL) == CARD_RESULT_NOCARD);
    CHECK(CARDMount(0, workArea, NULL) == CARD_RESULT_NOCARD);
}

// What the game does with a card that it does not know.
void card_format(void) {
    init();
    CHECK(CARDMount(0, workArea, NULL) == CARD_RESULT_BROKEN);
    CHECK(CARDCheck(0) == CARD_RESULT_BROKEN);
    CHECK(CARDFormat(0) == CARD_RESULT_READY);
    CHECK(CARDCheck(0) == CARD_RESULT_READY);
    CARDUnmount(0);
}
