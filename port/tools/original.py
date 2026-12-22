#!/usr/bin/env python3
"""Link the original compiler's code for the comparison with the port (port/tests/compare.mjs).

Compiles the game with the project's own Metrowerks compiler, whose output matches the disc, and
resolves all references against the port's guest memory: variables are where port/tools/addresses.py
puts them, and function pointers are numbers in the WebAssembly table. The numbers are only known at
run time, so the places that need one are listed. Needs no game files. See
port/tools/check_matching.py for how to fetch the compiler.

Writes to the given folder:
    functions.txt   for the compiler pass: "number file scope name" of each function. The file is
                    "-" if only the port has the function.
    original.json   the same, with the places to fill in, and where the constants belong
    original.bin    the code, followed by the constants
"""

from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from port.build import MODULES  # noqa: E402
from port.sources import GUEST_LIBRARIES  # noqa: E402
from port.tools.addresses import layout, place_sections, read_files  # noqa: E402
from port.tools.check_matching import compile_unit, includes, load_objects  # noqa: E402

# Instructions live outside guest memory. See port/src/original/powerpc.c.
CODE = 0x10000000
NATIVE = 1 << 26  # an instruction that the console did not have: call the port's function
SMALL_DATA = 0x003D0000  # what the registers for small data point to
# Some files of the libraries have more constants than the original's. Those go below the stack, where
# the instructions for small data can reach them without a register.
SPARE = 0x1000, 0x2000

ADDR32, ADDR16_LO, ADDR16_HI, ADDR16_HA, REL24, REL14, SDA21 = 1, 4, 5, 6, 10, 11, 109
EXCEPTIONS = ("extab", "extabindex")  # tables for C++
# The compiler's helpers: saving registers, 64-bit division, variable arguments.
RUNTIME = ["src/Dolphin/Runtime/runtime.c", "src/Dolphin/Runtime/__va_arg.c"]
# Without rand.c, because its variable belongs to the port's version.
LIBRARIES = [s for s in GUEST_LIBRARIES
             if s.startswith(("src/Dolphin/MSL_C", "src/Dolphin/mtx")) and not s.endswith("/rand.c")]


@dataclass
class Symbol:
    name: str
    value: int
    size: int
    shared: bool
    weak: bool
    section: int


@dataclass
class Unit:
    source: str
    data: bytes
    sections: list[tuple] = field(default_factory=list)  # name, type, flags, offset, size, link, info
    symbols: list[Symbol] = field(default_factory=list)
    addresses: dict[int, int] = field(default_factory=dict)  # of the sections

    def __post_init__(self) -> None:
        table, = struct.unpack_from(">I", self.data, 0x20)
        entry, count, names = struct.unpack_from(">HHH", self.data, 0x2E)
        headers = [struct.unpack_from(">10I", self.data, table + n * entry) for n in range(count)]

        def text(section: int, offset: int) -> str:
            start = headers[section][4] + offset
            return self.data[start:self.data.index(b"\0", start)].decode("latin-1")

        self.sections = [(text(names, h[0]), h[1], h[2], h[4], h[5], h[6], h[7]) for h in headers]
        for h in headers:
            if h[1] == 2:
                for at in range(h[4], h[4] + h[5], 16):
                    name, value, size, info, _, section = struct.unpack_from(">IIIBBH", self.data, at)
                    self.symbols.append(Symbol(text(h[6], name), value, size, info >> 4 != 0, info >> 4 == 2, section))

    def relocations(self, section: int):
        for name, kind, _, offset, size, _, target in self.sections:
            if kind == 4 and target == section:
                for at in range(offset, offset + size, 12):
                    place, info, addend = struct.unpack_from(">IIi", self.data, at)
                    yield place, info & 0xFF, self.symbols[info >> 8], addend


def compile_all(sources: list[str], folder: Path) -> list[Unit]:
    objects = load_objects()

    def compile_one(source: str) -> Unit | str:
        output = folder / Path(source).with_suffix(".o")
        files = [ROOT / name for name in includes(ROOT, source)]
        if not output.exists() or output.stat().st_mtime < max(f.stat().st_mtime for f in files):
            version, flags = objects[source]
            error = compile_unit(ROOT, source, version, [*flags, "-DPORT=1"], output)  # addresses start at 0
            if error:
                return f"{source}: {error}"
        return Unit(source, output.read_bytes())

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        units = list(pool.map(compile_one, (s for s in sources if s in objects)))
    if errors := [u for u in units if isinstance(u, str)]:
        sys.exit("\n".join(errors))
    return units


def main() -> None:
    folder = Path(sys.argv[1])
    folder.mkdir(parents=True, exist_ok=True)
    os.chdir(ROOT)
    tables = ROOT / "build/port/generated/musyx_tables.inc"
    tables.parent.mkdir(parents=True, exist_ok=True)
    if not tables.exists():
        subprocess.run([sys.executable, "tools/musyx_tables.py", str(tables)], check=True)
    sources = [str(p) for folders in MODULES.values() for f in folders for p in sorted(Path(f).rglob("*.c"))]
    units = compile_all(sources + LIBRARIES + RUNTIME, folder / "obj")

    variables, _ = layout()
    known = {v.name: v.address for v in variables if not v.local}
    places = {(f"src/{file}", section): (bases[section][0] + start, end - start) for module, bases in place_sections().items()
              for section, parts in read_files(module).items() if section in bases for start, end, file in reversed(parts)}
    spare = SPARE[0]

    # Give every function a place. Modules may use the same name for their own functions.
    code = bytearray()
    functions: list[dict] = []
    shared: dict[str, int] = {}
    own: dict[tuple[str, int, int], int] = {}
    for unit in units:
        for index, (name, _, flags, offset, size, _, _) in enumerate(unit.sections):
            if not flags & 2 or not size:
                continue
            if flags & 4:
                unit.addresses[index] = CODE + len(code)
                code += unit.data[offset:offset + size]
                code += bytes(-len(code) % 16)
            elif (unit.source, name) in places:
                unit.addresses[index], room = places[unit.source, name]
                if size > room:
                    if unit.source not in LIBRARIES + RUNTIME or spare + size > SPARE[1]:
                        sys.exit(f"{unit.source}: {name} is too large")
                    unit.addresses[index] = spare
                    spare += size + 7 & ~7
            elif name not in EXCEPTIONS:
                print(f"{unit.source}: {name} has no place")
        for symbol in unit.symbols:
            if (symbol.name and (symbol.size or symbol.shared) and symbol.section in unit.addresses
                    and unit.sections[symbol.section][2] & 4):
                number = own[unit.source, symbol.section, symbol.value] = len(functions)
                functions.append({"file": unit.source, "name": symbol.name, "size": symbol.size, "shared": symbol.shared,
                                  "code": unit.addresses[symbol.section] + symbol.value})
                if symbol.shared and (symbol.name not in shared or not symbol.weak):
                    shared[symbol.name] = number

    def native(name: str) -> int:
        if name not in shared:
            nonlocal code
            shared[name] = len(functions)
            functions.append({"file": "-", "name": name, "size": 0, "shared": True, "code": CODE + len(code)})
            code += struct.pack(">II", NATIVE | shared[name], 0)
        return shared[name]

    fill: list[tuple[int, int, int]] = []  # kind of relocation, address, function
    constants: list[tuple[int, int, str, str]] = []  # guest address, size, name, section
    contents = bytearray()
    unknown: set[str] = set()
    for unit in units:
        for index, address in unit.addresses.items():
            name, kind, flags, offset, size, _, _ = unit.sections[index]
            body = bytearray(unit.data[offset:offset + size] if kind != 8 else b"")
            for place, how, symbol, addend in unit.relocations(index):
                function = target = None
                if symbol.section in unit.addresses:
                    target = unit.addresses[symbol.section] + symbol.value + addend
                    if unit.sections[symbol.section][2] & 4:
                        # Everything else that points into the code is a table of a switch.
                        function = own.get((unit.source, symbol.section, symbol.value + addend))
                elif symbol.section == 0 or symbol.section >= 0xFF00:
                    if symbol.name in known:
                        target = known[symbol.name] + addend
                    elif symbol.name in shared or not symbol.section:
                        function = native(symbol.name)
                        target = functions[function]["code"] + addend
                if target is None:
                    unknown.add(f"{unit.source} {name} {symbol.name}")
                    continue
                word = struct.unpack_from(">I", body, place & ~3)[0]
                if how == REL24:
                    word = word & 0xFC000003 | (target - address - place) & 0x03FFFFFC
                elif how == REL14:
                    word = word & 0xFFFF0003 | (target - address - place) & 0xFFFC
                elif how == SDA21 and target < SPARE[1]:
                    word = word & 0xFFE00000 | target
                elif how == SDA21:
                    assert function is None and abs(target - SMALL_DATA) < 0x8000, symbol.name
                    word = word & 0xFFE00000 | 13 << 16 | (target - SMALL_DATA) & 0xFFFF
                elif function is not None:
                    fill.append((how, address + (place & ~3), function))
                elif how == ADDR32:
                    word = target & 0xFFFFFFFF
                elif how == ADDR16_LO:
                    word = word & 0xFFFF0000 | target & 0xFFFF
                elif how == ADDR16_HI:
                    word = word & 0xFFFF0000 | target >> 16 & 0xFFFF
                elif how == ADDR16_HA:
                    word = word & 0xFFFF0000 | (target + 0x8000 >> 16) & 0xFFFF
                else:
                    sys.exit(f"{unit.source}: relocation {how}")
                struct.pack_into(">I", body, place & ~3, word)
            if flags & 4:
                code[address - CODE:address - CODE + size] = body
            elif kind != 8:
                for symbol in unit.symbols:
                    if symbol.section == index and symbol.size:
                        constants.append((address + symbol.value, symbol.size, symbol.name, name))
                        contents += body[symbol.value:symbol.value + symbol.size]
    for line in sorted(unknown)[:20]:
        print("unknown:", line)

    # Only write the list if it changed, because everything has to be compiled again then.
    listing = "".join(f"{n} {f['file']} {'shared' if f['shared'] else 'local'} {f['name']}\n" for n, f in enumerate(functions))
    if not (folder / "functions.txt").exists() or (folder / "functions.txt").read_text() != listing:
        (folder / "functions.txt").write_text(listing)
    (folder / "original.bin").write_bytes(code + contents)
    (folder / "original.json").write_text(json.dumps({
        "code": len(code), "smallData": SMALL_DATA, "functions": functions, "fill": fill, "constants": constants}))
    own_code = sum(f["file"] != "-" for f in functions)
    print(f"{own_code:,} functions in {len(units)} files, {len(functions) - own_code} from the port, "
          f"{len(code):,} bytes of code, {len(contents):,} bytes of constants, {len(fill):,} places to fill in")


if __name__ == "__main__":
    main()
