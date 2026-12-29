// SPDX-License-Identifier: GPL-3.0-or-later

// For host tests that link files of the kernel without the translator and the guest's threads.
#include "../../kernel/cpu.h"
#include "../../kernel/signals.h"

namespace idroid {
[[gnu::weak]] ThreadHost* self_thread() {
  static thread_local ThreadHost block{};
  return &block;
}
namespace cpu {
[[gnu::weak]] void attach(ThreadHost*) {}
[[gnu::weak]] void discard(ThreadHost*) {}
[[gnu::weak]] void kick(ThreadHost*) {}
[[gnu::weak]] void invalidate(uint64_t, uint64_t) {}
[[gnu::weak]] void reset() {}
[[gnu::weak]] void share(const vm::Range*, int, const uint64_t*, int) {}
[[gnu::weak]] void changes(uint64_t, uint64_t) {}
}  // namespace cpu
}  // namespace idroid
