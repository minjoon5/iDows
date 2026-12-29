// SPDX-License-Identifier: GPL-3.0-or-later

// Where presented surfaces go without a copy, as gpu-host asks of it. On Linux there is no such
// place yet: `start` says so, and the panel's pictures go over the panel link (ikernel reads each
// swap's surface back).
#pragma once
#include <chrono>
#include <cstdint>
#include <string>

#include "gpu_link.h"

class DisplayOut {
 public:
  using Shown = idroid::gpulink::Shown;

  explicit DisplayOut(void (*say)(const char* fmt, ...)) : say_(say) {}
  bool start(uint32_t, uint32_t, const std::string&) {
    say_("no display link on this system: the panel link has the pictures");
    return false;
  }
  int64_t display_period_ns() const { return 0; }
  bool showing() const { return false; }
  bool wait_until_showing(std::chrono::milliseconds) { return false; }
  void set_release_callback(void (*)(void*, uint64_t, uint64_t), void*, bool (*)(void*, uint64_t) = nullptr) {}
  void set_showing_callback(void (*)(void*, bool), void*) {}
  bool defer_release(uint64_t, uint64_t, uint64_t) { return false; }
  void begin_unname(uint64_t) {}
  void end_unname(uint64_t) {}
  void note_presented(uint32_t, uint64_t = 0) {}
  void forget_presented(uint32_t) {}
  void note_drawn(uint32_t) {}
  int take_shown(Shown*, int, uint64_t, unsigned) { return 0; }
  void hide() {}

 private:
  void (*say_)(const char* fmt, ...);
};
