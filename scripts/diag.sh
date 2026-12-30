#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# What to send about a problem: prints how the running (or last) iOS does, and in WSL also puts it
# in Windows' clipboard. Names of programs, counts, times and errors; iOS may go on running.
cd "$(dirname "$0")/.."
. scripts/device.sh
OUT=$D/diag.txt
L=$D/gpu-host.log
{
  date
  git log -1 --format='%h %s'
  echo "== busiest"
  ps -u "$(id -un)" -o pcpu,etimes,pid,comm --sort=-pcpu | head -n 20
  echo "== newest crashes"
  ls -lt "$D/root/private/var/mobile/Library/Logs/CrashReporter" | head -n 8
  echo "== stalls"
  tail -n 60 "$D/stalls.log" | cut -c1-300
  echo "== radio.log"
  tail -n 8 "$D/radio.log" | cut -c1-200
  echo "== boot.log"
  tail -n 15 "$D/boot.log" | cut -c1-250
  echo "== programs that ended, and what the kernel could not do"
  grep -aE 'ended by|ends pid|ends on|ended without|cannot|Preferences' "$D/boot.log" | grep -v idle-exit | cut -c1-700 | tail -n 40
  echo "== counts"
  grep 'degradation counts' "$L" | tail -n 1 | tr ',' '\n' | grep -v metal2vulkan-degrade
  echo "== gpu-host.log"
  grep -E 'gpu-host: (wire|surfaces|the GPU|calls|delivery)|passes over|refused|failed|exception' "$L" |
    grep -v 'degradation counts' | tail -n 40 | cut -c1-400
} >"$OUT" 2>&1
cat "$OUT"
echo
if command -v clip.exe >/dev/null && clip.exe <"$OUT"; then
  echo "All of the above is in Windows' clipboard: paste it (Ctrl+V) where it is asked for."
else
  echo "It is in $OUT too."
fi
