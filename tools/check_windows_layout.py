#!/usr/bin/env python3
"""Compiles the Windows renderer for the Windows x64 target, from any build host.

    check_windows_layout.py [--clang PATH] [--list-dependencies FILE]

The Linux client build never defines _WIN32, so the Windows-only layout asserts in
include/maicord/render/d3d11/renderer.hpp (D3D11Renderer's size) are checked only by a Windows
compile. This runs the pinned LLVM clang with --target=x86_64-pc-windows-msvc, the include paths
of the compile contract (-nostdinc: include and include/maicord/sys/libc only) and the flags the
renderer needs, over the renderer sources that include the header (--fsyntax-only: no object or
system headers). A field added or removed without updating the assert fails here, before CI.

clang is found in MAICORD_LLVM_BIN, else in the pinned toolchain cache (tools/build.sh and
tools/build.cmd fetch it): MAICORD_TOOLCHAIN_CACHE or XDG_CACHE_HOME or ~/.cache on Linux,
%LOCALAPPDATA% on Windows; else PATH. --list-dependencies writes the headers the compiles read,
one repository-relative path per line, for tools/check_source_rules.py's depfile.

Exit status: nonzero when no clang is found or a source fails to compile.
"""

import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCES = (
    "src/render/d3d11/renderer_draw.cpp",
    "src/render/d3d11/renderer_layout.cpp",
    "src/render/d3d11/renderer_text.cpp",
    "src/render/d3d11/glyph_text.cpp",
)
FLAGS = (
    "--target=x86_64-pc-windows-msvc",
    "-std=c++23",
    "-nostdinc",
    "-I", "include",
    "-I", "include/maicord/sys/libc",
    "-fms-compatibility-version=19.52.37025",
    "-fms-extensions",
    "-fms-volatile",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-builtin-strlen",
    "-fno-builtin-wcslen",
    "-ffp-contract=off",
    "-march=haswell",
    "-mtune=generic",
    "-mno-avx2",
    "-maes",
    "-mno-fma",
)

dependencies = []


def toolchain_clang():
    """The clang driver of the pinned toolchain (or MAICORD_LLVM_BIN / PATH)."""
    tag = json.loads((ROOT / "tools" / "llvm_toolchain.json").read_text(encoding="utf-8"))["tag"]
    directories = []
    configured = os.environ.get("MAICORD_LLVM_BIN")
    if configured:
        directories.append(pathlib.Path(configured))
    if os.name == "nt":
        cache = os.environ.get("LOCALAPPDATA") or str(pathlib.Path.home() / "AppData" / "Local")
        directories.append(pathlib.Path(cache) / "MaiCord-toolchain" / tag / "bin")
    else:
        cache = os.environ.get("MAICORD_TOOLCHAIN_CACHE") or os.path.join(
            os.environ.get("XDG_CACHE_HOME") or str(pathlib.Path.home() / ".cache"), "maicord-toolchain")
        directories.append(pathlib.Path(cache) / tag / "bin")
    for directory in directories:
        for name in ("clang++", "clang.exe", "clang"):
            candidate = directory / name
            if candidate.is_file():
                return str(candidate)
    for name in ("clang++", "clang"):
        found = shutil.which(name)
        if found:
            return found
    return None


def depfile_entries(path):
    """The prerequisites of a clang -MD depfile, repository-relative."""
    text = path.read_text(encoding="utf-8").replace("\\\r\n", " ").replace("\\\n", " ")
    _, _, prerequisites = text.partition(":")
    entries, word, index = [], "", 0
    while index < len(prerequisites):
        character = prerequisites[index]
        if character == "\\" and index + 1 < len(prerequisites) and prerequisites[index + 1] in " \t#":
            # An escaped space or hash in a path; path separators stay as they are.
            word += prerequisites[index + 1]
            index += 2
            continue
        if character in " \t\r\n":
            if word:
                entries.append(word)
                word = ""
        else:
            word += character
        index += 1
    if word:
        entries.append(word)
    return [entry.replace("\\", "/") for entry in entries if (ROOT / entry).exists()]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang", type=pathlib.Path, help="the clang driver to run (default: the toolchain's)")
    parser.add_argument("--list-dependencies", type=pathlib.Path, help="write the headers the compiles read here")
    arguments = parser.parse_args(argv)
    clang = str(arguments.clang) if arguments.clang else toolchain_clang()
    if not clang:
        print("check_windows_layout: no clang found; set MAICORD_LLVM_BIN (or build once to fetch the toolchain)")
        return 1
    status = 0
    dependencies.clear()
    with tempfile.TemporaryDirectory() as scratch:
        for index, source in enumerate(SOURCES):
            depfile = pathlib.Path(scratch) / ("%d.d" % index)
            command = [clang, *FLAGS, "-fsyntax-only", "-MD", "-MF", str(depfile), source]
            result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if result.returncode:
                print("%s: %s" % (source, result.stdout.strip()))
                status = 1
                continue
            for entry in depfile_entries(depfile):
                if entry not in dependencies:
                    dependencies.append(entry)
    if status:
        return status
    if arguments.list_dependencies:
        arguments.list_dependencies.write_text("\n".join(dependencies) + "\n", encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
