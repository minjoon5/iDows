// SPDX-License-Identifier: GPL-3.0-or-later

#include "cpu.h"

#include <cpuid.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <csetjmp>
#include <cstring>
#include <memory>
#include <optional>
#include <array>
#include <atomic>
#include <vector>

#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/interface/A64/config.h"

#include "commpage.h"
#include "lock.h"
#include "log.h"
#include "proc.h"
#include "routines.h"
#include "signals.h"
#include "simd.h"
#include "vm.h"

namespace idows::cpu {
namespace A64 = Dynarmic::A64;
using Dynarmic::HaltReason;

namespace {

constexpr HaltReason kStop = HaltReason::UserDefined1;  // for ikernel: Cpu::stop says what for
constexpr HaltReason kKick = HaltReason::UserDefined2;

// Pages of the guest's that some translation was made of, in this process or the one it was
// forked from: unmapping any other page has no translation to drop.
constexpr uint64_t kPages = vm::kGuestHiMax / vm::kPage;
std::atomic<uint64_t> g_translated[kPages / 64 + 1];

bool g_shared;  // the process has the shared cache as every other does
std::vector<A64::CodeRange> g_shared_ranges;

uint64_t g_pacga_key[2];  // of this boot: every process is a fork of the first

void note_translated(uint64_t addr) {
  const uint64_t page = addr / vm::kPage;
  auto& word = g_translated[page / 64];
  const uint64_t bit = 1ull << (page % 64);
  if (!(word.load(std::memory_order_relaxed) & bit)) word.fetch_or(bit);
}

bool any_translated(uint64_t lo, uint64_t hi) {
  for (uint64_t page = lo / vm::kPage, end = (hi + vm::kPage - 1) / vm::kPage; page < end;) {
    const uint64_t word = g_translated[page / 64].load();
    if (!word) {
      page = (page / 64 + 1) * 64;
      continue;
    }
    if (word >> (page % 64) & 1) return true;
    ++page;
  }
  return false;
}

}  // namespace

struct Cpu final : A64::UserCallbacks {
  ThreadHost* th = nullptr;
  std::unique_ptr<A64::Jit> jit;
  jmp_buf loop;
  bool in_loop = false;
  volatile sig_atomic_t running = 0;

  enum class Stop { kNone, kCall, kFault, kInstruction, kBreakpoint };
  Stop stop = Stop::kNone;
  std::optional<uint64_t> stop_pc;  // where the registers do not say it
  siginfo_t fault{};

  void halt(Stop why, std::optional<uint64_t> pc = {}) {
    if (stop != Stop::kNone) return;
    stop = why;
    stop_pc = pc;
    jit->HaltExecution(why == Stop::kFault ? HaltReason::MemoryAbort : kStop);
  }

  // ---- memory: reached when a direct access faulted and ikernel had no page to give it ----

  // The top byte of an address is not looked at on arm64. With it set, the address is not one of
  // the host's, which faults without saying where.
  static uint64_t untagged(uint64_t addr) { return addr & ((1ull << 56) - 1); }

  void memory_fault(uint64_t addr) {
    if (stop != Stop::kNone) return;
    fault = t_guest_word_fault;
    if (fault.si_code == SI_KERNEL || fault.si_signo == 0) {  // not a canonical address
      fault.si_signo = SIGSEGV;
      fault.si_code = SEGV_MAPERR;
      fault.si_addr = reinterpret_cast<void*>(addr);
    }
    halt(Stop::kFault);
  }

  template <class T>
  T read(uint64_t addr) {
    T v{};
    t_guest_word_fault.si_signo = 0;
    if (idows_guest_write(&v, reinterpret_cast<const void*>(untagged(addr)), sizeof v) != 0) memory_fault(addr);
    return v;
  }
  template <class T>
  void write(uint64_t addr, const T& v) {
    t_guest_word_fault.si_signo = 0;
    if (idows_guest_write(reinterpret_cast<void*>(untagged(addr)), &v, sizeof v) != 0) memory_fault(addr);
  }

  uint8_t MemoryRead8(uint64_t a) override { return read<uint8_t>(a); }
  uint16_t MemoryRead16(uint64_t a) override { return read<uint16_t>(a); }
  uint32_t MemoryRead32(uint64_t a) override { return read<uint32_t>(a); }
  uint64_t MemoryRead64(uint64_t a) override { return read<uint64_t>(a); }
  A64::Vector MemoryRead128(uint64_t a) override { return read<A64::Vector>(a); }
  void MemoryWrite8(uint64_t a, uint8_t v) override { write(a, v); }
  void MemoryWrite16(uint64_t a, uint16_t v) override { write(a, v); }
  void MemoryWrite32(uint64_t a, uint32_t v) override { write(a, v); }
  void MemoryWrite64(uint64_t a, uint64_t v) override { write(a, v); }
  void MemoryWrite128(uint64_t a, A64::Vector v) override { write(a, v); }

  // A store-exclusive compares and swaps the value its load-exclusive read.
  template <class T, class Swap>
  bool exclusive(uint64_t addr, T value, T expected, Swap swap) {
    t_guest_word_fault.si_signo = 0;
    const int r = swap(reinterpret_cast<T*>(untagged(addr)), &expected, value);
    if (r < 0) memory_fault(addr);
    return r > 0;
  }
  bool MemoryWriteExclusive8(uint64_t a, uint8_t v, uint8_t e) override { return exclusive(a, v, e, idows_guest_cas8); }
  bool MemoryWriteExclusive16(uint64_t a, uint16_t v, uint16_t e) override { return exclusive(a, v, e, idows_guest_cas16); }
  bool MemoryWriteExclusive32(uint64_t a, uint32_t v, uint32_t e) override { return exclusive(a, v, e, idows_guest_cas32); }
  bool MemoryWriteExclusive64(uint64_t a, uint64_t v, uint64_t e) override { return exclusive(a, v, e, idows_guest_cas64); }
  bool MemoryWriteExclusive128(uint64_t a, A64::Vector v, A64::Vector e) override {
    return exclusive(a, v, e, [](A64::Vector* at, A64::Vector* want, const A64::Vector& next) {
      return idows_guest_cas128(at, want, &next);
    });
  }
  void MemoryAtomicFault(uint64_t addr) override {
    // Another thread may have mapped the page since: a compare and swap that changes nothing says
    // whether the instruction, run again, would fault as well.
    t_guest_word_fault.si_signo = 0;
    uint8_t seen = 0;
    if (untagged(addr) == addr && idows_guest_cas8(reinterpret_cast<uint8_t*>(addr), &seen, seen) >= 0) {
      halt(Stop::kFault);
      fault.si_signo = 0;  // nothing to report
      return;
    }
    memory_fault(addr);
  }

  std::optional<uint32_t> MemoryReadCode(uint64_t addr) override {
    uint32_t insn;
    if (!vm::range_in_guest(addr, 4) ||
        idows_guest_write(&insn, reinterpret_cast<const void*>(addr), sizeof insn) != 0)
      return std::nullopt;
    note_translated(addr);
    return insn;
  }

  // ---- what stops the translator ----

  void CallSVC(uint32_t) override {
    const auto call = static_cast<int32_t>(jit->GetRegister(16));
    if (call == -3 || call == -4) {  // mach_absolute_time, mach_continuous_time: they always return
      jit->SetRegister(0, commpage::absolute_time());
      return;
    }
    halt(Stop::kCall);
  }

  // An instruction that neither the translator nor Emulation knows. CASP is done here.
  void InterpreterFallback(uint64_t pc, size_t) override {
    uint32_t insn;
    if (idows_guest_write(&insn, reinterpret_cast<const void*>(pc), sizeof insn) != 0) return halt(Stop::kInstruction, pc);
    const unsigned rd = insn & 31, rn = insn >> 5 & 31, rm = insn >> 16 & 31;
    if ((insn & 0xbfa07c00u) == 0x08207c00u && !(rm & 1) && !(rd & 1)) {
      if (!casp(insn, rm, rd, rn == 31 ? jit->GetSP() : jit->GetRegister(rn))) return;
    } else {
      return halt(Stop::kInstruction, pc);
    }
    jit->SetPC(pc + 4);
  }

  uint64_t x(unsigned r) const { return r == 31 ? 0 : jit->GetRegister(r); }
  void set_x(unsigned r, uint64_t v) { if (r != 31) jit->SetRegister(r, v); }

  // CASP{A,L,AL} <s>, <s+1>, <t>, <t+1>, [addr]
  bool casp(uint32_t insn, unsigned s, unsigned t, uint64_t addr) {
    int r;
    t_guest_word_fault.si_signo = 0;
    if (insn & 0x40000000u) {
      alignas(16) uint64_t want[2] = {x(s), x(s + 1)};
      alignas(16) const uint64_t next[2] = {x(t), x(t + 1)};
      r = idows_guest_cas128(reinterpret_cast<void*>(untagged(addr)), want, next);
      if (r >= 0) set_x(s, want[0]), set_x(s + 1, want[1]);
    } else {
      uint64_t want = x(s + 1) << 32 | static_cast<uint32_t>(x(s));
      r = idows_guest_cas64(reinterpret_cast<uint64_t*>(untagged(addr)), &want, x(t + 1) << 32 | static_cast<uint32_t>(x(t)));
      if (r >= 0) set_x(s, static_cast<uint32_t>(want)), set_x(s + 1, want >> 32);
    }
    if (r < 0) memory_fault(addr);
    return r >= 0;
  }

  // ---- instructions on registers alone that the translator does not know ----

  // PACGA's code is the processor's own affair: a keyed hash in the upper half of the result, the
  // same wherever the same two values are signed. Libraries check their own data with it.
  static void pacga(A64::EmulationState& s, uint32_t insn, const void*) {
    const auto mix = [](uint64_t a, uint64_t b) {
      const auto wide = static_cast<unsigned __int128>(a) * b;
      return static_cast<uint64_t>(wide) ^ static_cast<uint64_t>(wide >> 64);
    };
    const unsigned d = insn & 31, n = insn >> 5 & 31, m = insn >> 16 & 31;
    const uint64_t value = n == 31 ? 0 : s.x[n], modifier = m == 31 ? s.sp : s.x[m];
    const uint64_t h = mix(value ^ g_pacga_key[0], modifier ^ g_pacga_key[1]);
    if (d != 31) s.x[d] = mix(h ^ g_pacga_key[0], value + 0x9e3779b97f4a7c15ull) & 0xffffffff00000000ull;
  }

  static void vectors(A64::EmulationState& s, uint32_t insn, const void* what) {
    simd::State state{s.x, reinterpret_cast<uint64_t(*)[2]>(s.v), s.fpcr, s.nzcv};
    reinterpret_cast<simd::Instruction>(what)(state, insn);
    s.nzcv = state.nzcv;
    s.fpsr = state.fpsr;
  }

  A64::Emulator Emulation(uint32_t insn) override {
    if ((insn & 0xffe0fc00u) == 0x9ac03000u) return {pacga, nullptr};
    if (const auto what = simd::find(insn)) return {vectors, reinterpret_cast<const void*>(what)};
    return {};
  }

  // (Not where the process has its own copy of some of the cache's code: it may have changed them.)
  A64::Routine RoutineAt(uint64_t pc) override { return g_shared ? routines::at(pc) : nullptr; }

  void ExceptionRaised(uint64_t pc, A64::Exception e) override {
    switch (e) {
      case A64::Exception::WaitForInterrupt:
      case A64::Exception::WaitForEvent:
      case A64::Exception::SendEvent:
      case A64::Exception::SendEventLocal:
      case A64::Exception::Yield:
        return;
      case A64::Exception::Breakpoint:
        return halt(Stop::kBreakpoint, pc);
      case A64::Exception::NoExecuteFault:
        fault = {};
        fault.si_signo = SIGSEGV;
        fault.si_code = SEGV_MAPERR;
        fault.si_addr = reinterpret_cast<void*>(pc);
        return halt(Stop::kFault, pc);
      default:
        return halt(Stop::kInstruction, pc);
    }
  }

  void InstructionCacheOperationRaised(A64::InstructionCacheOperation op, uint64_t addr) override {
    constexpr uint64_t kLine = 64;
    if (op == A64::InstructionCacheOperation::InvalidateByVAToPoU) invalidate(addr & ~(kLine - 1), kLine);
    else invalidate(0, vm::kGuestHiMax);
  }

  void AddTicks(uint64_t) override {}
  uint64_t GetTicksRemaining() override { return UINT64_MAX >> 1; }
  uint64_t GetCNTPCT() override { return commpage::absolute_time(); }

  // ---- registers ----

  void save(GuestRegisters& m) const {
    const auto regs = jit->GetRegisters();
    memcpy(m.regs, regs.data(), sizeof m.regs);
    m.sp = jit->GetSP();
    m.pc = jit->GetPC();
    m.pstate = jit->GetPstate();
    const auto vectors = jit->GetVectors();
    static_assert(sizeof vectors == sizeof m.vregs);
    memcpy(m.vregs, vectors.data(), sizeof m.vregs);
    m.fpsr = jit->GetFpsr();
    m.fpcr = jit->GetFpcr();
  }

  void load(const GuestRegisters& m) {
    std::array<uint64_t, 31> regs;
    memcpy(regs.data(), m.regs, sizeof m.regs);
    jit->SetRegisters(regs);
    jit->SetSP(m.sp);
    jit->SetPC(m.pc);
    jit->SetPstate(static_cast<uint32_t>(m.pstate) & 0xf0000000u);
    std::array<A64::Vector, 32> vectors;
    memcpy(vectors.data(), m.vregs, sizeof m.vregs);
    jit->SetVectors(vectors);
    jit->SetFpsr(m.fpsr);
    jit->SetFpcr(m.fpcr);
  }
};

namespace {

// Every translator of the process, also of threads that ended and whose block waits for the next.
constexpr size_t kMaxCpus = 4096;
Lock g_cpus_lock;
Cpu* g_cpus[kMaxCpus];
size_t g_ncpus;  // slots from here on were never used

bool known(const Cpu* c) {
  Hold hold(g_cpus_lock);
  for (size_t i = 0; i < g_ncpus; ++i)
    if (g_cpus[i] == c) return true;
  return false;
}

// What every thread's has: translated code is not of one thread, nor of one process.
A64::UserConfig config(Cpu* c) {
  A64::UserConfig conf;
  conf.callbacks = c;
  conf.fastmem_pointer = 0;
  conf.fastmem_address_space_bits = 64;
  conf.fastmem_exclusive_access = true;
  conf.optimizations = Dynarmic::all_safe_optimizations | Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
  conf.unsafe_optimizations = true;
  conf.check_halt_on_memory_access = true;  // a fault finds every register as it was
  conf.define_unpredictable_behaviour = true;
  conf.enable_cycle_counting = false;
  conf.wall_clock_cntpct = true;
  conf.cntfrq_el0 = static_cast<uint32_t>(commpage::frequency());
  return conf;
}

Cpu* make(ThreadHost* th) {
  auto* c = new Cpu;
  Hold hold(g_cpus_lock);
  size_t id = 0;
  while (id < g_ncpus && g_cpus[id]) ++id;
  if (id == kMaxCpus) fatal("more than %zu guest threads", kMaxCpus);
  auto conf = config(c);
  conf.tpidrro_el0 = &th->tsd;
  conf.tpidr_el0 = &th->cpu_register;
  c->jit = std::make_unique<A64::Jit>(conf);
  g_cpus[id] = c;
  if (id == g_ncpus) ++g_ncpus;
  return c;
}

}  // namespace

void init() {
  // (The table of functions is all that is taken of the callbacks here.)
  A64::Jit::Prepare(config(new Cpu));
  if (getrandom(g_pacga_key, sizeof g_pacga_key, 0) != sizeof g_pacga_key) fatal("getrandom: errno %d", errno);
}

void attach(ThreadHost* th) {
  // (A block of the parent's may have one that is not this process's: after_fork.)
  if (!th->cpu || !known(th->cpu)) __atomic_store_n(&th->cpu, make(th), __ATOMIC_RELEASE);
  Cpu& c = *th->cpu;
  c.th = th;
  c.in_loop = false;
  c.running = 0;
  c.stop = Cpu::Stop::kNone;
  c.jit->ClearHalt(kKick | kStop | HaltReason::MemoryAbort);
}

void discard(ThreadHost* th) {
  Cpu* const c = th->cpu;
  if (!c || !known(c)) return;
  {
    Hold hold(g_cpus_lock);
    for (size_t i = 0; i < g_ncpus; ++i)
      if (g_cpus[i] == c) g_cpus[i] = nullptr;
  }
  delete c;
}

void run(ThreadHost* th) {
  Cpu& c = *th->cpu;
  if (c.in_loop) _longjmp(c.loop, 1);
  c.in_loop = true;
  _setjmp(c.loop);
  GuestContext* const uc = &th->fast_uc;
  c.load(uc->uc_mcontext);
  for (;;) {
    c.stop = Cpu::Stop::kNone;
    c.running = 1;
    const HaltReason why = c.jit->Run();
    c.running = 0;
    if (c.stop == Cpu::Stop::kNone && !Dynarmic::Has(why, kKick)) continue;
    auto& m = uc->uc_mcontext;
    c.save(m);
    if (c.stop != Cpu::Stop::kNone && c.stop_pc) m.pc = *c.stop_pc;
    siginfo_t si{};
    si.si_addr = reinterpret_cast<void*>(m.pc);
    switch (c.stop) {
      case Cpu::Stop::kNone: break;
      case Cpu::Stop::kCall: guest_call(th, uc); break;
      case Cpu::Stop::kFault:
        if (c.fault.si_signo) guest_fault(th, uc, c.fault);
        break;
      case Cpu::Stop::kInstruction:
        si.si_signo = SIGILL;
        si.si_code = ILL_ILLOPC;
        guest_fault(th, uc, si);
        break;
      case Cpu::Stop::kBreakpoint:
        si.si_signo = SIGTRAP;
        si.si_code = TRAP_BRKPT;
        guest_fault(th, uc, si);
        break;
    }
    if (Dynarmic::Has(why, kKick)) guest_service(th, uc);
    c.load(m);
  }
}

void kick(ThreadHost* th) {
  if (Cpu* c = __atomic_load_n(&th->cpu, __ATOMIC_ACQUIRE)) c->jit->HaltExecution(kKick);
}

bool running() {
  const ThreadHost* th = self_thread();
  return th && th->cpu && th->cpu->running;
}

bool handle_fault(uint64_t* pc, uint64_t* sp, bool tagged) {
  if (!running()) return false;
  uint64_t ret;
  if (!A64::Jit::HandleFault(pc, &ret, tagged)) return false;
  *sp -= 8;
  memcpy(reinterpret_cast<void*>(*sp), &ret, 8);
  return true;
}

void invalidate(uint64_t addr, uint64_t len) {
  const uint64_t hi = addr + len < addr || addr + len > vm::kGuestHiMax ? vm::kGuestHiMax : addr + len;
  if (addr < hi && any_translated(addr, hi)) A64::Jit::InvalidateCacheRange(addr, hi - addr);
}

void reset() {
  if (g_shared) A64::Jit::SetShared({});
  else A64::Jit::ClearCache();
  g_shared = false;
}

void share(const vm::Range* ranges, int n, const uint64_t* varying, int nvarying) {
  for (int i = 0; i < nvarying; ++i) A64::Jit::SetVarying(varying[i]);
  std::vector<A64::CodeRange> code;
  for (int i = 0; i < n; ++i) code.push_back({ranges[i].lo, ranges[i].hi});
  g_shared_ranges = code;
  g_shared = true;
  A64::Jit::SetShared(std::move(code));
}

const char* g_translations;

namespace {

uint64_t mix(uint64_t h, uint64_t word) {
  h = (h ^ word) * 0x9E3779B97F4A7C15;
  return h ^ (h >> 29);
}

// This program, which translated code calls functions of, and what the translator asks of the
// processor.
uint64_t program_and_processor(uint64_t h) {
  const int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  static uint64_t words[1 << 13];
  ssize_t n;
  while ((n = read(fd, words, sizeof words)) > 0) {
    for (ssize_t i = 0; i < n / 8; ++i) h = mix(h, words[i]);
    h = mix(h, static_cast<uint64_t>(n));
  }
  close(fd);
  if (n < 0) return 0;
  unsigned a, b, c, d;
  for (unsigned leaf : {1u, 7u, 0x80000001u}) {
    for (unsigned sub = 0; sub < (leaf == 7 ? 2u : 1u); ++sub) {
      if (!__get_cpuid_count(leaf, sub, &a, &b, &c, &d)) continue;
      if (leaf == 1) b = 0;  // which processor of the machine this is
      h = mix(mix(h, uint64_t{a} << 32 | b), uint64_t{c} << 32 | d);
    }
  }
  return h ? h : 1;
}

// Writes a file of some gigabytes, so not for every few blocks: soon where much is new, else seldom, and
// once more when iOS has ended. scripts/device.sh lets the process of this name finish that.
[[noreturn]] void write_translations(uint64_t key, uint64_t kept, pid_t parent) {
  constexpr int kLook = 30, kSeldom = 600;
  prctl(PR_SET_NAME, "translations");
  for (int since = 0;; since += kLook) {
    bool last = false;
    for (int i = 0; i < kLook && !last; ++i) {
      sleep(1);
      last = getppid() != parent;
    }
    const uint64_t now = A64::Jit::Stats().shared_blocks;
    const uint64_t added = now - kept;
    if (last && added < 1000) _exit(0);
    if (!last && (added < 10000 || (added < now / 5 && since < kSeldom))) continue;
    if (!A64::Jit::SaveShared(g_translations, key, last)) {
      logf("ikernel: translations not written to %s: errno %d", g_translations, errno);
      _exit(1);
    }
    if (last) _exit(0);
    kept = now;
    since = 0;
  }
}

}  // namespace

void keep_translations(uint64_t cache) {
  static bool done;
  if (!g_translations || done) return;
  done = true;
  const uint64_t key = program_and_processor(cache);
  if (!key) return;
  const bool there = A64::Jit::RestoreShared(g_translations, key);
  const uint64_t blocks = A64::Jit::Stats().shared_blocks;
  if (there) logf("ikernel: %llu translations of an earlier boot", static_cast<unsigned long long>(blocks));
  // (This process may have threads: the child does nothing that takes a lock of the library's.)
  const pid_t parent = getpid();
  const pid_t child = static_cast<pid_t>(syscall(SYS_fork));
  if (child != 0) return;
  syscall(SYS_setpriority, 0, 0, 10);
  syscall(SYS_close_range, 3u, ~0u, 0u);
  write_translations(key, blocks, parent);
}

void changes(uint64_t addr, uint64_t len) {
  if (!g_shared) return;
  for (const auto& r : g_shared_ranges)
    if (addr < r.end && r.begin < addr + len) return reset();
}

void before_fork() {
  g_cpus_lock.lock();
  A64::Jit::BeforeFork();
}

void after_fork(bool child) {
  Cpu* const own = self_thread() ? self_thread()->cpu : nullptr;
  A64::Jit::AfterFork(child, own ? own->jit.get() : nullptr);
  if (child) {
    // The other threads are not here. Their memory is the parent's until written, and is not given
    // back.
    for (size_t i = 0; i < g_ncpus; ++i)
      if (g_cpus[i] != own) g_cpus[i] = nullptr;
  }
  g_cpus_lock.unlock();
}

}  // namespace idows::cpu

using idows::GuestContext;
using idows::ThreadHost;

extern "C" void idows_enter_guest_regs(const uint64_t* regs) {
  ThreadHost* th = idows::self_thread();
  auto& m = th->fast_uc.uc_mcontext;
  m = {};
  for (int i = 0; i < 8; ++i) m.regs[i] = regs[i];
  m.sp = regs[8];
  m.pc = regs[9];
  m.regs[18] = regs[10];
  idows::cpu::run(th);
}

extern "C" void idows_enter_guest_state(const uint64_t* state) {
  ThreadHost* th = idows::self_thread();
  auto& m = th->fast_uc.uc_mcontext;
  m = {};
  for (int i = 0; i < 31; ++i) m.regs[i] = state[i];
  m.sp = state[31];
  m.pc = state[32];
  m.pstate = state[33] & 0xf0000000u;
  idows::cpu::run(th);
}
