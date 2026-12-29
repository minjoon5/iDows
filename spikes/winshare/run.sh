#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Whether Windows' Vulkan driver can use memory that Linux has in WSL2, in place, and what a wake
# between the two costs: what a GPU host on Windows needs. Run it in WSL; it asks for the password
# (packages, and mounting WSL's shared memory). It leaves nothing but the packages behind.
#
#   spikes/winshare/run.sh
set -eu
cd "$(dirname "$0")/../.."
OUT=build/winshare
CXX=x86_64-w64-mingw32-g++-posix
if ! command -v $CXX >/dev/null || [ ! -f /usr/include/vulkan/vulkan.h ]; then
  sudo apt-get update -q
  sudo apt-get install -y -q g++-mingw-w64-x86-64-posix libvulkan-dev
fi
mkdir -p $OUT/include
# (Vulkan's headers alone: the rest of /usr/include is Linux's)
rm -rf $OUT/include/vulkan $OUT/include/vk_video
cp -R /usr/include/vulkan /usr/include/vk_video $OUT/include/
g++ -std=c++20 -O2 -Wall -Wextra spikes/winshare/linux.cpp -o $OUT/linux &
$CXX -std=c++20 -O2 -Wall -Wextra -static -I $OUT/include spikes/winshare/windows.cpp -o $OUT/windows.exe -lws2_32
wait $!
[ "${1:-}" != build ] || exit 0
M=$(mktemp -d)
trap 'sudo umount "$M" 2>/dev/null; rmdir "$M"' EXIT
sudo mount -t virtiofs wslg "$M" -o dax
$OUT/linux "$M" $OUT/windows.exe
