#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs tests/bare on build/x86_64/ikernel: arm64 code of our own on a root with no firmware in it.
# Needs clang and lld. Arguments are ikernel's (--log trap).
set -e
cd "$(dirname "$0")/.."
OUT=build/bare
rm -rf "$OUT"
mkdir -p "$OUT/shm" "$OUT/files/root"
CC="clang --target=aarch64-linux-gnu -march=armv8.4-a+pauth -O2 -ffreestanding -fno-builtin -fno-stack-protector
  -fno-pic -nostdlib -static -fuse-ld=lld -Wl,-T,tests/bare/bare.ld -Wl,--build-id=none"
$CC -Wl,--defsym=BASE=0 tests/bare/dyld.S -o "$OUT/dyld.elf"
$CC -Wl,--defsym=BASE=0x100000000 tests/bare/bare.c -o "$OUT/bare.elf"
$CC -Wl,--defsym=BASE=0x180000000 tests/bare/platform.S -o "$OUT/platform.elf"
python3 tests/bare/mkroot.py "$OUT/files/root" "$OUT/dyld.elf" "$OUT/bare.elf" "$OUT/platform.elf"
timeout 100 build/x86_64/ikernel --root "$PWD/$OUT/files/root" --scratch "$PWD/$OUT/shm" "$@" /bin/bare
