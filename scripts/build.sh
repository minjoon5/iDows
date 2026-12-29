#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds ikernel for x86-64 Linux (WSL2) into build/x86_64, with the translator it links.
set -e
cd "$(dirname "$0")/.."
scripts/build-dynarmic.sh
cmake -S . -B build/x86_64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
cmake --build build/x86_64 "$@"
