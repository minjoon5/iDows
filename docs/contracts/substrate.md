# Contract: substrate (L0)

What `ikernel` requires of the system it runs on. A substrate is anything that meets this:
an Android kernel, a Linux distribution, Linux in a microVM, or Linux compiled to
WebAssembly with an arm64 emulator under it. Overview: [../layers.md](../layers.md).

`ikernel` is a static x86-64 Linux program that translates the guest's arm64 code itself.

Clauses are numbered so that tests and pull requests can cite them.

## Today

### CPU

- **S1. Instruction set.** x86-64-v3 (AVX2, BMI2, MOVBE) and `CMPXCHG16B`.
- **S2.** What the guest's processor can do is the translator's to say, not the substrate's:
  `kernel/guest_hwcap.h`.
- **S3. Writable and executable memory** for translated code, in ordinary private mappings.
- **S5. `CLOCK_MONOTONIC` without a system call** (the vDSO): the guest's time base is made of it
  (`kernel/commpage.cpp`, `kernel/counter.cpp`).

### Address space

- **S6. The guest's range is free.** `ikernel` maps the guest at the addresses the firmware
  expects (`kernel/vm.h`): from 4 GiB (`kGuestLo`) to 96 GiB, or 192 GiB for a Mac guest
  (`guest_hi()`), with the shared cache at `0x180000000` and the commpages just below
  `0x1000000000`. The substrate must allow `MAP_FIXED` mappings throughout that range,
  so a 39-bit user address space or larger.
- **S7. Page size 4 KiB or 16 KiB.** Guest pages are 16 KiB. `ikernel` handles a host with
  4 KiB pages.

### Faults

- **S8. `SIGSEGV` on the thread that faulted**, with its address in `si_addr` and the registers in
  `ucontext_t`, changeable: translated code and `ikernel`'s copies of guest memory go on from
  where `kernel/signals.cpp` sends them. System calls need nothing of the substrate: translated
  code calls `ikernel`.

### Processes and memory

- **S11. `fork` with copy-on-write**, and threads. Each iOS process is a Linux process;
  each iOS thread a Linux thread. `vfork`-style creation (`CLONE_VM | CLONE_VFORK`) is used
  for spawns.
- **S12. Shared memory that survives `fork`** and can be mapped by unrelated processes of
  the same user: `memfd_create`, and `MAP_SHARED` mappings of files in the scratch
  directory. The kernel state shared across processes lives in one such arena.
- **S13. The root's file system supports shared writable `mmap` of regular files.** A 9p
  share does not (`shm_open` then `mmap` fails with `EINVAL` and `launchd` aborts); in a
  virtual machine the root must be a block device or a file system with the same
  guarantee.
- **S14. Futexes on shared mappings** (`FUTEX_WAIT`/`FUTEX_WAKE`, without the private
  flag), for waits across processes.
- **S15. Memory calls**: `MAP_FIXED`, `MAP_FIXED_NOREPLACE`, `MAP_NORESERVE`, `mremap`,
  `mprotect`, and `madvise` with `MADV_DONTNEED`, `MADV_FREE`, `MADV_REMOVE`,
  `MADV_WIPEONFORK`.
- **S16. `/proc/self` and `/proc/PID`** for the process's own maps, and those of its
  children; `process_vm_readv` between processes of the same user.
- **S17. Process control**: `PR_SET_CHILD_SUBREAPER`, `PR_SET_PDEATHSIG`, `tgkill`.

### Files, sockets, events

- **S18. A POSIX file system for the root and the Data volume**, with hard links,
  symbolic links, extended attributes, and `renameat2`. Case sensitivity is the
  substrate's; `--casefold-volume` asks for a case-insensitive Data volume.
- **S19. Unix sockets with `SCM_RIGHTS` and `SO_PEERCRED`**, including `SOCK_SEQPACKET`.
  Mach fileports and the host links depend on them.
- **S20. `epoll` and `eventfd`**, on which `kqueue` is built, and `inotify`.
- **S21. IPv4 and IPv6 sockets** as the guest's network. There is no virtual network
  device: the guest's sockets are the substrate's.

### Optional, with a fallback in `ikernel`

- **S22.** `pidfd_open` and `pidfd_getfd` (a Unix socket relay stands in), `openat2`,
  `copy_file_range`, `MADV_POPULATE_READ`. Their absence must be `ENOSYS` (or `SIGSYS`
  under Android's filter), never a kill.

### What the substrate does not provide

- **S23. No privilege.** `ikernel` runs as an ordinary user: no root, no capabilities, no
  kernel module, no `ptrace` of other users' processes.
- **S24. No device nodes.** Display, sound, input, sensors and the GPU reach the guest over
  host links (L3), never through the substrate's `/dev`.

## Known substrates

| Substrate | State |
| --- | --- |
| Linux on x86-64, 5.13 or later | what the tests run on |
| WSL2 on Windows 11 | the aim; `ikernel` has not been run there yet |
