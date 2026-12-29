#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the app installer's daemon (guest/installer, arm64e, iOS SDK) into
# build/guest-installer/idroid-installd, ad hoc signed with its entitlements. Its place in
# the root is /usr/libexec.
set -e
cd "$(dirname "$0")/.."
O=build/guest-installer
mkdir -p "$O"
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 -O1 -g -Wall -fobjc-arc \
  -framework Foundation guest/installer/idroid-installd.m -o "$O/idroid-installd"
rm -rf "$O/idroid-installd.dSYM"
codesign -f -s - --entitlements guest/installer/entitlements.plist "$O/idroid-installd" 2>/dev/null
ls -l "$O/idroid-installd"

# Package the Maps widget adapter with the other files staged in /usr/libexec.
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 -Os -fobjc-arc -Wall \
  -dynamiclib -install_name /usr/libexec/idroid-map-snapshot.dylib -framework Foundation \
  guest/maps/MapSnapshot.m -o "$O/idroid-map-snapshot.dylib"
codesign -f -s - "$O/idroid-map-snapshot.dylib"
