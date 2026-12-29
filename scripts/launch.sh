#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# What the iDows shortcut on Windows runs (windows/iDows-Setup.cmd makes it), with no terminal:
# boots iOS and stays until it ends, as WSL shuts down some seconds after the last program that
# Windows started in it. Where iOS runs already, its window comes to the front.
cd "$(dirname "$0")/.." || exit 1
. scripts/device.sh
DEVICE=build/gpu/windows/gpu-device.exe
fail() {
  { echo "$1"; echo; tail -n 15 "$D/launch.log"; echo; echo "$D/launch.log"; } | $DEVICE --error
  exit 1
}
[ -x $DEVICE ] || { echo "no $DEVICE: scripts/setup-gpu.sh" >&2; exit 1; }

exec 9>"$D/launch.lock"
if ! flock -n 9; then exec $DEVICE --show; fi
if [ -f "$D/gpu-host.pid" ] && grep -q gpu-host "/proc/$(cat "$D/gpu-host.pid")/cmdline" 2>/dev/null; then
  $DEVICE --show
else
  # (without the lock: iOS would keep it)
  scripts/boot.sh >"$D/launch.log" 2>&1 </dev/null 9>&- || fail "iOS를 시작하지 못했습니다."
fi
exec scripts/boot.sh watch
