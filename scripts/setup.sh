#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Makes a fresh checkout ready for scripts/boot.sh, on Ubuntu 24.04 (WSL2's included): installs the
# packages it needs (as root), builds, downloads iOS's firmware from Apple and unpacks it into
# work/local/root (or IDROID_LOCAL_DIR's). Needs about 45 GB of free disk, and keeps 25 of it.
# Run again after an interruption, it goes on with what is missing.
set -e
cd "$(dirname "$0")/.."
. scripts/root.sh
. scripts/device.sh
case "$PWD/" in
  /mnt/[a-z]/*) echo "Keep the checkout in Linux's own file system (such as ~/iDows), not under /mnt" >&2; exit 1 ;;
esac
grep -qw avx2 /proc/cpuinfo || { echo "This processor has no AVX2" >&2; exit 1; }

PACKAGES="git cmake ninja-build g++ libboost-dev zlib1g-dev golang-go python3 python3-pil"
if ! dpkg -s $PACKAGES >/dev/null 2>&1; then
  as_root apt-get update
  as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y $PACKAGES
fi

echo "== building"
scripts/build.sh
scripts/build-fwprep.sh

if [ ! -f "$D/root/.system-volume" ] || [ ! -f "$D/root/private/var/.data-volume" ]; then
  free=$(($(df -Pk "$D" | awk 'NR==2 {print $4}') / 1048576))
  [ "$free" -ge 36 ] || { echo "$free GB of disk are free, and unpacking the firmware needs 36" >&2; exit 1; }
  echo "== downloading the firmware from Apple (11 GB)"
  python3 docker/fetch-firmware.py --device iPhone14,7 --out work/fw/dl
  echo "== unpacking it"
  build/host/fwprep install -firmware work/fw/dl -root "$D/root" -ikernel build/x86_64/ikernel
fi
echo "ready: scripts/boot.sh"
