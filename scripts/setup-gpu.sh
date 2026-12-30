#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Has iOS draw with the PC's GPU, by Windows' Vulkan driver: after scripts/setup.sh, in WSL2.
#
#   scripts/setup-gpu.sh [reims-graphics.zip]
#
# The archive is the Metal driver that iOS loads, which only a Mac can build: the artifact
# "reims-graphics-..." of a run of the GitHub workflow "GPU bundle", or reims-graphics.tar.gz of a
# release. Without the argument it is the latest release's, or one among Windows' downloads if that is
# newer, and nothing changes where the last used is as new. The rest is built here: some minutes the
# first time, and about 8 GB of disk. scripts/boot.sh then uses it (and --sw goes without).
set -e
cd "$(dirname "$0")/.."
. scripts/root.sh
B=build/gpu/bundle/reims-graphics.bundle
RELEASE=https://github.com/minjoon5/iDows/releases/latest/download/reims-graphics.tar.gz
GOT=build/gpu/reims-graphics.tar.gz # downloaded from there
USED=build/gpu/bundle.used # as old as the archive that $B is from
ZIP=${1:-}
if [ -z "$ZIP" ]; then
  # (the downloads' folder may have been moved: Windows knows where)
  KEY='HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders'
  WIN=$(cd /mnt/c 2>/dev/null && powershell.exe -NoProfile -Command \
    "[Console]::OutputEncoding=[Text.Encoding]::UTF8; (Get-ItemProperty 'Registry::$KEY').'{374DE290-123F-4565-9164-39C4925E467B}'" \
    2>/dev/null | tr -d '\r' | head -n 1) || true
  DOWN=
  NEWEST=0
  [ -z "$WIN" ] || DOWN=$(wslpath -u "$WIN" 2>/dev/null) || true
  for dir in "$DOWN" /mnt/c/Users/*/Downloads; do
    [ -n "$dir" ] && [ -d "$dir" ] || continue
    # (a browser may have unpacked it: then the archive inside, in a folder or not)
    ONE=$(find "$dir" -maxdepth 2 -type f \( -name 'reims-graphics*.zip' -o -name 'reims-graphics*.tar.gz' \) \
      -size +0 -printf '%T@ %p\n' 2>/dev/null | sort -n | tail -n 1)
    [ -n "$ONE" ] && [ "${ONE%%.*}" -gt "$NEWEST" ] || continue
    NEWEST=${ONE%%.*}
    ZIP=${ONE#* }
  done
  # (the time of the release's file is kept as the archive's own)
  mkdir -p build/gpu
  if python3 -I - "$RELEASE" $GOT.new <<'PY'
import email.utils, os, sys, urllib.request
try:
    with urllib.request.urlopen(sys.argv[1], timeout=60) as r:
        data, made = r.read(), r.headers["Last-Modified"]
except OSError as e:
    sys.exit("%s: %s" % (sys.argv[1], e))
open(sys.argv[2], "wb").write(data)
if made:
    at = email.utils.parsedate_to_datetime(made).timestamp()
    os.utime(sys.argv[2], (at, at))
PY
  then
    if cmp -s $GOT.new $GOT; then rm $GOT.new; else mv $GOT.new $GOT; fi
  fi
  if [ -f $GOT ] && { [ -z "$ZIP" ] || [ $GOT -nt "$ZIP" ]; }; then ZIP=$GOT; fi
  if [ -f $B/reims-graphics ] && [ -n "$ZIP" ] && [ -f $USED ] && [ ! "$ZIP" -nt $USED ]; then ZIP=; fi
  if [ ! -f $B/reims-graphics ] && [ -z "$ZIP" ]; then
    echo "download reims-graphics.tar.gz from the project's releases, and give its path" >&2
    exit 1
  fi
fi

PACKAGES="git cmake g++ g++-mingw-w64-x86-64-posix rustup python3"
if ! dpkg -s $PACKAGES >/dev/null 2>&1; then
  as_root apt-get update
  as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y $PACKAGES
fi

if [ -n "$ZIP" ]; then
  echo "== the Metal driver: $ZIP"
  rm -rf build/gpu/bundle
  mkdir -p build/gpu/bundle
  python3 -I - "$ZIP" build/gpu/bundle <<'PY'
import io, sys, tarfile, zipfile
path = sys.argv[1]
if path.endswith(".zip"):
    data = zipfile.ZipFile(path).read("reims-graphics.tar.gz")
else:
    data = open(path, "rb").read()
tarfile.open(fileobj=io.BytesIO(data)).extractall(sys.argv[2], filter="data")
PY
  [ -f $B/reims-graphics ] || { echo "$ZIP holds no driver" >&2; exit 1; }
  touch -r "$ZIP" $USED
fi

echo "== the sources"
scripts/gpu-sources.sh reims-vgpu metal2vulkan
echo "== building"
scripts/build-gpu.sh windows
scripts/build.sh
echo "ready: scripts/boot.sh"
