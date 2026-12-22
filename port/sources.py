"""Which original source files the port compiles, beyond the game folders in build.py."""

MSL = "src/Dolphin/MSL_C/MSL_Common"
MATH = "src/Dolphin/MSL_C/MSL_Common_Embedded/Math/Double_precision"
GX = "src/Dolphin/gx"

# Original library code that does not touch the hardware.
GUEST_LIBRARIES = [
    f"{MSL}/printf.c",
    f"{MSL}/ctype.c",
    f"{MSL}/float.c",
    f"{MSL}/rand.c",
    "src/Dolphin/MSL_C/MSL_Common_Embedded/ansi_fp.c",
    "src/Dolphin/MSL_C/PPC_EABI/math_ppc.c",
    *(f"{MATH}/{name}.c" for name in (
        "e_acos", "e_asin", "e_atan2", "e_fmod", "e_pow", "e_rem_pio2", "e_sqrt", "k_cos", "k_rem_pio2", "k_sin",
        "k_tan", "s_atan", "s_copysign", "s_cos", "s_floor", "s_frexp", "s_ldexp", "s_modf", "s_sin", "s_tan",
        "w_acos", "w_asin", "w_atan2", "w_fmod", "w_pow")),
    *(f"{GX}/{name}.c" for name in (
        "GXInit", "GXAttr", "GXGeometry", "GXFrameBuf", "GXLight", "GXTexture", "GXBump", "GXTev", "GXPixel",
        "GXDraw", "GXDisplayList", "GXTransform")),
    "src/Dolphin/os/OSAlloc.c",
    "src/Dolphin/os/OSArena.c",
    "src/Dolphin/gd/GDBase.c",
    "src/Dolphin/mtx/mtx.c",
    "src/Dolphin/mtx/mtxvec.c",
    "src/Dolphin/mtx/mtx44.c",
    "src/Dolphin/mtx/vec.c",
    "src/Dolphin/mtx/quat.c",
]

# Replaced by port/src.
EXCLUDED: set[str] = set()

# Extra compiler flags by file or folder.
UNIT_FLAGS = {
    "src/Musyx": "-include port/include/musyx_port.h -Ibuild/port/generated",
}
