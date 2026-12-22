#!/usr/bin/env python3
"""Check that the game's files agree about the functions and variables they share.

A console function finds its parameters in registers, so a caller may pass too many or ignore a
result. WebAssembly functions have one exact type. The linker reports differences only for
functions that it has not already copied into their callers. The linker also knows nothing about
the game's variables, because they have numbers for addresses. The compiler pass writes what each
file knows next to its object file, and this tool compares it.
"""

from __future__ import annotations

import sys
from collections import defaultdict
from pathlib import Path

VARIABLE = "variable"  # stands in place of a function's type


def differences(files: dict[str, str]) -> list[str]:
    """Takes the text of each file's list and returns one message for each problem."""
    known: dict[str, dict[str, list[tuple[str, str]]]] = defaultdict(lambda: defaultdict(list))
    for path, text in files.items():
        for line in text.splitlines():
            role, name, signature = line.split(" ", 2)
            known[name][signature].append((role, path))
    messages = []
    for name, signatures in sorted(known.items()):
        if len(signatures) > 1:
            lines = [f"{name} has {len(signatures)} different types:"]
            for signature, places in signatures.items():
                role, path = min(places)  # the definition comes first
                more = f" and {len(places) - 1} more" if len(places) > 1 else ""
                lines.append(f"    {signature:<40} {'defined in' if role == 'defines' else 'used in'} {path}{more}")
            messages.append("\n".join(lines))
        elif VARIABLE in signatures:
            places = signatures[VARIABLE]
            defined = [path for role, path in places if role == "defines"]
            if not defined:
                messages.append(f"undefined variable: {name}, used in {places[0][1]}")
            elif len(defined) > 1:
                messages.append(f"variable {name} is defined in {' and '.join(defined)}")
    return messages


def main() -> None:
    listing, folder, stamp = map(Path, sys.argv[1:])
    objects = [Path(name) for name in listing.read_text().split()]
    lists = [(path, path.with_name(path.name + ".types")) for path in objects]
    messages = differences({str(path.relative_to(folder).with_suffix(".c")): types.read_text() for path, types in lists})
    if messages:
        sys.exit("\n".join(messages) + "\nCorrect the declarations, or see LOOSE_CALLS in port/sources.py.")
    stamp.touch()


if __name__ == "__main__":
    main()
