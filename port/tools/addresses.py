#!/usr/bin/env python3
"""List where the console kept each variable of the game, for the compiler pass and the platform code.

Some of the game's code reads past the end of a variable into the next one. The port keeps every
variable of the main program at its console address, and the variables of the three modules, which
the console loaded wherever there was room, in their original order behind it. The addresses come
from the decomp's symbol tables. See port/README.md#memory.
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass
from pathlib import Path

CONFIG = Path("config/GYQE01")
MODULES = ("challenge", "menus", "game")  # in the order of their numbers on the disc
CODE = (".init", ".text", "extab", "extabindex")
BSS = (".bss", ".sbss", ".sbss2")
# Static variables that the sources name differently from the symbol list: name, size. A name with a
# number belongs to a function, see ConsoleAddresses in the compiler pass.
RENAMED = {
    0x80111670: [("edges", 0x18)],
    0x80111688: [("faces", 0x18)],
    0x801116A0: [("flipY", 0x30)],
    0x801116D0: [("flipX", 0x30)],
    0x801123F8: [("kf$1", 0x1A)],
    0x80112840: [("toneup_tab", 0x200)],
    0x80112A40: [("tonedown_tab", 0x200)],
    0x80114E38: [("musyx_vol_tab", 0x204), ("pan_tab", 0x10), ("pan_tab_dpl2", 0x10)],
    0x80115060: [("dirtyMask$1", 0x10)],
    0x80115070: [("dirtyMask$2", 0x10)],
    0x801177C0: [("lens$1", 0x20)],
}


@dataclass
class Variable:
    address: int
    size: int
    file: str
    local: bool  # known only inside its source file
    name: str
    room: int = 0  # up to the next variable


def read_symbols(module: str) -> list[tuple[str, str, int, int, bool]]:
    """Return (name, section, address, size, local) of each variable, sorted by address."""
    path = CONFIG / ("" if module == "main" else module) / "symbols.txt"
    found = []
    for line in path.read_text().splitlines():
        match = re.match(r"(\S+) = ([\w.]+):0x([0-9A-F]+); // (.*)", line)
        if match and match[2] not in CODE and "type:object" in match[4]:
            size, address = re.search(r"size:0x([0-9A-F]+)", match[4]), int(match[3], 16)
            names = RENAMED.get(address) if module == "main" else None
            for name, length in names or [(match[1], int(size[1], 16) if size else 0)]:
                found.append((name, match[2], address, length, names is not None or "scope:local" in match[4]))
                address += length
    return sorted(found, key=lambda symbol: symbol[2])


def read_files(module: str) -> dict[str, list[tuple[int, int, str]]]:
    """Return {section: [(start, end, source file)]}."""
    path = CONFIG / ("" if module == "main" else module) / "splits.txt"
    files: dict[str, list[tuple[int, int, str]]] = {}
    current = ""
    for line in path.read_text().splitlines():
        if line and not line[0].isspace():
            current = line.rstrip(":")
        elif match := re.match(r"\s+(\S+)\s+start:0x([0-9A-F]+) end:0x([0-9A-F]+)", line):
            files.setdefault(match[1], []).append((int(match[2], 16), int(match[3], 16), current))
    return files


def place_sections() -> dict[str, dict[str, tuple[int, int, int]]]:
    """Return {module: {section: (base, start, end)}}. The base belongs to the addresses in the tables."""
    places: dict[str, dict[str, tuple[int, int, int]]] = {}
    last = 0
    for module in ("main", *MODULES):
        places[module] = {}
        sections: dict[str, tuple[int, int]] = {}
        for _, section, address, size, _ in read_symbols(module):
            start, end = sections.get(section, (address, address))
            sections[section] = min(start, address), max(end, address + size)
        for section, parts in read_files(module).items():
            if section in sections:
                start, end = sections[section]
                sections[section] = min(start, *(p[0] for p in parts)), max(end, *(p[1] for p in parts))
        # A module's sections all start at 0. Data comes first, because loading a module resets it.
        for section in sorted(sections, key=lambda s: (s in BSS, sections[s][0])):
            start, end = sections[section]
            base = -0x80000000 if module == "main" else (last + 31 & ~31) - start
            last = max(last, base + end)
            places[module][section] = base, base + start, base + end
    return places


def layout() -> tuple[list[Variable], dict[str, dict[str, tuple[int, int]]]]:
    """Return all variables, and for each module the ranges of its "data" and its "bss"."""
    variables: list[Variable] = []
    ranges: dict[str, dict[str, tuple[int, int]]] = {}
    end = 0
    for module, sections in place_sections().items():
        symbols, files = read_symbols(module), read_files(module)
        ranges[module] = {}
        for section, (base, start, stop) in sections.items():
            end = max(end, stop)
            kind = "bss" if section in BSS else "data"
            low, high = ranges[module].get(kind, (start, stop))
            ranges[module][kind] = min(low, start), max(high, stop)
            for name, _, address, size, local in (s for s in symbols if s[1] == section):
                file = next((f for a, b, f in files.get(section, []) if a <= address < b), "-")
                variables.append(Variable(base + address, size, f"src/{file}", local, name))
    variables.sort(key=lambda v: v.address)
    for variable, following in zip(variables, variables[1:] + [Variable(end, 0, "", False, "")]):
        variable.room = following.address - variable.address
    return variables, ranges


def main() -> None:
    listing, header = map(Path, sys.argv[1:])
    variables, ranges = layout()
    listing.write_text("".join(f"{v.address:x} {v.size:x} {v.room:x} {v.file} {'local' if v.local else 'global'} {v.name}\n"
                               for v in variables))
    lines = ["// Generated by port/tools/addresses.py: where the game's variables are in guest memory."]
    for module, kinds in ranges.items():
        for kind, (start, end) in kinds.items():
            lines.append(f"#define {module.upper()}_{kind.upper()}_START {start:#010x}")
            lines.append(f"#define {module.upper()}_{kind.upper()}_END {end:#010x}")
    lines.append(f"#define FIXED_START {min(r[0] for k in ranges.values() for r in k.values()):#010x}")
    lines.append(f"#define FIXED_END {max(r[1] for k in ranges.values() for r in k.values()):#010x}")
    header.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
