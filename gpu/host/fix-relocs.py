#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

"""Takes out of x86-64 Windows programs the relocations GNU ld should not have written.

  fix-relocs.py PROGRAM.exe...

Binutils 2.41.90 (Ubuntu 24.04's) lists the offsets of thread-local variables, which rustc's code
has, as 32-bit addresses to change when the program is loaded elsewhere than at its preferred
address. Windows does load it elsewhere, and each such variable is then looked for somewhere wrong.
A 64-bit program above 4 GiB has no 32-bit address, so all of them go: they become padding.
"""
import struct
import sys

HIGHLOW, DIR64 = 3, 10


def fix(path):
    data = bytearray(open(path, "rb").read())
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections, = struct.unpack_from("<H", data, pe + 6)
    optional_size, = struct.unpack_from("<H", data, pe + 20)
    optional = pe + 24
    if data[pe:pe + 4] != b"PE\0\0" or struct.unpack_from("<H", data, optional)[0] != 0x20B:
        sys.exit(f"{path}: not a 64-bit Windows program")
    address, size = struct.unpack_from("<II", data, optional + 112 + 5 * 8)
    for i in range(sections):
        length, start, _, raw = struct.unpack_from("<IIII", data, optional + optional_size + 40 * i + 8)
        if start <= address < start + length:
            at = raw + address - start
            break
    else:
        sys.exit(f"{path}: no relocations")
    end, gone, kept = at + size, 0, 0
    while at + 8 <= end:
        _, block = struct.unpack_from("<II", data, at)
        if block < 8:
            break
        for entry in range(at + 8, at + block, 2):
            kind = struct.unpack_from("<H", data, entry)[0] >> 12
            if kind == HIGHLOW:
                struct.pack_into("<H", data, entry, 0)
                gone += 1
            elif kind == DIR64:
                kept += 1
            elif kind:
                sys.exit(f"{path}: a relocation of kind {kind}")
        at += block
    if gone:
        open(path, "wb").write(data)
    print(f"{path}: {gone} wrong relocations taken out, {kept} kept")


for name in sys.argv[1:]:
    fix(name)
