#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Takes the newest iDows and builds it, which ends iOS or macOS. What is in them stays. Where this is the
# newest already, and the last update was finished, nothing is done or ended.
set -e
cd "$(dirname "$0")/.."
{ # (read whole before git replaces it)
  DONE=work/updated  # the commit that an update was finished with
  git fetch origin main
  if git merge-base --is-ancestor FETCH_HEAD HEAD && [ "$(cat $DONE 2>/dev/null)" = "$(git rev-parse HEAD)" ]; then
    echo "iDows is the newest version already."
    exit
  fi
  scripts/boot.sh stop
  if [ -d "${IDOWS_MAC_DIR:-work/mac}" ]; then scripts/mac.sh stop; fi
  git pull --ff-only origin main
  scripts/setup.sh
  scripts/setup-gpu.sh
  mkdir -p work
  git rev-parse HEAD >$DONE
  exit
}
