#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Ends iOS or macOS, takes the newest iDows and builds it. What is in them stays.
set -e
cd "$(dirname "$0")/.."
{ # (read whole before git replaces it)
  scripts/boot.sh stop
  if [ -d "${IDOWS_MAC_DIR:-work/mac}" ]; then scripts/mac.sh stop; fi
  git pull --ff-only origin main
  scripts/setup.sh
  scripts/setup-gpu.sh
  exit
}
