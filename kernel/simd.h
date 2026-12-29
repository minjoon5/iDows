// SPDX-License-Identifier: GPL-3.0-or-later

// Instructions on registers alone that the translator (dynarmic) does not know, done in
// software: all of half-precision arithmetic (FEAT_FP16), which the firmware's cache uses without
// asking, its multiply to single precision (FEAT_FHM), the rounding doubling multiplies
// (FEAT_RDM), matrices of bytes (FEAT_I8MM), JavaScript's conversion (FEAT_JSCVT), rounding to an
// integer's range (FEAT_FRINTTS), SETF8 and SETF16, and saturating instructions that were always
// there. Written from the Arm
// Architecture Reference Manual's description of each.
#pragma once
#include <cstdint>

namespace idroid::simd {

struct State {
  uint64_t* x;        // x0 to x30
  uint64_t (*v)[2];   // v0 to v31
  uint32_t fpcr;
  uint32_t nzcv;      // in bits 31 to 28; an instruction that sets the flags changes it
  uint32_t fpsr = 0;  // the bits the instruction raised
};

using Instruction = void (*)(State&, uint32_t insn);

// What does `insn`, null where nothing here does. It is run with the host's default floating-point
// environment.
Instruction find(uint32_t insn);

}  // namespace idroid::simd
