#!/usr/bin/env python3
"""Check that edits made for the port leave the original compiler's output unchanged.

Compiles every affected unit from the base revision and from the working tree with the
project's own Metrowerks compiler, then compares the code, data and relocations. It needs no
game files. Fetch the compiler first (a normal build does this too):

    python3 tools/download_tool.py compilers build/compilers --tag 20250812
    python3 tools/download_tool.py wibo build/tools/wibo --tag 1.0.0-beta.5
    python3 tools/download_tool.py sjiswrap build/tools/sjiswrap.exe --tag v1.2.2
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build/port/matching"
SHF_ALLOC = 2


def load_objects() -> dict[str, tuple[str, list[str]]]:
    """Return {source: (compiler version, flags)} from configure.py without running a build."""
    sys.path.insert(0, str(ROOT))
    text = (ROOT / "configure.py").read_text()
    text = text[: text.index('if args.mode == "configure":')]
    argv, sys.argv = sys.argv, ["configure.py"]
    try:
        scope: dict = {"__name__": "configure", "__file__": str(ROOT / "configure.py")}
        exec(compile(text, "configure.py", "exec"), scope)
    finally:
        sys.argv = argv
    objects = {}
    for library in scope["config"].libs:
        for unit in library["objects"]:
            options = unit.options
            flags = list(options["cflags"] or library["cflags"]) + list(options["extra_cflags"])
            language = "-lang=c++" if Path(unit.name).suffix in (".cpp", ".cp", ".cc") else "-lang=c"
            if not any(flag.startswith("-lang") for flag in flags):
                flags.insert(0, language)
            objects[f"src/{unit.name}"] = (options["mw_version"] or library["mw_version"], flags)
    return objects


def sections(path: Path) -> dict[str, tuple[bytes, list[tuple]]]:
    """Map each loaded section to its bytes and its relocations by symbol."""
    data = path.read_bytes()
    table, entry, count, names = struct.unpack_from(">I10xHHH", data, 0x20)
    headers = [struct.unpack_from(">10I", data, table + n * entry) for n in range(count)]

    def text(section: int, offset: int) -> str:
        start = headers[section][4] + offset
        return data[start : data.index(b"\0", start)].decode("latin-1")

    def content(header: tuple) -> bytes:
        return b"" if header[1] == 8 else data[header[4] : header[4] + header[5]]

    result = {}
    for index, header in enumerate(headers):
        if header[2] & SHF_ALLOC:
            result[index] = [f"{text(names, header[0])}#{index}", content(header) + str(header[5]).encode(), []]
    for header in headers:
        if header[1] != 4 or header[7] not in result:
            continue
        symbols = headers[header[6]]
        for at in range(header[4], header[4] + header[5], 12):
            offset, info, addend = struct.unpack_from(">IIi", data, at)
            name, value, _, _, _, section = struct.unpack_from(">IIIBBH", data, symbols[4] + (info >> 8) * 16)
            label = text(symbols[6], name)
            # Compiler-generated names carry a counter that moves with unrelated declarations.
            target = (section, value) if label.startswith("@") or not label else label
            result[header[7]][2].append((offset, info & 0xFF, target, addend))
    return {name: (body, relocations) for name, body, relocations in result.values()}


def compile_unit(tree: Path, source: str, version: str, flags: list[str], output: Path) -> str | None:
    output.parent.mkdir(parents=True, exist_ok=True)
    generated = ROOT / "build/port/generated"
    text = " ".join(flags).replace("-i build/GYQE01/include", f"-i {os.path.relpath(generated, tree)}")
    command = [str(ROOT / "build/tools/wibo"), str(ROOT / "build/tools/sjiswrap.exe"),
               str(ROOT / f"build/compilers/{'/'.join(version.split('/'))}/mwcceppc.exe"), *text.split(),
               "-c", source, "-o", str(output)]
    done = subprocess.run(command, cwd=tree, capture_output=True, text=True)
    return None if done.returncode == 0 and output.exists() else (done.stdout + done.stderr).strip()


def includes(tree: Path, source: str) -> set[str]:
    """Files a unit includes, directly or not. The compiler ignores case, so this does too."""
    index = getattr(includes, "index", None)
    if index is None:
        index = {}
        for path in (tree / "include").rglob("*"):
            index[str(path.relative_to(tree / "include")).lower()] = str(path.relative_to(tree))
        includes.index = index
    found, queue = set(), [source]
    while queue:
        current = queue.pop()
        path = tree / current
        if current in found or not path.is_file():
            continue
        found.add(current)
        for name in re.findall(r'^\s*#\s*include\s*["<]([^">]+)[">]', path.read_text(errors="replace"), re.M):
            for candidate in (index.get(name.lower()), index.get("stl/" + name.lower()),
                              os.path.normpath(os.path.join(os.path.dirname(current), name))):
                if candidate:
                    queue.append(candidate)
    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--base", default="origin/main", help="revision to compare with")
    parser.add_argument("--all", action="store_true", help="check every unit, not only affected ones")
    arguments = parser.parse_args()

    def git(*command: str) -> str:
        return subprocess.run(["git", *command], cwd=ROOT, check=True, capture_output=True, text=True).stdout

    base = git("merge-base", "HEAD", arguments.base).strip()
    changed = set(git("diff", "--name-only", base, "--", "src", "include").split())
    objects = {source: unit for source, unit in load_objects().items() if not source.endswith(".s")}
    affected = sorted(s for s in objects if arguments.all or includes(ROOT, s) & changed)
    if not affected:
        print("no unit is affected")
        return

    tree = WORK / "base"
    shutil.rmtree(tree, ignore_errors=True)
    tree.mkdir(parents=True)
    archive = subprocess.run(["git", "archive", base, "src", "include"], cwd=ROOT, check=True, capture_output=True)
    subprocess.run(["tar", "x", "-C", str(tree)], input=archive.stdout, check=True)
    tables = ROOT / "build/port/generated/musyx_tables.inc"
    tables.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, str(ROOT / "tools/musyx_tables.py"), str(tables)], check=True)

    def check(source: str) -> str | None:
        version, flags = objects[source]
        before, after = (WORK / side / Path(source).with_suffix(".o") for side in ("old", "new"))
        for folder, output in ((tree, before), (ROOT, after)):
            error = compile_unit(folder, source, version, flags, output)
            if error:
                return f"{source}: does not compile in {folder}\n{error}"
        old, new = sections(before), sections(after)
        different = [name for name in old.keys() | new.keys() if old.get(name) != new.get(name)]
        return f"{source}: {', '.join(sorted(different))} changed" if different else None

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        problems = [problem for problem in pool.map(check, affected) if problem]
    print("\n".join(problems))
    print(f"{len(affected) - len(problems)} of {len(affected)} affected units are unchanged")
    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
