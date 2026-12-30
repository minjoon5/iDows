#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# What the iDows shortcut on Windows runs (windows/iDows-Setup.cmd makes it), with no terminal:
# asks whether to start iOS or macOS, boots it and stays until it ends, as WSL shuts down some seconds
# after the last program that Windows started in it. Where one runs already, its window comes to the front.
# The question also has a newer version of iDows (scripts/version.sh), and macOS where it is not installed:
# those run in a console window, and iDows is started again after them.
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
runs() { [ -f "$1/gpu-host.pid" ] && grep -q gpu-host "/proc/$(cat "$1/gpu-host.pid")/cmdline" 2>/dev/null; }
installed() { [ -f "$1/root/.system-volume" ] && [ -f "$1/root/private/var/.data-volume" ]; }
MACD=${IDOWS_MAC_DIR:-$PWD/work/mac}
terminal() { $DEVICE --terminal "$WSL_DISTRO_NAME" "$(id -un)" "$PWD" "$1"; }

if runs "$D"; then $DEVICE --show; exec scripts/boot.sh watch; fi
if runs "$MACD"; then $DEVICE --show; exec scripts/mac.sh watch; fi

# What Windows keeps of the installer (the shortcuts, the uninstaller) is this version's
scripts/version.sh windows </dev/null >"$D/windows.log" 2>&1 9>&- &
# The network has two seconds: what comes later is said the next time
timeout 30 scripts/version.sh check </dev/null >/dev/null 2>&1 9>&- &
CHECK=$!
i=0
while [ $i -lt 20 ] && kill -0 $CHECK 2>/dev/null; do sleep 0.1; i=$((i + 1)); done

MAC=nomac
if installed "$MACD"; then MAC=mac; fi
$DEVICE --choose $MAC "$(scripts/version.sh new)" 9>&-
case $? in
  0) exit ;;
  11) SYSTEM=scripts/mac.sh ;;
  12) terminal "scripts/mac.sh setup"; exit ;;
  13) terminal scripts/update.sh; exit ;;
  *) SYSTEM=scripts/boot.sh ;;  # (10)
esac
# (without the lock: iOS would keep it)
$SYSTEM >"$D/launch.log" 2>&1 </dev/null 9>&- || fail @start
exec $SYSTEM watch
