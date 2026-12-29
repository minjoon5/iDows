// SPDX-License-Identifier: GPL-3.0-or-later

// The guest's processor: arm64 code translated to the host's by dynarmic. Guest memory is this
// process's own at the same addresses, so translated code reads and writes it directly. Each
// guest thread is a host thread that runs translated code until it stops for a system call, a
// fault, an instruction it does not know and a kick; the thread's registers are then in
// ThreadHost::fast_uc, ikernel does its work, and the translator goes on from there.
#pragma once
#include <csignal>
#include <cstddef>
#include <cstdint>

namespace idroid {
struct ThreadHost;
namespace vm {
struct Range;
}
}

namespace idroid::cpu {

struct Cpu;

// Before any other thread: nothing here may be made for the first time in a signal handler.
void init();
// A translator for the calling thread, whose block is `th` (a block taken over from a thread that
// ended brings that one's, with what it has translated).
void attach(ThreadHost* th);
// Before the block of a thread that is gone is given back.
void discard(ThreadHost* th);
// Runs guest code from th->fast_uc. Called again from ikernel's work for the thread (an exec), it
// drops that work and goes on from the registers as they are now.
[[noreturn]] void run(ThreadHost* th);

// Makes the thread leave translated code soon, for guest_service (signals.h). Any thread, and
// signal handlers.
void kick(ThreadHost* th);

// In the host's SIGSEGV handler: whether the fault is of an access of translated code. *pc and *sp,
// the host's registers, are then changed to go on in a function that does the access again.
// tagged: the access is one that this processor refuses whatever is mapped, and is from now on done
// by that function without a fault.
bool handle_fault(uint64_t* pc, uint64_t* sp, bool tagged);
// Whether the calling thread was in translated code, or translating.
bool running();

// The guest code at [addr, addr + len) changed or went away: no thread of the process goes on with
// its translation.
void invalidate(uint64_t addr, uint64_t len);

// The process has none of the guest code it had (an exec), or not what others have of it.
void reset();

// Translations are the process's, but those of the shared cache's code are one for all processes
// that have the cache: 100 processes would make 100 copies otherwise, each for itself. share says
// that this process has it, in `ranges`; the pages of the addresses in `varying` are not the same
// in every process, and are left out. changes says that the process is about to have its own copy
// of some of it, which ends it for this process.
void share(const vm::Range* ranges, int n, const uint64_t* varying, int nvarying);
void changes(uint64_t addr, uint64_t len);

// --translations FILE: those shared translations are kept in it from one boot to the next. The
// first process reads it before its first share (keep_translations), if it was written by this
// very program on this processor for the cache that `cache` stands for, and starts a process of the
// host's that writes it as translations are added, for as long as the first one lives.
extern const char* g_translations;
void keep_translations(uint64_t cache);

void before_fork();
void after_fork(bool child);

}  // namespace idroid::cpu
