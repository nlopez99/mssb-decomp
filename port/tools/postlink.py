#!/usr/bin/env python3
"""Move guest static data to its reversed host address after linking.

The linker lays out guest data as if memory were ordinary: ascending bytes, with pointers in
little-endian order. Guest code expects big-endian pointers in reversed memory. This tool swaps
the pointers, reverses each guest segment and drops the zero runs, which the module does not
need to carry. Segments named after an address go there, wherever the linker put them. The input
must be linked with --emit-relocs. See port/README.md#memory.
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

GUEST_SEGMENT = ".data_guest"  # its place in the linker's memory is its guest address
FIXED_PREFIX = "guest_at_"  # the guest address follows
# Relocations that store a guest address or a function pointer in data.
R_WASM_TABLE_INDEX_I32 = 2
R_WASM_MEMORY_ADDR_I32 = 5
RELOCATIONS_WITH_ADDEND = {3, 4, 5, 8, 9, 11, 14, 15, 16, 17, 21, 22, 23, 25}
# A new segment costs about eight bytes, so shorter zero runs stay in place.
MINIMUM_GAP = 16


class PostlinkError(Exception):
    pass


def layout_constants(addresses: Path) -> dict[str, int]:
    """Read the memory layout from the headers that the port's code uses."""
    text = (Path(__file__).resolve().parent.parent / "include/guest_layout.h").read_text() + addresses.read_text()
    found = {name: int(value, 16) for name, value in re.findall(r"#define (\w+) (0x[0-9A-Fa-f]+)", text)}
    return {"mask": found["GUEST_SPACE"] - 1, "reach": found["GUEST_REACH"], "arena": found["GUEST_ARENA_SIZE"],
            "fixed_start": found["FIXED_START"], "fixed_end": found["FIXED_END"]}


def read_uleb(data: bytes, at: int) -> tuple[int, int]:
    result = shift = 0
    while True:
        byte = data[at]
        at += 1
        result |= (byte & 0x7F) << shift
        if byte < 0x80:
            return result, at
        shift += 7


def read_sleb(data: bytes, at: int) -> tuple[int, int]:
    result = shift = 0
    while True:
        byte = data[at]
        at += 1
        result |= (byte & 0x7F) << shift
        shift += 7
        if byte < 0x80:
            return result - (1 << shift) if byte & 0x40 else result, at


def uleb(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def sleb(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        done = (value == 0 and not byte & 0x40) or (value == -1 and byte & 0x40)
        out.append(byte | (0 if done else 0x80))
        if done:
            return bytes(out)


@dataclass
class Segment:
    address: int
    data: bytearray
    offset: int  # where the payload starts in the data section, for relocations
    name: str = ""

    def is_guest(self) -> bool:
        return self.name == GUEST_SEGMENT or self.name.startswith(FIXED_PREFIX)


@dataclass
class Module:
    sections: list[tuple[int, str, bytes]] = field(default_factory=list)

    @classmethod
    def parse(cls, image: bytes) -> "Module":
        if image[:8] != b"\0asm\x01\0\0\0":
            raise PostlinkError("not a WebAssembly module")
        module, at = cls(), 8
        while at < len(image):
            kind = image[at]
            size, at = read_uleb(image, at + 1)
            body, name = image[at : at + size], ""
            if kind == 0:
                length, start = read_uleb(body, 0)
                name = body[start : start + length].decode()
                body = body[start + length :]
            module.sections.append((kind, name, body))
            at += size
        return module

    def body(self, kind: int, name: str = "") -> bytes | None:
        return next((body for k, n, body in self.sections if (k, n) == (kind, name)), None)

    def encode(self) -> bytes:
        out = [b"\0asm\x01\0\0\0"]
        for kind, name, body in self.sections:
            if kind == 0:
                body = uleb(len(name.encode())) + name.encode() + body
            out += [bytes([kind]), uleb(len(body)), body]
        return b"".join(out)


def parse_segments(data: bytes) -> list[Segment]:
    count, at = read_uleb(data, 0)
    segments = []
    for _ in range(count):
        flags, at = read_uleb(data, at)
        if flags != 0 or data[at] != 0x41:
            raise PostlinkError("expected active data segments with constant addresses")
        address, at = read_sleb(data, at + 1)
        if data[at] != 0x0B:
            raise PostlinkError("unsupported data segment address")
        size, at = read_uleb(data, at + 1)
        segments.append(Segment(address, bytearray(data[at : at + size]), at))
        at += size
    return segments


def name_segments(linking: bytes, segments: list[Segment]) -> None:
    _, at = read_uleb(linking, 0)
    while at < len(linking):
        kind = linking[at]
        size, at = read_uleb(linking, at + 1)
        end = at + size
        if kind == 5:
            count, at = read_uleb(linking, at)
            if count != len(segments):
                raise PostlinkError("segment names do not match the data section")
            for segment in segments:
                length, at = read_uleb(linking, at)
                segment.name = linking[at : at + length].decode()
                at += length
                _, at = read_uleb(linking, at)
                _, at = read_uleb(linking, at)
        at = end


def swap_pointers(relocations: bytes, segments: list[Segment]) -> int:
    _, at = read_uleb(relocations, 0)
    count, at = read_uleb(relocations, at)
    swapped = 0
    ordered = sorted(segments, key=lambda s: s.offset)
    current = 0
    entries = []
    for _ in range(count):
        kind, at = read_uleb(relocations, at)
        offset, at = read_uleb(relocations, at)
        _, at = read_uleb(relocations, at)
        if kind in RELOCATIONS_WITH_ADDEND:
            _, at = read_sleb(relocations, at)
        entries.append((offset, kind))
    for offset, kind in sorted(entries):
        while offset >= ordered[current].offset + len(ordered[current].data):
            current += 1
        segment = ordered[current]
        if not segment.is_guest():
            continue
        if kind not in (R_WASM_TABLE_INDEX_I32, R_WASM_MEMORY_ADDR_I32):
            raise PostlinkError(f"unsupported relocation {kind} in {segment.name}")
        start = offset - segment.offset
        segment.data[start : start + 4] = segment.data[start : start + 4][::-1]
        swapped += 1
    return swapped


def without_zero_runs(address: int, data: bytes) -> list[tuple[int, bytes]]:
    pieces, at = [], 0
    for gap in re.finditer(rb"\0{%d,}" % MINIMUM_GAP, data):
        if gap.start() > at:
            pieces.append((address + at, data[at : gap.start()]))
        at = gap.end()
    if at < len(data):
        pieces.append((address + at, data[at:]))
    return pieces


def without_segment_names(names: bytes) -> bytes:
    """Keep only the names of functions, which profilers and error messages show."""
    kept, at = [], 0
    while at < len(names):
        size, start = read_uleb(names, at + 1)
        if names[at] == 1:
            kept.append(names[at : start + size])
        at = start + size
    return b"".join(kept)


def heap_base(module: Module) -> int:
    """The end of all data that the linker placed, from the exported global __heap_base."""
    exports, globals_ = module.body(7), module.body(6)
    count, at = read_uleb(exports, 0)
    for _ in range(count):
        length, at = read_uleb(exports, at)
        name, kind = exports[at : at + length], exports[at + length]
        index, at = read_uleb(exports, at + length + 1)
        if name == b"__heap_base" and kind == 3:
            break
    else:
        raise PostlinkError("link with --export=__heap_base")
    _, at = read_uleb(globals_, 0)
    for _ in range(index + 1):
        if globals_[at + 2] != 0x41:
            raise PostlinkError("unsupported global before __heap_base")
        value, at = read_sleb(globals_, at + 3)
        at += 1
    return value


def postlink(image: bytes, layout: dict[str, int]) -> tuple[bytes, dict[str, int]]:
    module = Module.parse(image)
    data, linking = module.body(11), module.body(0, "linking")
    if linking is None:
        raise PostlinkError("link with --emit-relocs")
    segments = parse_segments(data) if data else []
    name_segments(linking, segments)
    relocations = module.body(0, "reloc.DATA")
    swapped = swap_pointers(relocations, segments) if relocations else 0

    pieces: list[tuple[int, bytes]] = []
    guest = bytearray(layout["fixed_end"])
    for segment in segments:
        if not segment.is_guest():
            pieces += without_zero_runs(segment.address, bytes(segment.data))
            continue
        address, size = segment.address, len(segment.data)
        if segment.name.startswith(FIXED_PREFIX):
            address = int(segment.name.removeprefix(FIXED_PREFIX), 16)
        elif address + size > layout["fixed_start"]:
            raise PostlinkError(f"{address + size - layout['fixed_start']:,} bytes too much data for the space before "
                                "the game's variables")
        guest[address : address + size] = segment.data
    pieces += without_zero_runs(layout["mask"] + layout["reach"] + 1 - len(guest), bytes(guest[::-1]))
    host_end = heap_base(module)
    free = layout["mask"] - (layout["fixed_end"] + 31 & ~31) - layout["arena"] + layout["reach"] - host_end
    if free < 0:
        raise PostlinkError(f"static data and the game's heaps are {-free:,} bytes too large for the memory")
    pieces.sort()
    encoded = uleb(len(pieces)) + b"".join(
        b"\0\x41" + sleb(address) + b"\x0b" + uleb(len(payload)) + payload for address, payload in pieces
    )

    kept = []
    for kind, name, body in module.sections:
        if kind == 0 and (name == "linking" or name.startswith("reloc.")):
            continue
        if kind == 0 and name == "name":
            body = without_segment_names(body)
        if kind == 12:
            body = uleb(len(pieces))
        kept.append((kind, name, encoded if kind == 11 else body))
    module.sections = kept
    summary = {"pointers": swapped, "free": free, "segments": len(pieces),
               "data": sum(len(payload) for _, payload in pieces)}
    return module.encode(), summary


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("addresses", type=Path, help="guest_addresses.h from port/tools/addresses.py")
    arguments = parser.parse_args()
    try:
        image, summary = postlink(arguments.input.read_bytes(), layout_constants(arguments.addresses))
    except PostlinkError as error:
        sys.exit(f"{arguments.input}: {error}")
    arguments.output.write_bytes(image)
    print("{output}: {data:,} bytes of data in {segments} segments, {pointers:,} pointers, "
          "{free:,} bytes of memory unused".format(
        output=arguments.output.name, **summary))


if __name__ == "__main__":
    main()
