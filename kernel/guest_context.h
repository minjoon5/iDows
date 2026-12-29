// SPDX-License-Identifier: GPL-3.0-or-later

// An arm64 guest thread's registers, as ikernel reads and changes them while the thread's
// translator (cpu.h) stands still: in a system call, at a fault, for a signal.
#pragma once
#include <cstdint>

namespace idroid {

struct GuestRegisters {
  uint64_t regs[31];
  uint64_t sp;
  uint64_t pc;
  uint64_t pstate;  // N, Z, C and V at bits 31 to 28
  alignas(16) unsigned __int128 vregs[32];
  uint32_t fpsr;
  uint32_t fpcr;
};

struct GuestContext {
  GuestRegisters uc_mcontext;
};

}  // namespace idroid
