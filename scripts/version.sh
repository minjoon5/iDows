#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Whether there is a newer iDows than this, and Windows' side of this one (scripts/launch.sh).
#   scripts/version.sh check    asks GitHub for the latest release, and keeps its tag
#   scripts/version.sh new      prints that tag if this checkout does not have it yet
#   scripts/version.sh windows  makes the shortcuts and the uninstaller anew if this version's installer
#                               (windows/iDows-Setup.cmd) is not the one that made them
# IDOWS_RELEASES is the page that leads to the latest release.
set -e
cd "$(dirname "$0")/.."
mkdir -p work
KEPT=work/latest-release
case "$1" in
  check)
    TAG=$(python3 -I - "${IDOWS_RELEASES:-https://github.com/minjoon5/iDows/releases/latest}" <<'PY'
import re, sys, urllib.request
# (the page's address after GitHub's redirect: .../releases/tag/v1.2.3)
with urllib.request.urlopen(sys.argv[1], timeout=20) as r:
    m = re.search(r"/releases/tag/(v[0-9A-Za-z.-]{1,40})$", r.geturl())
print(m.group(1) if m else "")
PY
    )
    [ -n "$TAG" ] || exit 0
    git rev-parse -q --verify "refs/tags/$TAG" >/dev/null || git fetch -q --no-tags origin "refs/tags/$TAG:refs/tags/$TAG"
    echo "$TAG" >$KEPT.new
    mv $KEPT.new $KEPT ;;
  new)
    TAG=$(cat $KEPT 2>/dev/null) || exit 0
    git rev-parse -q --verify "refs/tags/$TAG^{commit}" >/dev/null || exit 0
    git merge-base --is-ancestor "refs/tags/$TAG^{commit}" HEAD || echo "$TAG" ;;
  windows)
    cd /mnt/c
    # shellcheck disable=SC2016
    DIR=$(powershell.exe -NoProfile -Command \
      '[Console]::OutputEncoding=[Text.Encoding]::UTF8; Join-Path $env:LOCALAPPDATA iDows' </dev/null | tr -d '\r' | head -n 1)
    DIR=$(wslpath -u "$DIR")
    cd "$OLDPWD"
    # (none: iDows was installed by hand, with no shortcuts)
    [ -f "$DIR/iDows-Setup.cmd" ] || exit 0
    if tr -d '\r' <windows/iDows-Setup.cmd | cmp -s - "$DIR/.shortcuts"; then exit 0; fi
    sed 's/\r*$/\r/' windows/iDows-Setup.cmd >"$DIR/iDows-Setup.new"
    mv "$DIR/iDows-Setup.new" "$DIR/iDows-Setup.cmd"
    # (from its folder: a path with spaces in it would need quotes, which do not get through to cmd.exe)
    cd "$DIR"
    cmd.exe /c iDows-Setup.cmd /shortcuts </dev/null
    tr -d '\r' <iDows-Setup.cmd >.shortcuts ;;
  *) echo "usage: scripts/version.sh check | new | windows" >&2; exit 2 ;;
esac
