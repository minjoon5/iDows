#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Makes what the restore process leaves on a device and the firmware image does not carry:
# the Data volume's directories, the disk, the persona manifest, a finished Setup
# Assistant, no lock screen, the daemons of missing hardware off. That is `fwprep data`
# (tools/fwprep/data.go, which says why each is there), run on the root of scripts/device.sh.
# It keeps what a boot has made since, and runs before every boot (run.sh).
# IDOWS_LOCKSCREEN=1 leaves the phone's lock screen.
set -e
cd "$(dirname "$0")/.."
. scripts/device.sh
island_arg=""
case "${IDOWS_ISLAND_FILL:-}" in
  1|yes) island_arg="-island-fill yes" ;;
  keep)  island_arg="-island-fill keep" ;;
  no)    island_arg="-island-fill no" ;;
esac
# (every boot comes here, and even a build that changes nothing takes a second or more)
if [ ! -x build/host/fwprep ] || [ -n "$(find tools/fwprep scripts/build-fwprep.sh -newer build/host/fwprep -print -quit)" ]; then
  scripts/build-fwprep.sh
fi
# (macOS has its own of this: its jobs and settings, and the patches to its shared cache)
if grep -q '<string>macOS</string>' "$D/root/System/Library/CoreServices/SystemVersion.plist" 2>/dev/null; then
  wifi=yes
  [ "${IDOWS_RADIO:-1}" != 0 ] || wifi=no
  exec build/host/fwprep job -root "$D/root" -mac-wifi $wifi
fi
exec build/host/fwprep data -root "$D/root" -ikernel "$IK" ${IDOWS_LOCKSCREEN:+-lockscreen} $island_arg
