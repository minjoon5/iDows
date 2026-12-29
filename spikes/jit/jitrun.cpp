// SPDX-License-Identifier: GPL-3.0-or-later

// Runs a static arm64 Linux program on an x86-64 Linux host through dynarmic, the way an
// x86-64 ikernel would run iOS code: guest memory is the process's own at the same addresses,
// each guest thread is a host thread, and `svc` is a direct call
// into this program. Linux programs stand in for iOS ones, which need the firmware.
//
//   jitrun [--stats] [--precise] [--tbi] PROGRAM [ARG...]
//
// --precise  keeps the guest's registers exact at every memory access, as reporting a fault
//            to the guest needs
// --tbi      ignores the top byte of an address, as arm64 does
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <elf.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <memory>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>

#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/interface/A64/config.h"
#include "dynarmic/interface/exclusive_monitor.h"

#include "../../kernel/simd.h"

namespace A64 = Dynarmic::A64;
using Dynarmic::HaltReason;

namespace {

bool g_stats, g_precise, g_tbi;
std::atomic<uint64_t> g_insns, g_threads, g_fallbacks, g_svcs;
std::atomic<int> g_ids;
constexpr int kMaxThreads = 4096;
Dynarmic::ExclusiveMonitor g_monitor{kMaxThreads};
const uint64_t g_page = 4096;

template <class T>
T load(uint64_t a) {
  T v;
  memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
  return v;
}
template <class T>
void store(uint64_t a, T v) {
  memcpy(reinterpret_cast<void*>(a), &v, sizeof v);
}

uint64_t rss_kib() {
  long pages = 0, rss = 0;
  if (FILE* f = fopen("/proc/self/statm", "r")) {
    if (fscanf(f, "%ld %ld", &pages, &rss) != 2) rss = 0;
    fclose(f);
  }
  return static_cast<uint64_t>(rss) * 4;
}

// A guest memory access that faulted goes on in its slow way, a callback.
void on_fault(int, siginfo_t* info, void* context) {
  greg_t* const regs = static_cast<ucontext_t*>(context)->uc_mcontext.gregs;
  uint64_t pc = static_cast<uint64_t>(regs[REG_RIP]), ret;
  if (!A64::Jit::HandleFault(&pc, &ret, info->si_code == SI_KERNEL)) {
    signal(SIGSEGV, SIG_DFL);
    return;
  }
  regs[REG_RSP] -= 8;
  store(static_cast<uint64_t>(regs[REG_RSP]), ret);
  regs[REG_RIP] = static_cast<greg_t>(pc);
}

// linux/arm64's struct stat, whose layout is not x86-64's.
struct StatArm64 {
  uint64_t dev, ino;
  uint32_t mode, nlink, uid, gid;
  uint64_t rdev, pad1;
  int64_t size;
  int32_t blksize, pad2;
  int64_t blocks, atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
  uint32_t unused[2];
};
static_assert(sizeof(StatArm64) == 128);

void put_stat(uint64_t at, const struct stat& s) {
  StatArm64 o{};
  o.dev = s.st_dev, o.ino = s.st_ino, o.mode = s.st_mode, o.nlink = static_cast<uint32_t>(s.st_nlink);
  o.uid = s.st_uid, o.gid = s.st_gid, o.rdev = s.st_rdev, o.size = s.st_size;
  o.blksize = static_cast<int32_t>(s.st_blksize), o.blocks = s.st_blocks;
  o.atime = s.st_atim.tv_sec, o.atime_ns = s.st_atim.tv_nsec;
  o.mtime = s.st_mtim.tv_sec, o.mtime_ns = s.st_mtim.tv_nsec;
  o.ctime = s.st_ctim.tv_sec, o.ctime_ns = s.st_ctim.tv_nsec;
  store(at, o);
}

// O_DIRECTORY, O_NOFOLLOW, O_DIRECT and O_LARGEFILE have other values on arm64.
int open_flags(int f) {
  int r = f & ~(040000 | 0100000 | 0200000 | 0400000);
  if (f & 040000) r |= O_DIRECTORY;
  if (f & 0100000) r |= O_NOFOLLOW;
  if (f & 0200000) r |= O_DIRECT;
  return r;
}

uint64_t brk_base, brk_now;

struct Guest final : A64::UserCallbacks {
  std::unique_ptr<A64::Jit> jit;
  uint64_t tpidr = 0, clear_tid = 0, insns = 0;
  int id = 0;
  bool done = false;
  int status = 0;

  // Reached when a direct access faulted: the address is not mapped, or not for this access.
  // The translator stops after the access with --precise, with every register as it was, and
  // at the end of the block without.
  uint64_t fault_at = 0;
  const char* fault_what = nullptr;
  template <class T = int>
  T fault(uint64_t a, const char* what) {
    if (!fault_what) fault_at = a, fault_what = what;
    jit->HaltExecution(HaltReason::MemoryAbort);
    return T{};
  }
  uint8_t MemoryRead8(uint64_t a) override { return fault<uint8_t>(a, "read"); }
  uint16_t MemoryRead16(uint64_t a) override { return fault<uint16_t>(a, "read"); }
  uint32_t MemoryRead32(uint64_t a) override { return fault<uint32_t>(a, "read"); }
  uint64_t MemoryRead64(uint64_t a) override { return fault<uint64_t>(a, "read"); }
  A64::Vector MemoryRead128(uint64_t a) override { return fault<A64::Vector>(a, "read"); }
  void MemoryWrite8(uint64_t a, uint8_t) override { fault(a, "write"); }
  void MemoryWrite16(uint64_t a, uint16_t) override { fault(a, "write"); }
  void MemoryWrite32(uint64_t a, uint32_t) override { fault(a, "write"); }
  void MemoryWrite64(uint64_t a, uint64_t) override { fault(a, "write"); }
  void MemoryWrite128(uint64_t a, A64::Vector) override { fault(a, "write"); }
  std::optional<uint32_t> MemoryReadCode(uint64_t a) override {
    insns++;  // asked once for each instruction translated
    return load<uint32_t>(a);
  }

  static void vectors(A64::EmulationState& s, uint32_t insn, const void* what) {
    idroid::simd::State state{s.x, reinterpret_cast<uint64_t(*)[2]>(s.v), s.fpcr, s.nzcv};
    reinterpret_cast<idroid::simd::Instruction>(what)(state, insn);
    s.nzcv = state.nzcv;
    s.fpsr = state.fpsr;
  }
  A64::Emulator Emulation(uint32_t insn) override {
    if (const auto what = idroid::simd::find(insn)) return {vectors, reinterpret_cast<const void*>(what)};
    return {};
  }

  // What neither the translator nor ikernel's kernel/simd.h knows. CASP and PACGA stand for the rare instructions an
  // x86-64 ikernel would answer in software; the rest is reported as not supported.
  void InterpreterFallback(uint64_t pc, size_t) override {
    g_fallbacks.fetch_add(1, std::memory_order_relaxed);
    const uint32_t insn = load<uint32_t>(pc);
    const auto x = [&](unsigned r) { return r == 31 ? 0 : jit->GetRegister(r); };
    const auto set = [&](unsigned r, uint64_t v) { if (r != 31) jit->SetRegister(r, v); };
    const unsigned rd = insn & 31, rn = insn >> 5 & 31, rm = insn >> 16 & 31;
    if ((insn & 0xFFE0FC00) == 0x9AC03000) {  // pacga; not the architecture's code, only its cost
      uint64_t h = x(rn) ^ 0x9E3779B97F4A7C15ull, m = rm == 31 ? jit->GetSP() : x(rm);
      h = (h ^ (h >> 32)) * 0xD6E8FEB86659FD93ull + m;
      h = (h ^ (h >> 29)) * 0xBF58476D1CE4E5B9ull;
      set(rd, h & 0xFFFFFFFF00000000ull);
    } else if ((insn & 0xBFA07C00) == 0x08207C00) {  // casp
      const uint64_t at = rn == 31 ? jit->GetSP() : x(rn);
      if (insn & 0x40000000) {
        auto want = static_cast<unsigned __int128>(x(rm + 1)) << 64 | x(rm);
        const auto next = static_cast<unsigned __int128>(x(rd + 1)) << 64 | x(rd);
        want = __sync_val_compare_and_swap(reinterpret_cast<unsigned __int128*>(at), want, next);
        set(rm, static_cast<uint64_t>(want)), set(rm + 1, static_cast<uint64_t>(want >> 64));
      } else {
        uint64_t want = x(rm + 1) << 32 | static_cast<uint32_t>(x(rm));
        const uint64_t next = x(rd + 1) << 32 | static_cast<uint32_t>(x(rd));
        want = __sync_val_compare_and_swap(reinterpret_cast<uint64_t*>(at), want, next);
        set(rm, static_cast<uint32_t>(want)), set(rm + 1, want >> 32);
      }
    } else {
      fprintf(stderr, "unsupported instruction %08x at %#llx\n", insn, (unsigned long long)pc);
      _exit(132);
    }
    jit->SetPC(pc + 4);
  }

  void ExceptionRaised(uint64_t pc, A64::Exception e) override {
    if (e >= A64::Exception::WaitForInterrupt && e <= A64::Exception::Yield) return;  // hints
    fprintf(stderr, "unsupported instruction %08x at %#llx (exception %d)\n", load<uint32_t>(pc),
            (unsigned long long)pc, static_cast<int>(e));
    _exit(132);
  }
  void AddTicks(uint64_t) override {}
  uint64_t GetTicksRemaining() override { return UINT64_MAX >> 1; }
  uint64_t GetCNTPCT() override {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000000 + static_cast<uint64_t>(t.tv_nsec);
  }

  void start() {
    id = g_ids.fetch_add(1);
    if (id >= kMaxThreads) abort();
    A64::UserConfig c;
    c.callbacks = this;
    c.processor_id = static_cast<size_t>(id);
    c.global_monitor = &g_monitor;
    c.tpidr_el0 = &tpidr;
    c.fastmem_pointer = 0;
    c.fastmem_address_space_bits = g_tbi ? 56 : 64;
    c.fastmem_exclusive_access = true;
    // Exclusives become a compare and swap of the value that was read, with no lock shared by
    // the threads. It is also the only form that works between processes.
    c.optimizations = Dynarmic::all_safe_optimizations | Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
    c.unsafe_optimizations = true;
    c.enable_cycle_counting = false;
    c.wall_clock_cntpct = true;
    c.cntfrq_el0 = 1000000000;
    c.check_halt_on_memory_access = g_precise;
    c.recompile_on_fastmem_failure = false;
    c.define_unpredictable_behaviour = true;
    jit = std::make_unique<A64::Jit>(c);
    g_threads.fetch_add(1);
  }

  int run() {
    while (!done) {
      jit->Run();
      if (fault_what) {
        fprintf(stderr, "guest %s fault at %#llx, pc %#llx, x10 %llu\n", fault_what, (unsigned long long)fault_at,
                (unsigned long long)jit->GetPC(), (unsigned long long)jit->GetRegister(10));
        _exit(139);
      }
    }
    g_insns.fetch_add(insns);
    return status;
  }

  long spawn(uint64_t flags, uint64_t sp, uint64_t ptid, uint64_t tls, uint64_t ctid);
  void CallSVC(uint32_t) override;
};

void report() {
  if (!g_stats) return;
  fprintf(stderr, "stats: threads %llu, translated %llu KiB to %llu KiB, fallbacks %llu, svc %llu, rss %llu MiB\n",
          (unsigned long long)g_threads.load(), (unsigned long long)g_insns.load() * 4 >> 10,
          (unsigned long long)A64::Jit::Stats().private_bytes >> 10,
          (unsigned long long)g_fallbacks.load(), (unsigned long long)g_svcs.load(),
          (unsigned long long)rss_kib() >> 10);
}

long Guest::spawn(uint64_t flags, uint64_t sp, uint64_t ptid, uint64_t tls, uint64_t ctid) {
  if (!(flags & CLONE_VM) || (flags & CLONE_VFORK)) {  // the child goes on in the same translation
    A64::Jit::BeforeFork();
    const pid_t pid = fork();
    A64::Jit::AfterFork(pid == 0, jit.get());
    if (pid == 0) {
      if (sp) jit->SetSP(sp);
      if (flags & CLONE_CHILD_SETTID) store<int>(ctid, static_cast<int>(getpid()));
    }
    return pid < 0 ? -errno : pid;
  }
  std::atomic<int> tid{0};
  std::thread([&, this] {
    auto g = std::make_unique<Guest>();
    g->start();
    g->jit->SetRegisters(jit->GetRegisters());
    g->jit->SetVectors(jit->GetVectors());
    g->jit->SetFpcr(jit->GetFpcr());
    g->jit->SetRegister(0, 0);
    g->jit->SetSP(sp);
    g->jit->SetPC(jit->GetPC());
    if (flags & CLONE_SETTLS) g->tpidr = tls;
    if (flags & CLONE_CHILD_CLEARTID) g->clear_tid = ctid;
    const int me = static_cast<int>(syscall(SYS_gettid));
    if (flags & CLONE_PARENT_SETTID) store<int>(ptid, me);
    tid.store(me);
    tid.notify_one();
    g->run();
    const uint64_t clear = g->clear_tid;
    g.reset();
    if (clear) {
      store<int>(clear, 0);
      syscall(SYS_futex, clear, FUTEX_WAKE, 1, nullptr, nullptr, 0);
    }
  }).detach();
  tid.wait(0);
  return tid.load();
}

void Guest::CallSVC(uint32_t) {
  g_svcs.fetch_add(1, std::memory_order_relaxed);
  uint64_t a[6];
  for (unsigned i = 0; i < 6; i++) a[i] = jit->GetRegister(i);
  const auto pass = [&](long nr) {
    const long r = syscall(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    return r < 0 ? -static_cast<long>(errno) : r;
  };
  long r = 0;
  const uint64_t nr = jit->GetRegister(8);
  switch (nr) {
    case 25: r = pass(SYS_fcntl); break;
    case 29: r = pass(SYS_ioctl); break;
    case 35: r = pass(SYS_unlinkat); break;
    case 46: r = pass(SYS_ftruncate); break;
    case 48: r = pass(SYS_faccessat); break;
    case 56: a[2] = static_cast<uint64_t>(open_flags(static_cast<int>(a[2]))); r = pass(SYS_openat); break;
    case 57: r = pass(SYS_close); break;
    case 59: r = pass(SYS_pipe2); break;
    case 62: r = pass(SYS_lseek); break;
    case 63: r = pass(SYS_read); break;
    case 64: r = pass(SYS_write); break;
    case 65: r = pass(SYS_readv); break;
    case 66: r = pass(SYS_writev); break;
    case 67: r = pass(SYS_pread64); break;
    case 68: r = pass(SYS_pwrite64); break;
    case 78: r = pass(SYS_readlinkat); break;
    case 79: case 80: {
      struct stat s;
      r = nr == 80 ? fstat(static_cast<int>(a[0]), &s)
                   : fstatat(static_cast<int>(a[0]), reinterpret_cast<const char*>(a[1]), &s, static_cast<int>(a[3]));
      if (r < 0) r = -errno;
      else put_stat(a[nr == 80 ? 1 : 2], s);
      break;
    }
    case 82: r = pass(SYS_fsync); break;
    case 83: r = pass(SYS_fdatasync); break;
    case 93: case 94:
      status = static_cast<int>(a[0]);
      if (nr == 94) {
        g_insns.fetch_add(insns);
        report();
        _exit(status);
      }
      done = true;
      jit->HaltExecution(HaltReason::UserDefined1);
      return;
    case 96: clear_tid = a[0]; r = syscall(SYS_gettid); break;
    case 98: r = pass(SYS_futex); break;
    case 99: case 134: case 135: r = 0; break;  // robust list, signal actions and masks: not modelled
    case 113: r = pass(SYS_clock_gettime); break;
    case 115: r = pass(SYS_clock_nanosleep); break;
    case 124: r = pass(SYS_sched_yield); break;
    case 160: r = pass(SYS_uname); break;
    case 172: r = pass(SYS_getpid); break;
    case 174: r = pass(SYS_getuid); break;
    case 175: r = pass(SYS_geteuid); break;
    case 176: r = pass(SYS_getgid); break;
    case 177: r = pass(SYS_getegid); break;
    case 178: r = pass(SYS_gettid); break;
    case 214:
      if (a[0] >= brk_base && a[0] < brk_base + (1ull << 30)) brk_now = a[0];
      r = static_cast<long>(brk_now);
      break;
    case 215: r = pass(SYS_munmap); break;
    case 216: r = pass(SYS_mremap); break;
    case 220: r = spawn(a[0], a[1], a[2], a[3], a[4]); break;
    case 222: r = pass(SYS_mmap); break;
    case 226: r = pass(SYS_mprotect); break;
    case 233: r = pass(SYS_madvise); break;
    case 260: r = pass(SYS_wait4); break;
    case 261: r = pass(SYS_prlimit64); break;
    case 278: r = pass(SYS_getrandom); break;
    case 293: case 435: r = -ENOSYS; break;  // rseq, clone3
    default:
      fprintf(stderr, "system call %llu is not implemented\n", (unsigned long long)nr);
      r = -ENOSYS;
  }
  jit->SetRegister(0, static_cast<uint64_t>(r));
}

uint64_t load_elf(const char* path, Elf64_Ehdr* eh, uint64_t* phdr) {
  const int fd = open(path, O_RDONLY);
  if (fd < 0 || pread(fd, eh, sizeof *eh, 0) != sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) ||
      eh->e_machine != EM_AARCH64 || eh->e_type != ET_EXEC) {
    fprintf(stderr, "%s: not a static arm64 program\n", path);
    exit(1);
  }
  for (int i = 0; i < eh->e_phnum; i++) {
    Elf64_Phdr p;
    if (pread(fd, &p, sizeof p, static_cast<off_t>(eh->e_phoff + static_cast<uint64_t>(i) * sizeof p)) != sizeof p) exit(1);
    if (p.p_type != PT_LOAD) continue;
    const uint64_t lo = p.p_vaddr & ~(g_page - 1), hi = (p.p_vaddr + p.p_memsz + g_page - 1) & ~(g_page - 1);
    if (mmap(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) {
      perror("mmap");
      exit(1);
    }
    if (pread(fd, reinterpret_cast<void*>(p.p_vaddr), p.p_filesz, static_cast<off_t>(p.p_offset)) != static_cast<ssize_t>(p.p_filesz)) exit(1);
    if (p.p_offset == 0) *phdr = p.p_vaddr + eh->e_phoff;
    if (hi > brk_base) brk_base = hi;
  }
  close(fd);
  brk_base += 0x1000000;
  brk_now = brk_base;
  if (mmap(reinterpret_cast<void*>(brk_base), 1 << 30, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED) exit(1);
  return eh->e_entry;
}

}  // namespace

int main(int argc, char** argv) {
  int i = 1;
  for (; i < argc && !strncmp(argv[i], "--", 2); i++) {
    const std::string o = argv[i];
    if (o == "--stats") g_stats = true;
    else if (o == "--precise") g_precise = true;
    else if (o == "--tbi") g_tbi = true;
    else return fprintf(stderr, "unknown option %s\n", argv[i]), 2;
  }
  if (i >= argc) return fprintf(stderr, "usage: jitrun [--stats] [--precise] [--tbi] PROGRAM [ARG...]\n"), 2;

  Elf64_Ehdr eh;
  uint64_t phdr = 0;
  const uint64_t entry = load_elf(argv[i], &eh, &phdr);

  constexpr size_t kStack = 8 << 20;
  auto* stack = static_cast<char*>(mmap(nullptr, kStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  auto* random = stack + kStack - 64;
  if (getrandom(random, 16, 0) != 16) return 1;
  // fp, asimd, aes, pmull, sha1, sha2, crc32, atomics
  constexpr uint64_t kHwcap = 0x1FB;
  const uint64_t aux[] = {AT_PHDR, phdr, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, eh.e_phnum, AT_PAGESZ, g_page,
                          AT_ENTRY, entry, AT_RANDOM, reinterpret_cast<uint64_t>(random), AT_HWCAP, kHwcap, AT_NULL, 0};
  const int n = argc - i;
  const size_t words = 1 + static_cast<size_t>(n) + 1 + 1 + sizeof aux / 8;
  auto* sp = reinterpret_cast<uint64_t*>((reinterpret_cast<uint64_t>(random) - words * 8) & ~15ull);
  uint64_t* w = sp;
  *w++ = static_cast<uint64_t>(n);
  for (int k = 0; k < n; k++) *w++ = reinterpret_cast<uint64_t>(argv[i + k]);
  *w++ = 0;
  *w++ = 0;
  memcpy(w, aux, sizeof aux);

  struct sigaction action {};
  action.sa_sigaction = on_fault;
  action.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigaction(SIGSEGV, &action, nullptr);

  auto* g = new Guest;
  g->start();
  g->jit->SetSP(reinterpret_cast<uint64_t>(sp));
  g->jit->SetPC(entry);
  const int status = g->run();
  report();
  _exit(status);
}
