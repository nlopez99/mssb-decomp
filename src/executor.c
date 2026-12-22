#include "executor.h"

#include "Dolphin/PPCArch.h"
#include "Dolphin/os.h"
#include "Dolphin/OS/OSContext.h"
// #include "dolphin"
// #include "main.h"

BOOL construct_skip;

void _prolog() {
    voidfunctionptr *constructor;

    /* call static initializers */
    if (!construct_skip) {
        for (constructor = _ctors; *constructor; constructor++) {
            (*constructor)();
        }
    }
    main();
}

void _epilog() {
  voidfunctionptr *destructor;

  /* call static destructors */
  for (destructor = _dtors; *destructor; destructor++) {
    (*destructor)();
  }
}

void _unresolved() {
  u32 i;
  u32* p;

  OSReport(VT_COL(RED, WHITE) "\nError: A called an unlinked function.\n");
  OSReport("Address:      Back Chain    LR Save\n");

  for (i = 0, p = (u32*)OSGetStackPointer(); p && (u32)p != 0xffffffff && i++ < 16; p = (u32*)*p) {
    OSReport("0x%08x:   0x%08x    0x%08x\n", p, p[0], p[1]);
  }

  OSReport("\n" VT_RST "\n");
}
