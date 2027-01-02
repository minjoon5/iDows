#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Boots iOS in the background and shows its screen: in a window where Windows' GPU draws it
# (gpu/host/window.cpp), else in a browser, at http://localhost:8080:
#   scripts/boot.sh [ikernel options]   (scripts/setup.sh comes first)
#   scripts/boot.sh --web [ikernel options]  in the browser anyway
#   scripts/boot.sh --sw [ikernel options]   drawn by the processor, also where there is a GPU host
#   scripts/boot.sh --3x [ikernel options]   (after the two above) with Vulkan, every pixel of an iPhone's screen
#   scripts/boot.sh stop
#   scripts/boot.sh watch               waits until the window is closed for good, then ends iOS
#   scripts/boot.sh status              what runs, and the last of the log
# The log is boot.log beside root/ (scripts/device.sh). IDOWS_PANEL_PORT and IDOWS_WEB_PORT
# are the ports of the panel link and the browser's page.
#
# With build/gpu/bundle (the Metal driver: gpu/README.md) iOS draws with Vulkan, through gpu-host,
# whose log is gpu-host.log beside root/: on Windows' driver with build/gpu/windows
# (scripts/build-gpu.sh windows), whose memory root mounts once each time WSL starts (scripts/root.sh), else
# on this system's with build/gpu/host. HOST_FLAGS are its options.
#
# iOS is on the PC's network, and finds the Wi-Fi and Bluetooth devices that Windows does (macOS the Wi-Fi), through
# scripts/radio.py, whose log is radio.log beside root/. IDOWS_RADIO=0 goes without. When a touch in the
# window is followed by nothing, scripts/stalls.py notes why in stalls.log there.
set -e
cd "$(dirname "$0")/.."
. scripts/device.sh
. scripts/root.sh
PANEL=${IDOWS_PANEL_PORT:-27042}
WEB=${IDOWS_WEB_PORT:-8080}
LOG=$D/boot.log
VIEWER=$D/viewer.pid
GPU=build/gpu/windows
[ -f $GPU/gpu-device.exe ] || GPU=build/gpu/host
BUNDLE=build/gpu/bundle/reims-graphics.bundle
HOST=$D/gpu-host.pid
RADIO=$D/radio.pid

# end_python FILE PROGRAM: ends what scripts/PROGRAM's process in FILE is
end_python() {
  [ -f "$1" ] || return 0
  pid=$(cat "$1")
  # (the number may be another program's by now)
  if tr '\0' ' ' <"/proc/$pid/cmdline" 2>/dev/null | grep -q "$2"; then kill "$pid"; fi
  rm -f "$1"
}

stop() {
  dkill
  if [ -f "$HOST" ]; then
    pid=$(cat "$HOST")
    rm -f "$HOST"  # first: `watch` takes the end of one that is still named here for the window's
    if grep -q gpu-host "/proc/$pid/cmdline" 2>/dev/null; then
      kill "$pid"  # it writes its pipelines first, 2.5 s at most
      i=0
      while [ -d "/proc/$pid" ] && [ $i -lt 40 ]; do sleep 0.1; i=$((i + 1)); done
      kill -9 "$pid" 2>/dev/null || true
    fi
  fi
  end_python "$VIEWER" web-panel.py
  end_python "$RADIO" scripts/radio
  dwritten
}

case "$1" in
  stop) stop; exit ;;
  watch)
    pid=$(cat "$HOST" 2>/dev/null) || exit 0
    while [ -d "/proc/$pid" ]; do sleep 1; done
    # (another boot may have begun since)
    if [ "$(cat "$HOST" 2>/dev/null)" = "$pid" ]; then stop; fi
    exit ;;
  status)
    n=$(for p in $(ps -o pid= -u "$(id -u)"); do readlink "/proc/$p/exe" 2>/dev/null; done | grep -c "^$IK" || true)
    echo "$n iOS processes; memory available: $(awk '/MemAvailable/ {print int($2 / 1024)}' /proc/meminfo) MB"
    if [ -f "$LOG" ]; then tail -n 15 "$LOG"; fi
    exit ;;
esac

[ -e "$D/root/sbin/launchd" ] || { echo "no firmware in $D/root: scripts/setup.sh" >&2; exit 1; }
stop
dput build/x86_64/ikernel "$IK"
# macOS (scripts/mac.sh) has another driver, needs it, and is prepared otherwise
MAC=
SYSTEM=iOS
if grep -q '<string>macOS</string>' "$D/root/System/Library/CoreServices/SystemVersion.plist" 2>/dev/null; then
  MAC=1
  SYSTEM=macOS
  BUNDLE=build/gpu/bundle/mac/reims-graphics.bundle
  if [ ! -x $GPU/gpu-host ] || [ ! -d $BUNDLE ] || [ "$1" = --sw ]; then
    echo "macOS draws nothing without the GPU: scripts/setup-gpu.sh, with an archive that has mac/reims-graphics.bundle" >&2
    exit 1
  fi
fi
# iOS runs from these from its first moment on: read them while the rest gets ready
if [ -f "$D/translations" ]; then cat "$D/translations" >/dev/null & fi
# The name server for programs that ask for one (guest/dns), which comes with the Metal driver
DNS=build/gpu/bundle/guest/idows-dns${MAC:+-mac}
if [ -f $DNS ] && ! cmp -s $DNS "$D/root/usr/libexec/idows-dns"; then
  cp $DNS "$D/root/usr/libexec/idows-dns.new"
  chmod 755 "$D/root/usr/libexec/idows-dns.new"
  mv "$D/root/usr/libexec/idows-dns.new" "$D/root/usr/libexec/idows-dns"
fi
# (what a root made by an older version lacks: its settings, daemons of hardware that is not there)
# macOS gets its address from fwprep, once scripts/radio.py has written that of now: WSL has another
# each time Windows starts. (With no network the file is there too, empty.)
[ -z "$MAC" ] || rm -f "$D/network-v4"
{
  i=0
  while [ -n "$MAC" ] && [ ! -e "$D/network-v4" ] && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
  scripts/prepare-data.sh >/dev/null || echo "the Data volume was not brought up to date (above): starting with it as it is" >&2
  [ -n "$MAC" ] || build/host/fwprep wifi -root "$D/root" >/dev/null || echo "iOS's network settings were not brought up to date (above)" >&2
} &
PREPARING=$!
rm -f "$D/wifi.sock" "$D/bluetooth.sock" "$D/battery.sock"
setsid scripts/radio.sh >"$D/radio.log" 2>&1 </dev/null &
echo $! >"$RADIO"
WINDOW=
if [ "$1" = --web ]; then
  shift
elif [ $GPU = build/gpu/windows ]; then
  WINDOW=1
fi
if [ "$1" = --sw ]; then
  shift
  WINDOW=
  GPU=none
fi
# The same 390 x 844 points in 780 x 1688 pixels where Vulkan draws, 2.25 times fewer than the
# phone's own: about as many as the window has on a laptop's screen.
MODE=1170x2532@3
if [ -n "$MAC" ]; then
  MODE=1440x900
  set -- --panel $MODE "$@"
elif [ "$1" = --3x ]; then
  shift
elif [ -x $GPU/gpu-host ] && [ -d $BUNDLE ]; then
  MODE=780x1688@2
  set -- --phone-display $MODE "$@"
fi
if [ -x $GPU/gpu-host ] && [ -d $BUNDLE ]; then
  IN=$D/root/System/Library/Extensions/reims-graphics.bundle
  if ! diff -rq $BUNDLE "$IN" >/dev/null 2>&1; then
    rm -rf "$IN"
    cp -R $BUNDLE "$IN"
  fi
  if [ $GPU = build/gpu/windows ]; then
    if [ -n "$WINDOW" ]; then export IDOWS_WINDOW="$PANEL"; fi
    export IDOWS_DEVICE="${IDOWS_DEVICE:-$PWD/$GPU/gpu-device.exe}"
    if [ -z "${IDOWS_SHARED:-}" ]; then
      export IDOWS_SHARED=/mnt/idows
      if ! mountpoint -q $IDOWS_SHARED; then
        as_root mkdir -p $IDOWS_SHARED
        as_root mount -t virtiofs wslg $IDOWS_SHARED -o dax
      fi
    fi
  fi
  SOCKET=$D/gpu.sock
  mkdir -p "$D/gpu"
  HOME=$D/gpu setsid $GPU/gpu-host ${HOST_FLAGS--v} "$SOCKET" >"$D/gpu-host.log" 2>&1 </dev/null &
  echo $! >"$HOST"
  i=0
  until grep -q 'listening on' "$D/gpu-host.log"; do
    if [ $i -ge 600 ] || ! kill -0 "$(cat "$HOST")" 2>/dev/null; then
      echo "the GPU host did not start ($D/gpu-host.log; scripts/boot.sh --sw goes without):" >&2
      tail -n 15 "$D/gpu-host.log" >&2
      exit 1
    fi
    sleep 0.1
    i=$((i + 1))
  done
  # Core Animation without its offline pipelines, one of which reads the framebuffer it draws into
  # in a way that metal2vulkan refuses, and without images kept compressed as an iPhone's GPU has
  # them. SwiftUI's RenderBox on the processor (IDOWS_RENDERBOX=1 has it on the GPU, which draws the
  # same with llvmpipe, and no faster; its shaders read what they draw into as well). Blurs
  # as render passes: as kernels they keep tiles in imageblocks, which Vulkan has not.
  [ "${IDOWS_RENDERBOX:-0}" = 1 ] || set -- --system-env RB_DISABLE_GPU=1 "$@"
  set -- --gpu "$SOCKET" --gpu-not cameracaptured \
    --system-env CA_DISABLE_PRECOMPILED_PIPELINES=1 --system-env CA_DISABLE_COMPRESSED_CG_IMAGES=1 \
    --system-env CA_DISABLE_COMPUTE_BLUR=1 \
    --system-env CA_DISABLE_BACKDROP_COMPUTE=1 --system-env CA_DISABLE_COMPUTE_COPY_BASE_MIP=1 \
    --system-env CA_DISABLE_COMPUTE_DOWNSAMPLE_BLUR=1 --system-env CA_VIBRANT_CLAMP_LIMIT=1 "$@"
else
  WINDOW=
fi
# The launch images that iOS keeps have their texels as the GPU's driver of their time laid them out,
# with its mark in the file, and those of another are drawn black. Out with them: iOS makes them anew.
# The same goes for those of another scale.
if [ "$(cat "$D/scale" 2>/dev/null || echo 1170x2532@3)" != $MODE ]; then
  find "$D/root/private/var/mobile" -path '*/SplashBoard/Snapshots/*' -name '*.ktx' -exec rm -f {} + 2>/dev/null || true
fi
echo $MODE >"$D/scale"
MARK=
case " $* " in *" --gpu "*) MARK=RGFXLINE ;; esac
find "$D/root/private/var/mobile" -path '*/SplashBoard/Snapshots/*' -name '*.ktx' 2>/dev/null |
  while IFS= read -r image; do
    [ "$(tail -c +77 "$image" | head -c 8 | tr -d '\0')" = "$MARK" ] || rm -f "$image"
  done
wait $PREPARING
set -- --battery-socket "$D/battery.sock" "$@"
if [ "${IDOWS_RADIO:-1}" != 0 ]; then
  set -- --wifi-socket "$D/wifi.sock" "$@"
  # (the Bluetooth link is to an iPhone's bluetoothd: kernel/bluetooth.cpp. fwprep leaves a Mac's off)
  [ -n "$MAC" ] || set -- --bluetooth-socket "$D/bluetooth.sock" "$@"
fi
setsid "$IK" --root "$D/root" --panel-port "$PANEL" --translations "$D/translations" "$@" /sbin/launchd >"$LOG" 2>&1 </dev/null &
if [ -n "$WINDOW" ]; then
  setsid scripts/boot.sh watch >/dev/null 2>&1 </dev/null &
  setsid scripts/stalls.py "$D" "$(cat "$HOST")" >/dev/null 2>&1 </dev/null &
  echo "$SYSTEM is starting, in the window named iDows (the first boot takes some minutes)"
  echo "log: $LOG; to end it: scripts/boot.sh stop; in a browser instead: scripts/boot.sh --web"
  exit
fi
setsid python3 docker/web-panel.py --panel-port "$PANEL" --listen-host 127.0.0.1 --listen-port "$WEB" \
  >"$D/viewer.log" 2>&1 </dev/null &
echo $! >"$VIEWER"
sleep 3
if ! kill -0 "$(cat "$VIEWER")" 2>/dev/null; then tail -n 5 "$D/viewer.log" >&2; exit 1; fi
echo "$SYSTEM is starting: http://localhost:$WEB (the first boot takes some minutes)"
echo "log: $LOG; to end it: scripts/boot.sh stop"
