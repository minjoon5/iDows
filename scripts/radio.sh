#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# The PC's Wi-Fi and Bluetooth for iOS (scripts/radio.py), with Windows' part of it built first where it
# is not or is older than its source: with the C# compiler that Windows has. scripts/boot.sh starts it.
cd "$(dirname "$0")/.." || exit 1
. scripts/device.sh
OUT=build/windows/radio.exe
CSC=/mnt/c/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe
if [ -f $CSC ] && { [ ! -f $OUT ] || [ windows/radio.cs -nt $OUT ] || [ windows/radio.rsp -nt $OUT ]; }; then
  mkdir -p build/windows
  # (what a Windows program writes here may be root's, so a copy)
  (cd windows && $CSC /noconfig '/out:..\build\windows\radio.new' @radio.rsp radio.cs) &&
    cp build/windows/radio.new $OUT.mine && chmod +x $OUT.mine && mv -f $OUT.mine $OUT
  rm -f build/windows/radio.new
fi
[ -f $OUT ] || OUT=
exec python3 scripts/radio.py --home "$D" --wifi "$D/wifi.sock" --bluetooth "$D/bluetooth.sock" ${OUT:+--windows "$PWD/$OUT"}
