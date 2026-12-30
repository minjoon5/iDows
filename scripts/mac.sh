#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# macOS 27.2.1 in place of iOS, as an experiment: beside iOS, in work/mac, and one of the two at a time.
#   scripts/mac.sh setup            downloads and unpacks it (14 GB to download, 48 GB of disk while it does)
#   scripts/mac.sh [options]        boots it (scripts/boot.sh's, of ikernel)
#   scripts/mac.sh stop | status | watch
# It takes the GPU path (scripts/setup-gpu.sh): macOS shows nothing without a Metal device. Apple's
# license for macOS is for computers of Apple's make: whether this use is allowed is yours to know.
set -e
cd "$(dirname "$0")/.."
IOS=${IDOWS_LOCAL_DIR:-$PWD/work/local}
export IDOWS_LOCAL_DIR="${IDOWS_MAC_DIR:-$PWD/work/mac}"
if [ "$1" != setup ]; then
  # (both use the same ports and the same memory of Windows')
  case "$1" in
    stop|status|watch) ;;
    *) [ ! -e "$IOS/root" ] || IDOWS_LOCAL_DIR="$IOS" scripts/boot.sh stop ;;
  esac
  exec scripts/boot.sh "$@"
fi
. scripts/device.sh
scripts/build.sh
scripts/build-fwprep.sh
if [ -f "$D/root/.system-volume" ] && [ -f "$D/root/private/var/.data-volume" ]; then
  echo "macOS is there already ($D/root): scripts/mac.sh"
  exit
fi
if [ -d build/gpu/windows ] && [ ! -d build/gpu/bundle/mac/reims-graphics.bundle ]; then
  echo "the Metal driver here has none for macOS: update iDows first (scripts/update.sh), then run this again" >&2
  exit 1
fi
free=$(($(df -Pk "$D" | awk 'NR==2 {print $4}') / 1048576))
[ "$free" -ge 48 ] || { echo "$free GB of disk are free, and unpacking macOS needs 48" >&2; exit 1; }
# (WSL's disk grows on Windows' as it fills, and says nothing of what is free there)
if mountpoint -q /mnt/c 2>/dev/null; then
  free=$(($(df -Pk /mnt/c | awk 'NR==2 {print $4}') / 1048576))
  [ "$free" -ge 48 ] || { echo "$free GB are free on Windows' disk C:, and unpacking macOS needs 48" >&2; exit 1; }
fi
echo "== downloading macOS from Apple (14 GB)"
python3 docker/fetch-firmware.py --device MacBookAir10,1 --out "$D/dl"
echo "== unpacking it"
build/host/fwprep install -device MacBookAir10,1 -firmware "$D/dl" -root "$D/root" -ikernel build/x86_64/ikernel
echo "ready: scripts/mac.sh"
