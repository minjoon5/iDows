// SPDX-License-Identifier: GPL-3.0-or-later

// What the two halves of the probe have at the start of the shared memory.
#pragma once
#include <stdint.h>

#define PROBE_SIZE (1ull << 30)       // as much as the GPU host's surface RAM
#define PROBE_BULK (64ull << 20)      // where the bulk of the checks is
#define PROBE_BULK_SIZE (64ull << 20)
#define PROBE_ROUNDS 200000
#define PROBE_WAKES 2000
#define PROBE_PORT 50991

struct Probe {
  alignas(64) volatile uint32_t ping;   // Linux writes
  alignas(64) volatile uint32_t pong;   // Windows writes
  alignas(64) volatile uint32_t stage;  // Windows: what it has done
};
enum { kFromLinux = 0x1d05a11c, kFromWindows = 0x3b0a7e55, kFromGpu = 0x6709c0de };
