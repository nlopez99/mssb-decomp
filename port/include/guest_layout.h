// Where guest memory lives inside the WebAssembly memory. Shared by the compiler pass, the
// platform code and port/tools/postlink.py.
//
// The game's own code uses guest addresses. Guest address A is stored at host address
// (A ^ GUEST_MASK) + GUEST_REACH, so guest memory runs backwards from the top of the
// WebAssembly memory. See port/README.md#memory.

#ifndef PORT_GUEST_LAYOUT_H
#define PORT_GUEST_LAYOUT_H

#define GUEST_SPACE 0x04000000 // guest addresses are below this power of two
#define GUEST_MASK (GUEST_SPACE - 1)
#define GUEST_REACH 0x00010000 // fields this far from a pointer share its reversed address
#define GUEST_MEMORY_SIZE (GUEST_SPACE + GUEST_REACH)

#endif
