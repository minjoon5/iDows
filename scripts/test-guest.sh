#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs the guest tests that check themselves (each prints "done" when everything held), one
# ikernel per test (scripts/run.sh), and the host-side tests. Needs scripts/build.sh and
# scripts/build-guest.sh to have run.
#   scripts/test-guest.sh [--no-host] [test...]
#   scripts/test-guest.sh hidkeyboard hidmouse hidgamepad   # isolated panels; leave a booted system running
cd "$(dirname "$0")/.." || exit 1
HOST=1
if [ "${1:-}" = --no-host ]; then HOST=0; shift; fi
TESTS="${*:-foundation installtxn spawn fork appfork xpcreply xpcburst manyports portsets surfacetiles bigdir volattr vfsconf pwritev openlock punchrace preallocate setattrlist clone mementry mainpanel panelpower workloops workloop_sync bootfixes vmreclaim fileport killed terminate killperm dirtytrack exitquiet mincore persona auditsession settid issetugid isa portchurn devid deviceid workgroup remapshare vmcopy sendonce machnotify rwlock condtarget decoderthreads threadprobe semshare surfaceport network necpclaim kqclear kqproc kqexec fsevents kqwatch kqkill hidmotion hidkeyboard hidmouse hidgamepad timebase itimer aio torch quickactions csreplace once credexec remove shebang miscfault machfault syncfile procfault bsdfault latemap sysctlfault fsfault threadfault kqfault sendfile sigstackfault sigfault}"
if [ -z "$*" ]; then TESTS="$TESTS loopdgram"; fi
if [ -z "$*" ]; then TESTS="$TESTS micaccess"; fi
if [ -z "$*" ]; then TESTS="$TESTS taskdyld"; fi
if [ -z "$*" ]; then TESTS="$TESTS sigwait"; fi
if [ -z "$*" ]; then TESTS="$TESTS cpunumber"; fi
if [ -z "$*" ]; then TESTS="$TESTS clockrate"; fi
if [ -z "$*" ]; then TESTS="$TESTS spawncred"; fi
if [ -z "$*" ]; then TESTS="$TESTS spawnsetsid"; fi
if [ -z "$*" ]; then TESTS="$TESTS socknosigpipe"; fi
if [ -z "$*" ]; then TESTS="$TESTS localpeer"; fi
if [ "${IDROID_PREPARE:-}" != skip ]; then
  # The isolated HID tests stage themselves. Only prepare the shared system
  # (which stops a running shell guest) if a test actually needs it.
  for t in $TESTS; do
    case "$t" in hidkeyboard|hidmouse|hidgamepad) continue ;; esac
    IDROID_PREPARE=only scripts/run.sh || exit 1
    break
  done
fi
failed=0
for t in $TESTS; do
  if guest_out=$(IDROID_PREPARE=skip scripts/run.sh "/usr/local/bin/$t" 2>&1) &&
     printf '%s\n' "$guest_out" | grep -q '^done$'; then
    echo "ok      $t"
  else
    echo "FAILED  $t"
    failed=1
  fi
done
if [ -z "$*" ] && [ "$HOST" = 1 ]; then
  cr=$(printf '\r')
  if host_out=$(scripts/test-host.sh 2>/dev/null) &&
     printf '%s\n' "$host_out" | LC_ALL=C grep -Fxq -e done -e "done$cr"; then
    echo "ok      locktest (host)"
  else
    echo "FAILED  locktest (host)"
    failed=1
  fi
fi
exit $failed
