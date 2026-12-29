#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Checks and measures the translator; run build.sh first. With no argument, both.
#   run.sh check   instructions against QEMU, programs against native, threads, fork, faults
#   run.sh bench   times beside native and QEMU, translation cost, memory (about a minute)
# AVX-512 is off, as on a client processor; AVX512=1 leaves it on.
cd "$(dirname "$0")/../../build/jit" || exit 1
WORK=$(cd ../../spikes/jit/guest && pwd)/work.lua
[ "$AVX512" ] || export DYNARMIC_NO_AVX512=1
QEMU="qemu-aarch64 -cpu max"
# Without the architected pointer authentication cipher, which QEMU computes in software.
FAST="qemu-aarch64 -cpu max,pauth-impdef=on"
WHAT=${1:-all}
BAD=0
say() { if [ "$1" = 0 ]; then echo "ok    $2"; else echo "FAIL  $2"; BAD=1; fi; }

if [ "$WHAT" != bench ]; then
  for g in $(./jitrun conform.a64); do
    r=$g
    [ "$g" = rcpcneg ] && r=pac  # nothing wrong gives the same sum in both
    q=$($QEMU ./conform.a64 "$r" 2>&1 | tail -1)
    j=$(timeout 30 ./jitrun conform.a64 "$g" 2>&1 | tail -1)
    p=$(timeout 30 ./jitrun --precise conform.a64 "$g" 2>&1 | tail -1)
    [ "$p" = "$j" ] || j="$j, --precise $p"
    case $j in
      "$q") say 0 "instructions: $g" ;;
      unsupported*) echo "TODO  instructions: $g ($j)" ;;
      *) say 1 "instructions: $g (qemu $q, jit $j)" ;;
    esac
  done
  for n in 1 2 3 4 5 6 7 8; do
    $QEMU ./blocks$n.a64 >blocks.qemu
    for o in "" --precise; do ./jitrun $o blocks$n.a64 2>&1 | cmp -s - blocks.qemu; say $? "random blocks: $n $o"; done
  done
  sums() { awk '{print $1, $NF}'; }
  for p in "bench" "sql"; do
    ./$p.x64 | sums >"$p.native"
    for o in "" --precise; do
      ./jitrun $o $p.a64 | sums >"$p.jit"
      cmp -s "$p.native" "$p.jit"; say $? "results as native: $p $o"
    done
  done
  for o in "" --precise; do
    [ "$(./lua.x64 "$WORK" | sums)" = "$(./jitrun $o lua.a64 "$WORK" | sums)" ]; say $? "results as native: lua $o"
  done
  for n in 2 4 16; do ./jitrun system.a64 threads $n | grep -q ': ok'; say $? "threads $n"; done
  ./jitrun system.a64 fork | grep -q ': ok'; say $? "fork"
  for o in "" --precise; do
    out=$(./jitrun $o system.a64 fault 2>&1)
    want=$(echo "$out" | sed -n 's/^expect.* at 0x\([0-9a-f]*\), pc 0x\([0-9a-f]*\).*/\1 \2/p')
    got=$(echo "$out" | sed -n 's/^guest.* at 0x\([0-9a-f]*\), pc 0x\([0-9a-f]*\).*/\1 \2/p')
    if [ -n "$want" ] && [ "$want" = "$got" ]; then echo "ok    fault: address and pc exact ${o:-(default)}"
    elif [ "$o" ]; then say 1 "fault: want $want, got $got $o"
    else echo "note  fault: want $want, got $got without --precise"; fi
  done
  [ "$WHAT" = check ] && exit $BAD
fi

echo; echo "cpu: $(sed -n 's/^model name.*: //p' /proc/cpuinfo | head -1)"
echo; echo "ns per operation (sqlite, lua: ms)"
set -- native jit tbi precise qemu
./bench.x64 >b.native; ./sql.x64 >>b.native; ./lua.x64 "$WORK" >>b.native
all() { "$@" bench.a64; "$@" sql.a64; "$@" lua.a64 "$WORK"; }
all ./jitrun >b.jit; all ./jitrun --tbi >b.tbi; all ./jitrun --precise >b.precise; all $FAST >b.qemu
paste b.native b.jit b.tbi b.precise b.qemu | awk '
  BEGIN { printf "%-10s %9s %15s %15s %15s %15s\n", "", "native", "jit", "jit --tbi", "jit --precise", "qemu-user" }
  { printf "%-10s %9.2f", $1, $2; for (i = 5; i <= 14; i += 3) printf " %8.2f %5.1fx", $i, $i / $2; print ""
    if ($1 != "syscall") { n++; for (i = 5; i <= 14; i += 3) l[i] += log($i / $2) } }
  END { printf "%-10s %9s", "geomean", ""; for (i = 5; i <= 14; i += 3) printf " %14.1fx", exp(l[i] / n); print "  (without syscall)" }'

echo; echo "code that runs once (sql once)"
for p in "./sql.x64" "./jitrun --stats sql.a64" "$FAST ./sql.a64"; do
  echo "$p"; for i in 1 2 3; do $p once 2>&1; done | awk '/^sqlite/ && (!b || $2 < b) {b = $2} /^stats/ {s = $0} END {print "  best of 3:", b, "ms"; if (s) print "  " s}'
done

echo; echo "threads, 1000000 atomic operations in all"
for n in 1 2 4; do echo "native $(./system.x64 threads $n) | jit $(./jitrun system.a64 threads $n)"; done
echo; echo "waiting threads"
./system.x64 idle 400
for n in 1 100; do ./jitrun system.a64 idle $n; done
exit $BAD
