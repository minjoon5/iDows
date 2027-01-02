# Spike: iOS's arm64 code on an x86-64 host

Can `ikernel` run on an x86-64 Linux (WSL2 on a Windows PC), with a translator in place of the
arm64 processor? This spike answers for the translator alone, before any of `ikernel` is
ported. It uses [dynarmic](https://github.com/azahar-emu/dynarmic) (0BSD) with
[dynarmic.patch](../../third_party/dynarmic/dynarmic.patch), and arm64 **Linux** programs in place of iOS ones. No
firmware is involved, and nothing here has run iOS code.

```sh
spikes/jit/build.sh          # x86-64 Linux; into build/jit
spikes/jit/run.sh check      # correctness, about 15 s
spikes/jit/run.sh bench      # speed and memory, about a minute
```

`jitrun` works the way an x86-64 `ikernel` would: guest memory is the process's own at the
same addresses, a guest thread is a host thread, `fork` is the host's, and `svc` is a direct
call with no signal or seccomp.

## Verdict

Go on, with one change of order: **sharing translated code has to come before the first full
boot**, not after it. Speed is sufficient to continue. Memory and start-up cost, with
dynarmic's one translator per thread, are not.

That change has since been made: `ikernel` runs iOS with one translation for all threads, and one of
the shared cache's code for all processes ([docs/architecture.md](../../docs/architecture.md)). What
follows is what was measured before it, except for the list of what is missing.

## Results

Xeon at 2.30 GHz (a cloud machine, 4 virtual processors), AVX-512 off, translator against the
same C source compiled for the host. A laptop's times will differ; the ratios are what to read.

| | Translator / native | QEMU user mode / native |
| --- | --- | --- |
| SQLite, 100,000 rows (translation included) | 5.9x | 14.6x |
| Lua | 3.9x | 12.2x |
| Sorting, hashing, method dispatch, floating point | 1.5x to 2.2x | 2.3x to 9.3x |
| Uncontended atomics (retain and release) | 1.4x | 1.3x |
| Blending pixels (NEON) | 4.0x | 4.4x |
| `memcpy` of 16 KiB | 8.3x | 2.2x |
| System call | 1.4x | 2.5x |

QEMU runs a one-threaded program's atomics without the lock prefix, which flatters it there.

| Cost | Measured |
| --- | --- |
| Host code for each byte of arm64 code | 11 bytes |
| Translating | 185 KiB of arm64 code in about 0.13 s, 2.8 µs an instruction |
| Code that runs once (a small SQLite session) | 134 ms, against 0.4 ms native and 60 ms in QEMU |
| Each thread, before it does anything of note | 5 MiB and 19 ms (21 MiB and 28 ms before the patch) |
| Ignoring an address's top byte (`--tbi`), as iOS expects | 14% more time in SQLite |
| Exact registers at a memory fault (`--precise`) | 14% more time in SQLite |

The last two were measured apart, not together.

## What works

`run.sh check` passes: the instruction groups below and random code (`guest/blocks.py`) against QEMU, SQLite, Lua and the small
loops with the results a native build gives, 2, 4 and 16 threads on shared atomics and locks,
20 forked children going on in the translation they inherited, and a fault reported with the
exact address, `pc` and registers (`--precise` only).

dynarmic had none of what `arm64e` code needs most. The patch adds:

- pointer authentication, as on a processor with the keys off (what `ikernel` asks for on
  arm64): signing leaves a pointer as it is and `blraa`, `retab`, `ldraa` are their plain forms;
- the LSE atomics, as single x86 instructions or a compare-and-swap loop, and RCpc loads;
- `CNTVCT_EL0`, `SB`, `DIT`;
- a dispatch table for each thread of 64 KiB in place of 16 MiB, with no loss of speed in
  SQLite, Lua or the dispatch loop.

`CASP` and `PACGA` are answered by a call into `jitrun`. Its `PACGA` is not the real code.

QEMU 8.2.2 takes the negative offset of `ldapur` and `stlur` for a positive one, so those check
themselves.

## What is missing

- **bfloat16** instructions, listed as `TODO` by `run.sh check`. The others that were missing are in
  `kernel/simd.cpp`, which `jitrun` uses too.
- **`memcpy`** and other hot library routines, better replaced by the host's than translated: `kernel/routines.cpp`
  does so for `memmove`, `memset` and `bzero`. Beside a translated NEON copy it takes as long for 16 to 64 bytes, and
  a third for 1 KiB, a tenth for 16 KiB. What else is called often enough is not known.
- **Signals into guest code**, code that changes while it runs (JavaScript), and x18.

## Consequences for the plan

1. The port of `ikernel` and the first iOS programs can use this translator as it is.
2. Before booting iOS, whose processes have many threads each, one translation for each process
   shared by its threads. dynarmic writes a thread's own addresses into the code it emits, so
   this is a change to its core, or a translator of our own.
3. Then translations kept on disk and shared by all processes, against the cost of code that
   runs once. At 11 to 1, a gigabyte of arm64 code becomes 11 GB: keep only what has run, with
   a limit on the size, and bring the ratio down.
