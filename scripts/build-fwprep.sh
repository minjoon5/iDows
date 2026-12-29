#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds tools/fwprep (Go, with cgo for LZFSE and zlib), which prepares the firmware, as
# build/host/fwprep.
set -e
cd "$(dirname "$0")/.."
command -v go >/dev/null || { echo "build-fwprep.sh: needs Go (tools/fwprep/go.mod)" >&2; exit 1; }
# Keep the log and the new binary on the same filesystem as the final output.
# In particular, filtering warnings must not replace the build's exit status.
work=
trap 'if [ -n "$work" ]; then rm -rf "$work"; fi' EXIT
trap 'exit 1' HUP INT TERM
build() {
  target=$1
  shift
  out="build/$target"
  mkdir -p "$out"
  work=$(mktemp -d "$PWD/$out/.fwprep.XXXXXX")
  if (cd tools/fwprep && "$@" -o "$work/fwprep" .) >"$work/build.log" 2>&1; then
    grep -v -e "__packed" -e "cdefs.h" -e "^# github.com/blacktop/lzfse-cgo" "$work/build.log" || true
    if [ ! -s "$work/fwprep" ]; then
      echo "build-fwprep.sh: the $target build did not produce a binary" >&2
      exit 1
    fi
    if [ -d "$out/fwprep" ]; then
      echo "build-fwprep.sh: output path is a directory: $out/fwprep" >&2
      exit 1
    fi
    mv -f "$work/fwprep" "$out/fwprep"
    rm -rf "$work"
    work=
  else
    status=$?
    cat "$work/build.log" >&2
    echo "build-fwprep.sh: the $target build failed" >&2
    exit "$status"
  fi
}
build host env CGO_ENABLED=1 ./with-apfs.sh build -trimpath
