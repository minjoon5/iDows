#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Ends iOS, takes the newest iDows and builds it. What is in iOS stays.
set -e
cd "$(dirname "$0")/.."
{ # (read whole before git replaces it)
  scripts/boot.sh stop
  git pull --ff-only origin main
  scripts/setup.sh
  scripts/setup-gpu.sh
  exit
}
