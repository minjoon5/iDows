// SPDX-License-Identifier: GPL-3.0-or-later

// What the guest's processor can do: the instructions the translator knows (cpu.h), whatever the
// host is. Those done in software (simd.h) are left out, so that programs
// that ask take their other path.
#pragma once
#include <cstdint>

namespace idroid::guest_hwcap {

struct Caps {
  bool fp16 = false;
  bool fhm = false;
  bool aes = true;
  bool pmull = true;
  bool sha1 = true;
  bool sha256 = true;
  bool sha512 = true;
  bool sha3 = true;
  bool crc32 = true;
  bool lse = true;
  bool lse2 = true;
  bool rdm = false;
  bool fcma = true;
  bool jscvt = false;
  bool flagm = false;
  bool flagm2 = false;
  bool dotprod = true;
  bool sb = true;
  bool frint = false;
  bool lrcpc = true;
  bool lrcpc2 = true;
  bool pauth = true;  // the instructions exist; an authentication never fails and signs nothing
  bool dpb = true;
  bool dpb2 = true;
  bool dit = true;
  bool i8mm = false;
  bool bf16 = false;
  bool ecv = false;
  bool afp = false;
  bool wfxt = false;
  bool bti = false;
};
inline constexpr Caps kCaps{};

}  // namespace idroid::guest_hwcap
