# SPDX-License-Identifier: GPL-3.0-or-later

# Sourced by the scripts that run a guest, on this machine (x86-64 Linux, WSL2's included).
# Defines
#   D       the directory holding root/ (the firmware) and logs: IDROID_LOCAL_DIR, or work/local
#   IK      ikernel there
#   dput LOCAL REMOTE   puts a program in place whole, only where the one there differs (a
#                       process running the old one keeps it)
#   dkill               ends every process that runs this directory's ikernel, but for one that writes
#                       what was translated to a file (kernel/cpu.cpp), which ends by itself
#   dwritten            waits for that one, a minute at most
D="${IDROID_LOCAL_DIR:-$(pwd)/work/local}"
mkdir -p "$D"
D="$(cd "$D" && pwd)"
IK=$D/ikernel
dput() {
  cmp -s "$1" "$2" && return 0
  cp "$1" "$2.new" && chmod 755 "$2.new" && mv "$2.new" "$2"
}
# Repeats until a pass finds none: processes forked while a pass runs are missed by it. A
# guest's threads are looked at too: a leader that ended is a zombie whose own link is gone.
dkill() {
  i=0
  n=1
  while [ $n -gt 0 ] && [ $i -lt 20 ]; do
    n=0
    i=$((i + 1))
    for p in $(ps -o pid= -u "$(id -u)"); do
      for t in /proc/"$p"/task/*; do
        case "$(readlink "$t/exe" 2>/dev/null)" in
          "$IK"|"$IK (deleted)")
            [ "$(cat "$t/comm" 2>/dev/null)" != translations ] || break
            kill -9 "$p" 2>/dev/null || true; n=$((n + 1)); break ;;
        esac
      done
    done
  done
}

dwritten() {
  i=0
  while [ $i -lt 120 ]; do
    p=$(pgrep -u "$(id -u)" -x translations) || return 0
    for w in $p; do
      case "$(readlink "/proc/$w/exe" 2>/dev/null)" in "$IK"|"$IK (deleted)") i=$((i + 1)); sleep 0.5; continue 2 ;; esac
    done
    return 0
  done
  for w in $p; do kill -9 "$w" 2>/dev/null || true; done
}

# Scans ikernel CLI options up to the guest executable and sets:
#   IDROID_ISLAND_FILL     "1" when the last --dynamic-island is "always", else ""
#   IDROID_ISLAND_SCRATCH  "1" when --scratch is given (leave shared root plist alone)
#   IDROID_ISLAND_PACKAGES    "1" when --packages is given
resolve_island_fill() {
  IDROID_ISLAND_FILL=""
  IDROID_ISLAND_SCRATCH=""
  IDROID_ISLAND_PACKAGES=""
  while [ $# -gt 0 ]; do
    opt=$1
    case "$opt" in
      -*) shift ;;
      *) break ;;
    esac
    case "$opt" in
      --packages)
        IDROID_ISLAND_PACKAGES=1
        ;;
      --direct-lookup|--carplay|--carplay-bluetooth|--home-cores|--adaptive-phase|--no-frame-pace|--tweaks|--no-qos-nice)
        ;;
      --keyboard|--mouse|--gamepad)
        i=0
        while [ $i -lt 6 ] && [ $# -gt 0 ]; do shift; i=$((i + 1)); done
        ;;
      --dynamic-island)
        [ $# -gt 0 ] || break
        if [ "$1" = "always" ]; then IDROID_ISLAND_FILL=1; else IDROID_ISLAND_FILL=""; fi
        shift
        ;;
      --scratch)
        [ $# -gt 0 ] || break
        IDROID_ISLAND_SCRATCH=1
        shift
        ;;
      *)
        [ $# -gt 0 ] || break
        shift
        ;;
    esac
  done
}
