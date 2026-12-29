// SPDX-License-Identifier: GPL-3.0-or-later

// What gpu-host in WSL and gpu-device.exe on Windows share: the graphics device is on Windows,
// where the GPU's driver is, and its memory is in WSL's shared memory (a virtiofs mount whose
// files are named sections on Windows: spikes/winshare), so that both reach it in place.
//
// Three files: the device's region, the surfaces' memory, and this one, the control page. Calls
// go one way in a ring and interrupts the other in a word; both sides look at the memory for a
// while after the last thing happened, then sleep in the socket, and a byte over that wakes them
// (some 0.3 ms: a word in the memory is 0.2 us).
#pragma once
#include <atomic>
#include <cstdint>

namespace bridge {

constexpr uint32_t kMagic = 0x42776f44;  // 'DowB'
constexpr uint32_t kVersion = 1;
constexpr uint64_t kControlSize = 1ull << 20;
constexpr uint64_t kRegionSize = 1ull << 30;  // the device's, which it checks
constexpr uint32_t kRing = 4096;
constexpr uint32_t kCalls = 32;
constexpr uint32_t kCallBytes = 8192;
constexpr uint32_t kSpinUs = 300;

enum Op : uint32_t {
  kWrite = 1,      // offset, value; no answer
  kWriteWait,      // the same, answered once the device's call returns
  kRead,           // offset: the value
  kTextureSize,    // data, size: the status, data
  kQuiesce,        // milliseconds: 1 if clean
};

struct Call {
  alignas(64) std::atomic<uint32_t> done;
  uint32_t answer;
  uint32_t size;      // of the data, in; its room, out
  uint32_t room;
  uint8_t data[kCallBytes];
};

struct Entry {
  uint32_t op, a, b, call;
};

struct Control {
  uint32_t magic, version;
  uint64_t ram_physical, ram_length;  // the surfaces' memory in the device's map
  uint64_t region_length;             // Windows: the device's
  alignas(64) std::atomic<uint32_t> state;  // Windows: 0 starting, 1 the device is there, 2 there is none
  uint32_t status;                          // of its making
  alignas(64) std::atomic<uint32_t> posted;  // Linux: entries
  alignas(64) std::atomic<uint32_t> taken;   // Windows
  alignas(64) std::atomic<uint32_t> device_sleeps;
  alignas(64) std::atomic<uint32_t> raised;  // Windows: interrupt vectors, a bit each
  alignas(64) std::atomic<uint32_t> host_sleeps;
  Entry ring[kRing];
  Call calls[kCalls];
};
static_assert(sizeof(Control) <= kControlSize);
static_assert(std::atomic<uint32_t>::is_always_lock_free);

// Waits for `ready` for `spin_us`, and says whether it came.
template <typename Ready, typename Now>
bool spin(Ready ready, Now now_us, uint32_t spin_us) {
  if (ready()) return true;
  const uint64_t end = now_us() + spin_us;
  do {
    for (int i = 0; i < 64; i++) {
      if (ready()) return true;
      __builtin_ia32_pause();
    }
  } while (now_us() < end);
  return false;
}

}  // namespace bridge
