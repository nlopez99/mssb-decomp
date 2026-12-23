#!/usr/bin/env python3
"""Build the WebAssembly port. Output goes to build/port.

    python3 port/build.py            # the game and its page, in build/port/web
    python3 port/build.py online     # the same and online.wasm, which can go back a few frames
    python3 port/build.py tests      # what the tests in port/tests need
    python3 port/build.py compare    # for port/tests/compare.mjs, needs the original compiler

Needs LLVM 18 (clang, opt, wasm-ld and its development headers) and ninja.
Set LLVM_BIN if it does not find them by itself. See port/README.md.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from zlib import crc32

ROOT = Path(__file__).resolve().parents[1]
OUT = Path("build/port")
sys.path.insert(0, str(ROOT))

from port.sources import EXCLUDED, GUEST_LIBRARIES, LOOSE_CALLS, ONLINE_ONLY, REPLACEABLE, UNIT_FLAGS  # noqa: E402
from tools.ninja_syntax import Writer  # noqa: E402

# The PowerPC front end gives the source its original meaning: big-endian bitfields, signed
# char, 16-bit wchar_t, 64-bit long double, wrapping integers and no type-based aliasing.
GUEST_FLAGS = """
    --target=powerpc-unknown-eabi -O2 -Xclang -disable-llvm-passes -std=gnu11
    -fshort-wchar -fsigned-char -mlong-double-64 -fwrapv -fno-strict-aliasing
    -fno-delete-null-pointer-checks -Wno-everything -Werror=implicit-function-declaration
    -Werror=return-type
    -DNDEBUG=1 -DVERNUM=0 -DVERSION=0 -DNONMATCHING=0 -D__wasm__=1
    -include port/include/prefix.h -Iport/include -Ibuild/port/generated -Iinclude -Iinclude/stl -Isrc/static
""".split()
GUEST_LAYOUT = "E-m:e-p:32:32-p10:8:8-p20:8:8-i64:64-n32:64-S128-ni:1:10:20"
HOST_FLAGS = """
    --target=wasm32-unknown-unknown -O3 -std=gnu11 -ffreestanding -fno-strict-aliasing
    -mbulk-memory -mnontrapping-fptoint -msign-ext -msimd128 -Wall -Wextra -Werror
    -Iport/include
""".split()
# -O0 keeps the linker from merging equal texts, for which it takes any data of single bytes.
LINK_FLAGS = "-O0 --no-entry --error-limit=0 --stack-first --fatal-warnings --export=__heap_base".split()
# The console's 24 MB, its 16 MB of auxiliary memory and the port's own buffers.
GAME_LINK_FLAGS = "--emit-relocs -z stack-size=262144 --initial-memory=67174400 --max-memory=67174400"
# Guest objects hold LLVM bitcode. The linker copies functions of up to 30 instructions into
# their callers in other files and optimizes again. A higher limit adds more size than speed.
# It must not combine calculations into vectors, see SplitCalculations in the compiler pass.
OPTIMIZE_FLAGS = ("--lto-O2 -mllvm -import-instr-limit=30 --thinlto-jobs=all "
                  "-mllvm -vectorize-slp=false -mllvm -force-vector-width=1 -mllvm -disable-vector-combine")
# The linker does not notice that it kept something from before a change of these options.
OPTIMIZE_FLAGS += (f" --thinlto-cache-dir={OUT}/cache/{crc32(OPTIMIZE_FLAGS.encode()):08x}"
                   " --thinlto-cache-policy=cache_size_bytes=500m")

# Where the console kept the game's variables: for the compiler pass and for the port's own code.
ADDRESSES = [str(OUT / "generated/addresses.txt"), str(OUT / "generated/guest_addresses.h")]
MUSYX_TABLES = str(OUT / "generated/musyx_tables.inc")

# Lets port/src/guest define its own version of any function in the unit.
REPLACE = "-guest-replaceable"

# Guest functions called by the web page or by host code. Host code exports its own.
EXPORTS = ["port_init", "port_frame", "port_disc_done"]

# For going back, see port/src/host/states.c. The memory grows when that starts.
ONLINE_MEMORY = " --max-memory=268435456"

# The comparison with the original compiler's code, which lies behind the game's memory.
ORIGINAL = OUT / "original"
COMPARE_EXPORTS = ["__wasm_call_ctors", "__stack_pointer", "port_wide_result", "port_left_on_stack"]
COMPARE_MEMORY = " --initial-memory=72417280 --max-memory=72417280"

# Program modules. The console loaded the last three from disc on demand.
MODULES = {
    "main": ["src/static", "src/Unknown", "src/C3", "src/charPipeline", "src/HVQM4", "src/Musyx"],
    "menus": ["src/menus"],
    "game": ["src/game"],
    "challenge": ["src/challenge"],
}


# From the packages for Ubuntu and from Homebrew, on Macs with Apple and with Intel processors.
LLVM_FOLDERS = ["/usr/lib/llvm-18/bin", "/opt/homebrew/opt/llvm@18/bin", "/usr/local/opt/llvm@18/bin"]


def find_tool(name: str) -> str:
    folders = [os.environ["LLVM_BIN"]] if os.environ.get("LLVM_BIN") else LLVM_FOLDERS
    path = shutil.which(name, path=os.pathsep.join(folders)) or shutil.which(f"{name}-18") or shutil.which(name)
    if not path:
        sys.exit(f"{name} not found. Install LLVM 18 or set LLVM_BIN, see port/README.md.")
    version = subprocess.run([path, "--version"], capture_output=True, text=True).stdout
    if not re.search(r"\b18\.\d+\.\d+", version):  # for instance Apple's own compiler
        sys.exit(f"{path} does not belong to LLVM 18. Install it or set LLVM_BIN, see port/README.md.")
    return path


class Build:
    def __init__(self, ninja: Writer):
        self.ninja = ninja
        self.tools = {name: find_tool(name) for name in ("clang", "clang++", "opt", "wasm-ld", "llvm-config", "llvm-nm")}
        self.plugin = str(OUT / "GuestMemory.so")
        self.guests: set[str] = set()
        self.objects = OUT / "obj"
        self.comparison: list[str] = []
        self.online = False

    def rules(self) -> None:
        n, tools = self.ninja, self.tools
        cxxflags = subprocess.run([tools["llvm-config"], "--cxxflags"], check=True, capture_output=True, text=True).stdout.split()
        shared = "-dynamiclib -undefined dynamic_lookup" if sys.platform == "darwin" else "-shared"
        n.rule("plugin", f"{tools['clang++']} {shared} -fPIC -O2 {' '.join(cxxflags)} $in -o $out", "PLUGIN $out")
        n.rule(
            "guest",
            f"{tools['clang']} {' '.join(GUEST_FLAGS)} $flags -MMD -MF $out.d -MT $out -emit-llvm -c $in -o $out.bc && "
            f"{tools['opt']} -mtriple=wasm32-unknown-unknown -data-layout={GUEST_LAYOUT} "
            f"-load-pass-plugin={self.plugin} -guest-loose-call={','.join(LOOSE_CALLS)} "
            f"-guest-addresses={ADDRESSES[0]} -guest-signatures=$out.types $passflags '-passes=default<O2>' -module-summary -module-hash $out.bc -o $out",
            "GUEST $in", depfile="$out.d", deps="gcc",
        )
        # The linker would connect these names to the game's own functions, which take guest
        # addresses. Clang may add such calls by itself, so look at its output.
        forbidden = "memcpy|memmove|memset|memcmp|bcmp"
        n.rule("host", f"{tools['clang']} {' '.join(HOST_FLAGS)} $flags -MMD -MF $out.d -c $in -o $out && "
                       f"! {tools['llvm-nm']} -u $out | grep -E ' ({forbidden})$$'",
               "HOST $in", depfile="$out.d", deps="gcc")
        # One link at a time, because each uses all processors and may find finished work in the cache.
        n.pool("link", 1)
        n.rule("link", f"{tools['wasm-ld']} {' '.join(LINK_FLAGS)} $flags @$out.rsp -Map=$out.map -o $out", "LINK $out",
               rspfile="$out.rsp", rspfile_content="$in", pool="link")
        n.rule("check", f"{sys.executable} port/tools/check_calls.py $out.rsp $objects $out", "CHECK $out",
               rspfile="$out.rsp", rspfile_content="$in")
        n.rule("postlink", f"{sys.executable} port/tools/postlink.py $in $out {ADDRESSES[1]}", "POSTLINK $out")
        n.rule("generate", f"{sys.executable} $script $out", "GENERATE $out")
        n.rule("copy", "cp $in $out", "COPY $out")
        n.build(self.plugin, "plugin", "port/pass/GuestMemory.cpp", implicit=["port/include/guest_layout.h"])

    def guest(self, source: str, flags: str = "", passflags: str = "") -> str:
        target = str(self.objects / Path(source).with_suffix(".o"))
        if self.comparison:
            passflags += f" -guest-compare={self.comparison[0]}"
        if self.online:
            passflags += " -guest-mark-writes"
        self.ninja.build(target, "guest", source, implicit=[self.plugin, ADDRESSES[0], *self.comparison],
                         order_only=[ADDRESSES[1], MUSYX_TABLES], variables={"flags": flags, "passflags": passflags})
        self.guests.add(target)
        return target

    def host(self, source: str, flags: str = "") -> str:
        target = str(self.objects / Path(source).with_suffix(".o"))
        if self.online:
            flags += " -DPORT_ONLINE"
        self.ninja.build(target, "host", source, variables={"flags": flags})
        return target

    def wasm(self, name: str, objects: list[str], flags: str = "") -> str:
        checked, raw, final = (str(OUT / f"{name}{suffix}") for suffix in (".checked", ".raw.wasm", ".wasm"))
        self.ninja.build(checked, "check", [o for o in objects if o in self.guests], implicit=["port/tools/check_calls.py"],
                         variables={"objects": str(self.objects)})
        self.ninja.build(raw, "link", objects, implicit=[checked],
                         variables={"flags": f"{GAME_LINK_FLAGS} {OPTIMIZE_FLAGS} {flags}"})
        self.ninja.build(final, "postlink", raw, implicit=["port/tools/postlink.py", "port/include/guest_layout.h", ADDRESSES[1]])
        return final

    def unpacker(self) -> str:
        target = str(OUT / "unpack.wasm")
        self.ninja.build(target, "link", self.host("port/src/disc/unpack.c"), variables={"flags": "-z stack-size=4096"})
        return target

    def page(self, modules: list[str]) -> list[str]:
        """Everything a web server has to offer, in one folder."""
        files = [p.relative_to(ROOT) for p in sorted((ROOT / "port/web").rglob("*")) if p.is_file()]
        return [self.offer(str(f), str(f.relative_to("port/web"))) for f in files] + [self.offer(m, Path(m).name) for m in modules]

    def offer(self, source: str, name: str) -> str:
        target = str(OUT / "web" / name)
        self.ninja.build(target, "copy", source)
        return target


def sources(folder: str) -> list[str]:
    return sorted(str(p.relative_to(ROOT)) for p in (ROOT / folder).rglob("*.c"))


def game_objects(build: Build) -> list[str]:
    def flags(source: str) -> str:
        return " ".join(value for prefix, value in UNIT_FLAGS.items() if source.startswith(prefix))

    objects = []
    for module, folders in MODULES.items():
        # Each module on disc had its own entry and exit functions.
        names = "" if module == "main" else f"-D_prolog={module}_prolog -D_epilog={module}_epilog "
        for folder in folders:
            objects += [build.guest(s, names + flags(s), REPLACE if s in REPLACEABLE else "")
                        for s in sources(folder) if s not in EXCLUDED]
    # The port replaces the library functions that touch hardware or use PowerPC vectors.
    objects += [build.guest(s, flags(s), REPLACE) for s in GUEST_LIBRARIES]
    objects += [build.guest(s, passflags=included_unit(s)) for s in sources("port/src/guest")]
    objects += [build.host(s) for s in sources("port/src/host") if build.online or s not in ONLINE_ONLY]
    return objects


def included_unit(source: str) -> str:
    """Two of the port's files contain an original file, to add to its private functions."""
    found = re.search(r"^#include <(\w+\.c)>", (ROOT / source).read_text(), re.M)
    return f"-guest-unit=src/static/{found[1]}" if found else ""


def symbol_tables() -> list[str]:
    return sorted(str(p.relative_to(ROOT)) for p in (ROOT / "config/GYQE01").rglob("s*.txt"))


def exports(names: list[str]) -> str:
    return " ".join(f"--export={name}" for name in names)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("targets", nargs="*", default=["web"], help="web (default), online, tests or compare")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count())
    parser.add_argument("-k", "--keep-going", action="store_true")
    arguments = parser.parse_args()

    os.chdir(ROOT)
    OUT.mkdir(parents=True, exist_ok=True)
    with (OUT / "build.ninja").open("w") as output:
        ninja = Writer(output, width=200)
        ninja.variable("ninja_required_version", "1.8")
        build = Build(ninja)
        build.rules()
        for outputs, script, inputs in ((MUSYX_TABLES, "tools/musyx_tables.py", []),
                                        (ADDRESSES, "port/tools/addresses.py", symbol_tables())):
            ninja.build(outputs, "generate", implicit=[script, *inputs], variables={"script": script})
        objects = game_objects(build)
        unpacker = build.unpacker()
        ninja.build("web", "phony", build.page([build.wasm("game", objects, exports(EXPORTS)), unpacker]))
        # The tests use the whole game, so they are linked with it.
        tests = sources("port/tests")
        names = [name for test in tests for name in re.findall(r"^void (\w+)\(", (ROOT / test).read_text(), re.M)]
        test_module = build.wasm("tests", objects + [build.guest(test) for test in tests], exports(EXPORTS + names))
        build.objects, build.online = OUT / "obj-online", True
        online = build.wasm("online", game_objects(build), exports(EXPORTS) + ONLINE_MEMORY)
        build.online = False
        ninja.build("online", "phony", ["web", build.offer(online, "online.wasm")])
        ninja.build("tests", "phony", ["web", test_module, online])
        if "compare" in arguments.targets:
            subprocess.run([sys.executable, "port/tools/original.py", str(ORIGINAL)], check=True)
            build.objects = OUT / "obj-compare"
            build.comparison = [str(ORIGINAL / "functions.txt")]
            objects = game_objects(build) + [build.guest("port/src/original/cache.c"), build.host("port/src/original/powerpc.c")]
            ninja.build("compare", "phony", [build.wasm("compare", objects, exports(EXPORTS + COMPARE_EXPORTS) + COMPARE_MEMORY),
                                             unpacker])
        ninja.default("web")
    command = ["ninja", "-f", str(OUT / "build.ninja"), f"-j{arguments.jobs}"]
    sys.exit(subprocess.run(command + (["-k0"] if arguments.keep_going else []) + arguments.targets).returncode)


if __name__ == "__main__":
    main()
