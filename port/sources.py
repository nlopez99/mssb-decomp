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

# Functions that some callers declare with extra parameters or another result type. The
# console ignored the difference, but a direct WebAssembly call would trap. Callers that pass
# too few arguments need a fix in the source instead.
LOOSE_CALLS = """
    ReverbHIModify SKNLoadFile
    fn_80009018 fn_8000CEF0 fn_8000FE54 fn_8000FF04 fn_800118AC fn_80021188 fn_800211BC fn_80021410 fn_80021AC0
    fn_80022CB4 fn_80025FFC fn_80037BAC fn_80038CD0 fn_80048820 fn_80048BEC fn_80048E00 fn_8004BAEC fn_8004BD6C
    fn_80050F78 fn_80052634 fn_80052D70 fn_80062ED4 fn_80063010 fn_800637BC fn_800637D4 fn_800638B4 fn_8006C3F8
    fn_8006C6C4 fn_800A6870 fn_800B0A14_removeQueue fn_800B0A5C_insertQueue fn_800B216C fn_800B2BA8 fn_800B4A44
    fn_800B4C40
""".split()

# Extra compiler flags by file or folder.
UNIT_FLAGS = {
    "src/Musyx/snd_synthapi.c": "-Wno-error=return-type",
    "src/Musyx": "-include port/include/musyx_port.h -Ibuild/port/generated",
    # The SDK redeclares some functions as static and leaves the bodies of unused ones empty.
    "src/Dolphin": "-include port/include/library_port.h -fms-extensions -Wno-error=return-type",
}
