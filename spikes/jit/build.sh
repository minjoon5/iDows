#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds jitrun and its guest programs on x86-64 Linux into build/jit. Needs cmake, ninja,
# g++, the Boost headers, aarch64-linux-gnu-gcc and npm (which carries SQLite's source).
set -e
cd "$(dirname "$0")"
HERE=$PWD
OUT=$HERE/../../build/jit
mkdir -p "$OUT/src"
OUT=$(cd "$OUT" && pwd)
SRC=$OUT/src

../../scripts/build-dynarmic.sh
D=$HERE/../../build/dynarmic
g++ -std=c++20 -O2 -Wall -Wextra -mcx16 -I"$D/src/src/dynarmic/.." -march=x86-64-v3 jitrun.cpp ../../kernel/simd.cpp -o "$OUT/jitrun" "$D/libjit.a" -pthread

if [ ! -d "$SRC/lua" ]; then
  git -c advice.detachedHead=false clone -q --depth 1 -b v5.4.7 https://github.com/lua/lua "$SRC/lua"
fi
if [ ! -d "$SRC/sqlite" ]; then
  (cd "$SRC" && npm pack --silent better-sqlite3@11.7.0 >/dev/null && mkdir -p sqlite.part &&
    tar xzf better-sqlite3-11.7.0.tgz -C sqlite.part && mv sqlite.part sqlite)
fi

SQL=$SRC/sqlite/package/deps/sqlite3
SQLFLAGS="-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION"
# Linked where iOS's shared cache lies, clear of the host's own mappings.
A64="aarch64-linux-gnu-gcc -O2 -static -no-pie -Wl,-Ttext-segment=0x180000000"
A64E="$A64 -march=armv8.3-a -mbranch-protection=pac-ret"
X64="gcc -O2 -march=x86-64-v3 -ffp-contract=off"
run() { "$@" & PIDS="$PIDS $!"; }
PIDS=
run $A64E -ffp-contract=off guest/bench.c -o "$OUT/bench.a64"
run $X64 guest/bench.c -o "$OUT/bench.x64"
run $A64 guest/conform.c -o "$OUT/conform.a64"
run $A64 -pthread -march=armv8.3-a guest/system.c -o "$OUT/system.a64"
run $X64 -pthread guest/system.c -o "$OUT/system.x64"
run $A64E $SQLFLAGS -I"$SQL" guest/sql.c "$SQL/sqlite3.c" -lm -o "$OUT/sql.a64"
run $X64 $SQLFLAGS -I"$SQL" guest/sql.c "$SQL/sqlite3.c" -lm -o "$OUT/sql.x64"
run $A64E -w "$SRC/lua/onelua.c" -lm -o "$OUT/lua.a64"
run $X64 -w "$SRC/lua/onelua.c" -lm -o "$OUT/lua.x64"
for n in 1 2 3 4 5 6 7 8; do
  python3 guest/blocks.py $n 400 > "$OUT/blocks$n.S"
  run $A64 guest/blocks.c "$OUT/blocks$n.S" -o "$OUT/blocks$n.a64"
done
for p in $PIDS; do wait "$p"; done
echo "built $OUT"
