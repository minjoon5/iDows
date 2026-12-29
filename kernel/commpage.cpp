// SPDX-License-Identifier: GPL-3.0-or-later

// The commpages: the read-write one at 0xFFFFFC000 and the read-only one at 0xFFFFF4000
// (layout version 1). Offsets from xnu osfmk/arm/cpu_capabilities.h.
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <initializer_list>

#include "commpage.h"
#include "cpu_topo.h"
#include "guest_hwcap.h"
#include "log.h"
#include "signals.h"
#include "threads.h"
#include "quiescent.h"
#include "vm.h"

namespace idroid::commpage {
namespace {

template <typename T>
void put(uint8_t* page, uint32_t off, T v) {
  memcpy(page + off, &v, sizeof v);
}

const uint64_t host_rate = host_frequency();
const uint64_t boot_counter = host_ticks();

// _COMM_PAGE_CPU_QUIESCENT_COUNTER: how many times every CPU has been through the kernel.
// dispatch_once and os_once keep its value in a token whose work is done, and a later call
// turns the token into ~0, "done for everybody", once the counter has moved by four: no CPU
// can then still hold something it read before the work. Code that reads tokens itself takes
// any other value for "not done yet", so the counter has to move.
//
// Here it moves on guest traps, by one, each step at least 4 ms after the one before (quiescent.h).
// Four steps take at least 12 ms: longer than the slowest scheduler tick (10 ms, HZ=100). That each
// CPU that ran the process has been in the host's kernel by then is a rule of thumb, not a proof:
// a kernel with full dynticks may leave a CPU alone that has one thread to run.
constexpr uint32_t kQuiescentCounter = 0x180;

// The read-write commpage as ikernel sees it: the guest's own mapping is read-only. The pace lies
// behind the page, so that a fork's two sides, which share the page until one of them runs a
// program, share it too.
struct Shared {
  uint8_t page[vm::kPage];
  quiescent::Pace pace;
};
constexpr size_t kSharedSize = 2 * vm::kPage;
static_assert(sizeof(Shared) <= kSharedSize);
// Where it is mapped, for good: a new program's page comes in the old one's place, as a thread of
// the old program may be in the middle of a step.
Shared* g_shared = nullptr;

// The guest processor's features -> Darwin cpu_capabilities64.
uint64_t capabilities(int ncpu) {
  constexpr const guest_hwcap::Caps& hw = guest_hwcap::kCaps;
  uint64_t c = 0x100 /*AdvSIMD*/ | 0x200 /*AdvSIMD_HPFPCvt*/ | 0x400 /*Vfp*/ | 0x1000 /*Event*/ | 0x2000 /*FMA*/ |
               0x20 /*Cache64*/ | 0x80 /*FastThreadLocalStorage*/ | 0x800 /*UCNormalMemory*/;
  c |= static_cast<uint64_t>(ncpu & 0xFF) << 16;
  if (ncpu == 1) c |= 0x8000;
  if (hw.fp16) c |= 0x8;
  if (hw.fhm) c |= 0x4000;
  if (hw.aes) c |= 0x01000000;  // ARMv8 crypto
  if (hw.lse) c |= 0x02000000;
  if (hw.crc32) c |= 0x04000000;
  if (hw.sha512) c |= 0x80000000ull;
  if (hw.sha3) c |= 0x100000000ull;
  if (hw.fcma) c |= 0x200000000ull;
  if (hw.flagm) c |= 0x10000000000ull;
  if (hw.flagm2) c |= 0x20000000000ull;
  if (hw.dotprod) c |= 0x40000000000ull;
  if (hw.rdm) c |= 0x80000000000ull;
  if (hw.sb) c |= 0x200000000000ull;
  if (hw.frint) c |= 0x400000000000ull;
  if (hw.lrcpc) c |= 0x1000000000000ull;
  if (hw.lrcpc2) c |= 0x2000000000000ull;
  if (hw.jscvt) c |= 0x4000000000000ull;
  if (hw.pauth) c |= 0x8000000000000ull;
  if (hw.dpb) c |= 0x10000000000000ull;
  if (hw.dpb2) c |= 0x20000000000000ull;
  if (hw.lse2) c |= 0x40000000000000ull;
  if (hw.dit) c |= 0x200000000000000ull;
  // Never: SME/SME2, AMX, TPRO.
  return c;
}

}  // namespace

uint64_t frequency() { return kFrequency; }

const Scale host_scale = make_scale(host_rate);

uint64_t absolute_time() {
  return kFrequency + scale_ticks(host_ticks() - boot_counter, host_scale);
}

uint64_t wait_until(uint64_t deadline) {
  const uint64_t now = absolute_time();
  if (deadline <= now) return 0;
  const uint64_t ns = ticks_to_ns_saturating(deadline - now);
  const timespec ts = {static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
  threads::BlockingGuard bg;  // only a wait that sleeps gives up its worker slot
  if (nanosleep(&ts, nullptr) < 0 && errno == EINTR) return 14;  // KERN_ABORTED
  return 0;
}

void quiescent_tick() {
  auto& counter = *reinterpret_cast<std::atomic<uint64_t>*>(g_shared->page + kQuiescentCounter);
  quiescent::Claim step;
  if (quiescent::claim(counter, g_shared->pace, host_ticks(), host_rate, &step))
    quiescent::publish(counter, g_shared->pace, step, host_ticks);
}

void install() {
  const int fd = static_cast<int>(syscall(SYS_memfd_create, "ikernel-commpage", 1 /*MFD_CLOEXEC*/));
  void* shared = fd >= 0 && ftruncate(fd, kSharedSize) == 0
                     ? mmap(g_shared, kSharedSize, PROT_READ | PROT_WRITE, MAP_SHARED | (g_shared ? MAP_FIXED : 0), fd, 0)
                     : MAP_FAILED;
  if (shared == MAP_FAILED ||
      mmap(reinterpret_cast<void*>(vm::kCommpage), vm::kPage, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0) ==
          MAP_FAILED ||
      mmap(reinterpret_cast<void*>(vm::kCommpageRo), vm::kPage, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
    fatal("commpage map failed");
  close(fd);
  for (uint64_t addr : {vm::kCommpage, vm::kCommpageRo}) vm::mark(addr, vm::kPage, true);
  g_shared = static_cast<Shared*>(shared);
  g_shared->pace.store(host_ticks() & ~1ull, std::memory_order_relaxed);
  auto* rw = g_shared->page;
  auto* ro = reinterpret_cast<uint8_t*>(vm::kCommpageRo);
  int ncpu = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
  uint64_t caps = capabilities(ncpu);
  struct sysinfo si;
  sysinfo(&si);
  uint64_t mem = static_cast<uint64_t>(si.totalram) * si.mem_unit;
  const cpu_topo::Info& topo = cpu_topo::info();

  for (uint8_t* p : {rw, ro}) {
    memcpy(p + 0x000, "commpage 64-bit\0", 16);
    put<uint64_t>(p, 0x010, caps);
    put<uint16_t>(p, 0x01E, 3);                        // _COMM_PAGE_THIS_VERSION
    put<uint32_t>(p, 0x020, static_cast<uint32_t>(caps));
    put<uint8_t>(p, 0x022, static_cast<uint8_t>(ncpu));
    put<uint8_t>(p, 0x024, 14);                        // user page shift 32
    put<uint8_t>(p, 0x025, 14);                        // user page shift 64
    put<uint16_t>(p, 0x026, 64);                       // cache line
    put<uint8_t>(p, 0x02F, cpu_topo::cluster_count(topo));  // _COMM_PAGE_CPU_CLUSTERS
    put<uint8_t>(p, 0x034, static_cast<uint8_t>(ncpu));
    put<uint8_t>(p, 0x035, static_cast<uint8_t>(ncpu));
    put<uint8_t>(p, 0x036, static_cast<uint8_t>(ncpu));
    put<uint8_t>(p, 0x037, 14);                        // kernel page shift
    put<uint64_t>(p, 0x038, mem);
    put<uint32_t>(p, 0x080, 0xda33d83d);               // CPUFAMILY_ARM_BLIZZARD_AVALANCHE (A15)
    put<uint32_t>(p, 0x084, 0);                        // dev firmware: no
    cpu_topo::fill_cpu_to_cluster(topo, p + 0x200, 256);  // _COMM_PAGE_CPU_TO_CLUSTER
  }
  // The guest's counter register is absolute_time() itself (cpu.cpp).
  put<uint64_t>(rw, 0x088, 0);
  put<uint8_t>(rw, 0x090, 1);  // USER_TIMEBASE_SPEC
  put<uint8_t>(rw, 0x091, 0);                          // no continuous hw clock
  put<uint64_t>(rw, 0x098, 0);                         // continuous == absolute (no sleep)
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  const uint64_t wall_us = static_cast<uint64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
  put<uint64_t>(rw, 0x0A0, wall_us - absolute_time() / (kFrequency / 1000000));
  put<uint8_t>(rw, 0x0C8, 0);                          // no approximate time
  mprotect(ro, vm::kPage, PROT_READ);
  ILOG(kLoad, "commpage caps %#llx ncpu %d mem %llu timebase %llu/%llu",
       (unsigned long long)caps, ncpu, (unsigned long long)mem,
       (unsigned long long)kTimebaseNumer, (unsigned long long)kTimebaseDenom);
}

}  // namespace idroid::commpage
