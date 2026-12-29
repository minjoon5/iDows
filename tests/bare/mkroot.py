#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""A guest root with nothing of Apple's in it, for tests/bare: a shared cache of one empty page, a
dynamic linker that only jumps to the program, and the program, each made of an ELF file.

    mkroot.py ROOT DYLD.elf PROGRAM.elf
"""
import os
import struct
import sys

PAGE = 0x4000


def macho(elf, filetype):
    """The Mach-O of a static arm64 ELF file: its loadable segments after a page of header."""
    entry, phoff = struct.unpack_from("<QQ", elf, 24)
    phnum = struct.unpack_from("<H", elf, 56)[0]
    segments = []
    for i in range(phnum):
        kind, flags, off, va, _, filesz, memsz, _ = struct.unpack_from("<IIQQQQQQ", elf, phoff + 56 * i)
        if kind == 1 and memsz:
            segments.append((va, memsz, elf[off:off + filesz], (flags & 4) >> 2 | flags & 2 | (flags & 1) << 2))
    segments.sort()
    first = segments[0][0]
    assert first % PAGE == 0, "the first segment leaves no page for the header"
    commands, body, at = [], b"", PAGE
    for n, (va, memsz, data, prot) in enumerate([(first - PAGE, PAGE, None, 1)] + segments):
        name = (b"__HEADER" if n == 0 else b"__SEG%d" % n).ljust(16, b"\0")
        size = (memsz + PAGE - 1) & -PAGE
        fileoff, filesize = (0, PAGE) if data is None else (at, len(data))
        commands.append(struct.pack("<II16sQQQQIIII", 0x19, 72, name, va, size, fileoff, filesize, 7, prot, 0, 0))
        if data:
            data = data.ljust((len(data) + PAGE - 1) & -PAGE, b"\0")
            body += data
            at += len(data)
    state = [0] * 32 + [entry, 0]
    commands.append(struct.pack("<IIII34Q", 0x5, 16 + 34 * 8, 6, 68, *state))
    commands.append(struct.pack("<IIIIII", 0x32, 24, 2, 0x1B0201, 0x1B0201, 0))  # iOS
    cmds = b"".join(commands)
    head = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, filetype, len(commands), len(cmds), 0x1, 0)
    return (head + cmds).ljust(PAGE, b"\0") + body


def cache():
    base = 0x180000000
    head = bytearray(PAGE)
    head[0:16] = b"dyld_v1  arm64e\0"
    struct.pack_into("<II", head, 0x10, 0x200, 1)
    struct.pack_into("<Q", head, 0xE8, PAGE)
    struct.pack_into("<QQQII", head, 0x200, base, PAGE, 0, 5, 5)
    return bytes(head)


def put(root, path, data):
    path = root + path
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    os.chmod(path, 0o755)


def main(root, dyld, program):
    put(root, "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e", cache())
    put(root, "/usr/lib/dyld", macho(open(dyld, "rb").read(), 7))
    put(root, "/bin/bare", macho(open(program, "rb").read(), 2))
    os.makedirs(root + "/private/tmp", exist_ok=True)
    os.makedirs(root + "/private/var/tmp", exist_ok=True)


main(*sys.argv[1:])
