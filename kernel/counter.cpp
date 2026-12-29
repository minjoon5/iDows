// SPDX-License-Identifier: GPL-3.0-or-later

#include "commpage.h"

#include <ctime>

namespace idroid::commpage {

uint64_t host_ticks() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t host_frequency() { return 1000000000; }

}  // namespace idroid::commpage
