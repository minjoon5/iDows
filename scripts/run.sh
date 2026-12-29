#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs a program of the firmware in work/local/root (or IDROID_LOCAL_DIR's) under this build's
# ikernel; build/guest's test programs are put in its /usr/local/bin first:
#   scripts/run.sh [--log trap,missing] /usr/local/bin/hello [args...]
# Ends what an earlier run left there. No panel is listened for.
# IDROID_PREPARE controls staging (putting ikernel and build/guest in place and running
# scripts/prepare-data.sh):
#   (unset)          stage, then run ikernel
#   only             stage and exit without starting ikernel
#   skip             assume staging has already run; only stop leftover guests and run ikernel
set -e
cd "$(dirname "$0")/.."
. scripts/device.sh

# HID queue tests need a real panel. Give each its own kernel, scratch and loopback port;
# never stop another system or prepare its Data volume for this test.
case " $* " in
  *' /usr/local/bin/hidkeyboard '*|*' /usr/local/bin/hidmouse '*|*' /usr/local/bin/hidgamepad '*)
    case " $* " in
      *' --panel-port '*|*' --scratch '*) echo 'HID tests supply their own panel and scratch' >&2; exit 1 ;;
      *' /usr/local/bin/hidmouse '*) testname=hidmouse ;;
      *' /usr/local/bin/hidgamepad '*) testname=hidgamepad ;;
      *) testname=hidkeyboard ;;
    esac
    run=$D/run-$testname
    port=$((40000 + $$ % 20000))
    test -e "$D/root/sbin/launchd"
    mkdir -p "$run" "$D/root/usr/local/bin"
    dput build/x86_64/ikernel "$run/ikernel"
    dput "build/guest/$testname" "$D/root/usr/local/bin/$testname"
    IDROID_PANEL_BIND=127.0.0.1 exec "$run/ikernel" --root "$D/root" --scratch "$run" --panel-port $port "$@" $port ;;
esac
dkill
if [ "${IDROID_PREPARE:-}" != skip ]; then
  [ -e "$D/root/sbin/launchd" ] || { echo "no firmware in $D/root (fwprep install -root $D/root)" >&2; exit 1; }
  dput build/x86_64/ikernel "$IK"
  mkdir -p "$D/root/usr/local/bin"
  for f in build/guest/*; do
    case "$f" in *.dSYM) continue;; esac
    [ -f "$f" ] && cp "$f" "$D/root/usr/local/bin/"
  done
  resolve_island_fill "$@"
  island_fill="$IDROID_ISLAND_FILL"
  [ -n "$IDROID_ISLAND_SCRATCH" ] && island_fill=keep
  IDROID_ISLAND_FILL="$island_fill" scripts/prepare-data.sh >/dev/null
  if [ "${IDROID_PREPARE:-}" = only ]; then exit 0; fi
fi
exec "$IK" --root "$D/root" --panel-port 0 "$@"
