#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the host-side tests (tests/host) into build/host and runs them, several at a time.
#   scripts/test-host.sh [test...]    these alone
#   scripts/test-host.sh build        only builds
# A test's output is in build/host/NAME.log. Ends with "done" when all held.
set -e
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
CC="${CC:-gcc}"
JOBS="${JOBS:-$(nproc)}"
ONLY=
RUN=1
if [ "$1" = build ]; then RUN=; else ONLY="$*"; fi
OBJ=build/host/obj
mkdir -p "$OBJ"
LIST=build/host/list
: > "$LIST"
wanted() {
  [ -z "$ONLY" ] && return 0
  case " $ONLY " in *" $1 "*) return 0 ;; esac
  return 1
}
FLAGS="-O2 -Wno-unused-result -Wno-format-truncation -Wno-psabi -march=x86-64-v3 -ffunction-sections -fdata-sections -pthread"
KFLAGS="-std=gnu++20 -fno-exceptions -fno-rtti -mcx16 $FLAGS"
NINJA=build/host/build.ninja
cat > "$NINJA" <<EOF
builddir = build/host
rule cxx
  command = $CXX $KFLAGS \$defs -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
  deps = gcc
rule cc
  command = $CC -std=gnu11 $FLAGS \$defs -MMD -MF \$out.d -c \$in -o \$out
  depfile = \$out.d
  deps = gcc
rule link
  command = $CXX -pthread -Wl,--gc-sections \$opts \$in -o \$out
EOF
MADE=
# compile SOURCE DEFINES: its object is named in $o, and made once.
compile() {
  o=$OBJ/$(basename "${1%.*}").o
  case "$MADE " in *" $o "*) return 0 ;; esac
  MADE="$MADE $o"
  case "$1" in *.c) rule=cc ;; *) rule=cxx ;; esac
  printf 'build %s: %s %s\n  defs = %s\n' "$o" "$rule" "$1" "$2" >> "$NINJA"
}
compile tests/host/nocpu.cpp
# link_test NAME ARGUMENT...: sources, objects of the kernel's sources ($OBJ/NAME.o), options.
# --gc-sections: each test calls into the kernel's own files and drops what it does not use.
# nocpu.o stands in for the translator, weakly.
link_test() {
  wanted "$1" || return 0
  out="$1"; shift
  objects= opts=-static defs=
  for x; do case "$x" in -D*) defs="$defs $x" ;; esac; done
  for x; do
    case "$x" in
      -D*) continue ;;
      -static-pie) opts=$x; continue ;;
      -*) opts="$opts $x"; continue ;;
      "$OBJ"/*) x=kernel/$(basename "$x" .o).cpp ;;
    esac
    case "$x" in kernel/*) compile "$x" ;; *) compile "$x" "$defs" ;; esac
    objects="$objects $o"
  done
  echo "$out" >> "$LIST"
  printf 'build build/host/%s: link%s %s\n  opts = %s\n' "$out" "$objects" "$OBJ/nocpu.o" "$opts" >> "$NINJA"
}
link_test locktest tests/host/locktest.cpp "$OBJ/commpage.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/bsd_lock.o" "$OBJ/proc.o" "$OBJ/darwin.o"
link_test bsdlocktest tests/host/bsdlocktest.cpp "$OBJ/bsd_lock.o" "$OBJ/darwin.o"
link_test proclifecycle -Wl,--wrap=waitid -Wl,--wrap=waitpid -Wl,--wrap=wait4 tests/host/proclifecycle.cpp \
    "$OBJ/fileport.o" "$OBJ/kevent.o" "$OBJ/commpage.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/log.o" \
    "$OBJ/sysv_sem.o" "$OBJ/sysv_shm.o"
link_test procsignaltest -Wl,--wrap=kill,--wrap=fopen,--wrap=clock_gettime tests/host/procsignaltest.cpp "$OBJ/shm.o" \
    "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/log.o"
link_test airdropenvtest tests/host/airdropenvtest.cpp "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/commpage.o"
link_test lockreusetest tests/host/lockreusetest.cpp "$OBJ/counter.o"
link_test waittest tests/host/waittest.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test rlimittest tests/host/rlimittest.cpp "$OBJ/rlimit.o"
link_test semtest tests/host/semtest.cpp "$OBJ/sem.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test sysvsemtest tests/host/sysvsemtest.cpp "$OBJ/sysv_sem.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o"
link_test sysvshmtest tests/host/sysvshmtest.cpp "$OBJ/sysv_shm.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o"
link_test bsdproctest tests/host/bsdproctest.cpp "$OBJ/bsd_proc.o"
link_test procstatparsetest tests/host/procstatparsetest.cpp
link_test pathtest tests/host/pathtest.cpp "$OBJ/path.o" "$OBJ/darwin.o"
link_test credtest tests/host/credtest.cpp "$OBJ/cred.o"
link_test darwintest tests/host/darwintest.cpp "$OBJ/darwin.o"
link_test bluetoothtest tests/host/bluetoothtest.cpp kernel/bluetooth.cpp
link_test bluetoothaudiotest -Wl,-z,separate-code tests/host/bluetoothaudiotest.cpp kernel/bluetooth_audio.cpp \
    "$OBJ/fileport.o" "$OBJ/ipc.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/log.o"
link_test proccredtest -Wl,--wrap=_ZN6idroid4cred7set_idsERNS0_3IdsENS0_5WhichEjjb -Wl,--wrap=_ZN6idroid3shm4Lock4lockEv \
    tests/host/proccredtest.cpp "$OBJ/proc.o" "$OBJ/cred.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test fdtest tests/host/fdtest.cpp "$OBJ/bsd_fd.o" "$OBJ/darwin.o" "$OBJ/path.o"
link_test socktest -Wl,--wrap=unlink,--wrap=fopen,--wrap=sendmsg,--wrap=getifaddrs,--wrap=setsockopt \
    tests/host/socktest.cpp "$OBJ/bsd_net.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o"
link_test netiftest tests/host/netiftest.cpp kernel/bsd_if.cpp "$OBJ/device_id.o" "$OBJ/darwin.o"
link_test stattest tests/host/stattest.cpp "$OBJ/darwin.o" "$OBJ/path.o"
link_test xattrtest tests/host/xattrtest.cpp "$OBJ/darwin.o" "$OBJ/path.o"
link_test bundletest tests/host/bundletest.cpp "$OBJ/darwin.o" "$OBJ/path.o" "$OBJ/log.o"
link_test fileporttest -Wl,-z,separate-code tests/host/fileporttest.cpp "$OBJ/fileport.o" "$OBJ/ipc.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/log.o"
link_test audiolinktest tests/host/audiolinktest.cpp "$OBJ/hostlink.o"
link_test torchtest -Wl,-z,separate-code tests/host/torchtest.cpp "$OBJ/torch.o" "$OBJ/hostlink.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test wifitest -Wl,-z,separate-code tests/host/wifitest.cpp "$OBJ/wifi.o" "$OBJ/hostlink.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test sensorstest tests/host/sensorstest.cpp "$OBJ/sensors.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test batterytest tests/host/batterytest.cpp kernel/battery.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test cellulartest tests/host/cellulartest.cpp "$OBJ/cellular.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/log.o"
link_test machotest tests/host/machotest.cpp
link_test loaderheadertest tests/host/loaderheadertest.cpp
link_test msgtest tests/host/msgtest.cpp "$OBJ/ipc.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test psettest tests/host/psettest.cpp "$OBJ/ipc.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test kcdatatest tests/host/kcdatatest.cpp "$OBJ/kcdata.o" "$OBJ/ipc.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test memobjtest -DIDROID_MEMOBJ_REAL_VM -Wl,--wrap=mmap,--wrap=fallocate tests/host/memobjtest.cpp "$OBJ/memobj.o" \
    "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test memobjsparsetest tests/host/memobjsparsetest.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test memobjsnapshotpintest tests/host/memobjsnapshotpintest.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test memobjsharedsnapshottest tests/host/memobjsharedsnapshottest.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test identitytest tests/host/identitytest.cpp "$OBJ/identity.o" "$OBJ/path.o" "$OBJ/darwin.o"
link_test deviceidtest tests/host/deviceidtest.cpp "$OBJ/device_id.o" "$OBJ/path.o" "$OBJ/darwin.o"
# (-static-pie: its own buffers stand for the guest's, which are above 4 GiB)
link_test iokittest -static-pie tests/host/iokittest.cpp "$OBJ/iokit.o" "$OBJ/device_id.o" "$OBJ/path.o" "$OBJ/darwin.o" "$OBJ/shm.o" \
    "$OBJ/counter.o" "$OBJ/log.o"
link_test scalertest tests/host/scalertest.cpp "$OBJ/scaler.o" "$OBJ/log.o"
link_test signtest tests/host/signtest.cpp
link_test sigpendingtest tests/host/sigpendingtest.cpp
link_test personatest tests/host/personatest.cpp
link_test codesigntest tests/host/codesigntest.cpp
link_test knownfiletest tests/host/knownfiletest.cpp
link_test sigwaittest tests/host/sigwaittest.cpp
link_test sysctltest tests/host/sysctltest.cpp kernel/entry.S
link_test framehinttest tests/host/framehinttest.cpp -ldl
link_test gpulocktest tests/host/gpulocktest.cpp kernel/gpu.cpp
link_test frametracetest tests/host/frametracetest.cpp
link_test framepacetest tests/host/framepacetest.cpp
link_test peerwatchtest tests/host/peerwatchtest.cpp
link_test objectlisttest tests/host/objectlisttest.cpp
link_test keventidletest tests/host/keventidletest.cpp "$OBJ/kevent.o" "$OBJ/commpage.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/log.o"
link_test signalkevtest tests/host/signalkevtest.cpp "$OBJ/kevent.o" "$OBJ/commpage.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/log.o"
link_test keventdeletetest tests/host/keventdeletetest.cpp
link_test keventservicetest tests/host/keventservicetest.cpp "$OBJ/kevent.o"
link_test gpuperftest tests/host/gpuperftest.cpp
link_test memwarmtest tests/host/memwarmtest.cpp
link_test readaheadtest tests/host/readaheadtest.cpp
link_test cputopotest tests/host/cputopotest.cpp
link_test iosurfacetest tests/host/iosurfacetest.cpp "$OBJ/iosurface.o"
link_test surfaceexittest -Wl,--wrap=waitid -Wl,--wrap=waitpid -Wl,--wrap=wait4 tests/host/surfaceexittest.cpp \
    "$OBJ/iosurface.o" "$OBJ/fileport.o" "$OBJ/kevent.o" "$OBJ/commpage.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o" \
    "$OBJ/log.o" "$OBJ/sysv_sem.o" "$OBJ/sysv_shm.o"
link_test carplaytouchtest tests/host/carplaytouchtest.cpp
link_test panelreadtest tests/host/panelreadtest.cpp
link_test logtest tests/host/logtest.cpp "$OBJ/log.o"
link_test regiontest tests/host/regiontest.cpp
link_test akstest tests/host/akstest.cpp
link_test acmtest tests/host/acmtest.cpp
link_test commpagetest tests/host/commpagetest.cpp "$OBJ/commpage.o" "$OBJ/counter.o"
link_test countertest tests/host/countertest.cpp "$OBJ/counter.o"
link_test aiotest tests/host/aiotest.cpp "$OBJ/bsd_aio.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o"
link_test shareabletest tests/host/shareabletest.cpp "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test vmforktest tests/host/vmforktest.cpp "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test vmfixedclaimtest tests/host/vmfixedclaimtest.cpp "$OBJ/vm.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test threadinfotest tests/host/threadinfotest.cpp "$OBJ/mig.o" "$OBJ/signals.o"
link_test shmtest tests/host/shmtest.cpp "$OBJ/shm.o" "$OBJ/counter.o"
link_test inocachetest -Wl,--wrap=setxattr -Wl,--wrap=getxattr tests/host/inocachetest.cpp "$OBJ/bsd_fs.o" "$OBJ/path.o" \
    "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/counter.o"
link_test procpathtest tests/host/procpathtest.cpp "$OBJ/proc.o" "$OBJ/path.o" "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/commpage.o"
link_test fchmodexttest tests/host/fchmodexttest.cpp "$OBJ/bsd_fs.o" "$OBJ/path.o" "$OBJ/darwin.o" "$OBJ/shm.o" \
    "$OBJ/counter.o" "$OBJ/proc.o" "$OBJ/cred.o" "$OBJ/commpage.o"
link_test semopentest tests/host/semopentest.cpp "$OBJ/bsd_fs.o" "$OBJ/path.o" "$OBJ/darwin.o" "$OBJ/shm.o" \
    "$OBJ/counter.o" "$OBJ/proc.o" "$OBJ/cred.o" "$OBJ/commpage.o"
link_test displayeventstest tests/host/displayeventstest.cpp
link_test scalertransfertest tests/host/scalertransfertest.cpp "$OBJ/scaler.o"
link_test clipboardrestoretest tests/host/clipboardrestoretest.cpp
link_test coalitionpolicytest tests/host/coalitionpolicytest.cpp "$OBJ/proc.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/commpage.o"
link_test systemeventtest tests/host/systemeventtest.cpp
link_test diskimagetest -Wl,--wrap=opendir tests/host/diskimagetest.cpp "$OBJ/diskimage.o" "$OBJ/bsd_fs.o" \
    "$OBJ/sandbox.o" "$OBJ/identity.o" "$OBJ/path.o" "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/proc.o" \
    "$OBJ/cred.o" "$OBJ/commpage.o"
link_test dirstatstest tests/host/dirstatstest.cpp "$OBJ/bsd_fs.o" "$OBJ/sandbox.o" "$OBJ/identity.o" "$OBJ/path.o" \
    "$OBJ/darwin.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/proc.o" "$OBJ/cred.o" "$OBJ/commpage.o"
link_test methodreplytest tests/host/methodreplytest.cpp
link_test mmaptailtest tests/host/mmaptailtest.cpp
link_test workqueue_pending tests/host/workqueue_pending.cpp
link_test sandboxtest tests/host/sandboxtest.cpp
link_test owncontainertest tests/host/owncontainertest.cpp "$OBJ/bsd_fs.o" "$OBJ/sandbox.o" "$OBJ/path.o" "$OBJ/darwin.o" \
    "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/proc.o" "$OBJ/cred.o" "$OBJ/commpage.o"
link_test keventactivetest tests/host/keventactivetest.cpp
link_test keventvnodetest tests/host/keventvnodetest.cpp
link_test fseventsidtest -Wl,--wrap=sendto tests/host/fseventsidtest.cpp "$OBJ/fsevents.o" "$OBJ/shm.o" "$OBJ/counter.o" "$OBJ/darwin.o" "$OBJ/log.o"
link_test qosnicetest tests/host/qosnicetest.cpp
link_test pthreadcanceltest tests/host/pthreadcanceltest.cpp
link_test stacklayouttest tests/host/stacklayouttest.cpp
ninja -f "$NINJA" -j "$JOBS" -k 0 --quiet
[ "$RUN" ] || exit 0
xargs -P "$JOBS" -n 1 sh -c 'timeout "${TEST_TIMEOUT:-100}" "build/host/$0" > "build/host/$0.log" 2>&1
  r=$?
  if [ $r = 0 ]; then echo "ok      $0"; else echo "FAILED  $0 ($r)"; fi' < "$LIST" | tee build/host/results
if grep -q ^FAILED build/host/results; then exit 1; fi
echo done
