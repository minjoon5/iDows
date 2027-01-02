// SPDX-License-Identifier: GPL-3.0-or-later

// What ikernel owes a program's arm64 code before any library is there: system calls, faults with
// exact registers, signals, threads, suspension, fork, exec, code that changes. Made with a plain
// arm64 compiler and run on a root of mkroot.py's, so it needs nothing of Apple's.
#include <stdatomic.h>
#include <stdint.h>

typedef uint64_t u64;
typedef uint32_t u32;

struct Ret { u64 v0, v1; int err; };

static struct Ret call(long n, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
  register u64 x0 asm("x0") = a, x1 asm("x1") = b, x2 asm("x2") = c, x3 asm("x3") = d;
  register u64 x4 asm("x4") = e, x5 asm("x5") = f, x16 asm("x16") = (u64)n;
  u32 carry;
  asm volatile("svc #0x80\n cset %w[c], cs" : "+r"(x0), "+r"(x1), [c] "=r"(carry)
               : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16) : "memory", "cc");
  struct Ret r = {x0, x1, (int)carry};
  return r;
}
#define C0(n) call(n, 0, 0, 0, 0, 0, 0)
#define C1(n, a) call(n, (u64)(a), 0, 0, 0, 0, 0)
#define C2(n, a, b) call(n, (u64)(a), (u64)(b), 0, 0, 0, 0)
#define C3(n, a, b, c) call(n, (u64)(a), (u64)(b), (u64)(c), 0, 0, 0)
#define C4(n, a, b, c, d) call(n, (u64)(a), (u64)(b), (u64)(c), (u64)(d), 0, 0)

enum { kExit = 1, kFork = 2, kWrite = 4, kWait4 = 7, kGetpid = 20, kKill = 37, kSigaction = 46,
       kSigprocmask = 48, kSigaltstack = 53, kExecve = 59, kMunmap = 73, kMprotect = 74, kSigreturn = 184,
       kMmap = 197, kPthreadKill = 328, kBsdthreadCreate = 360, kBsdthreadTerminate = 361, kBsdthreadRegister = 366 };

void* memset(void* p, int c, unsigned long n) {
  for (volatile char* q = p; n--;) *q++ = (char)c;
  return p;
}
void* memcpy(void* d, const void* s, unsigned long n) {
  for (unsigned long i = 0; i < n; ++i) ((volatile char*)d)[i] = ((const char*)s)[i];
  return d;
}
static u64 length(const char* s) { u64 n = 0; while (s[n]) ++n; return n; }
static void say(const char* s) { C3(kWrite, 1, s, length(s)); }
static void number(u64 v) {
  char b[17];
  for (int i = 15; i >= 0; --i, v >>= 4) b[i] = "0123456789abcdef"[v & 15];
  b[16] = 0;
  say(b);
}
static int failures;
static void check(int ok, const char* what) {
  say(ok ? "ok    " : "FAIL  ");
  say(what);
  say("\n");
  failures += !ok;
}
static void same(u64 got, u64 want, const char* what) {
  check(got == want, what);
  if (got != want) { say("      got "); number(got); say(" want "); number(want); say("\n"); }
}

static u64 now(void) {
  register u64 x0 asm("x0"), x16 asm("x16") = (u64)-3;
  asm volatile("svc #0x80" : "=r"(x0) : "r"(x16) : "x1", "memory", "cc");
  return x0;
}
static u64 counter(void) { u64 v; asm volatile("isb\n mrs %0, cntvct_el0" : "=r"(v)); return v; }
static void* map(u64 len, int prot) {
  return (void*)call(kMmap, 0, len, (u64)prot, 0x1002, (u64)-1, 0).v0;
}

// ---- signals ----

struct Action { void* handler; void* tramp; u32 mask; int flags; };
struct Mcontext { u64 far; u32 esr, exception; u64 x[29], fp, lr, sp, pc; u32 cpsr, pad; __uint128_t v[32]; u32 fpsr, fpcr; };
struct Ucontext { int onstack; u32 mask; u64 stack[3]; u64 link, mcsize; struct Mcontext* mc; };
struct Info { int signo, err, code, pid; u32 uid; int status; u64 addr; };

asm(".globl tramp\ntramp:\n"
    "  mov x20, x4\n  mov x21, x1\n  mov x9, x0\n  mov x0, x2\n  mov x1, x3\n  mov x2, x4\n  blr x9\n"
    "  mov x0, x20\n  mov x1, x21\n  mov x2, #0\n  mov x16, #184\n  svc #0x80\n  brk #1\n");
extern char tramp[];

static void on(int sig, void (*handler)(int, struct Info*, struct Ucontext*), int flags) {
  struct Action a = {(void*)handler, tramp, 0, 0x40 | flags};
  C3(kSigaction, sig, &a, 0);
}

static atomic_int g_signals;
static struct Info g_info;
static u64 g_pc, g_skip;
static void count_signal(int sig, struct Info* si, struct Ucontext* uc) {
  asm volatile("movi v0.16b, #0x77\n movi v31.16b, #0x77" ::: "v0", "v31");
  atomic_fetch_add(&g_signals, 1);
}
static void fault(int sig, struct Info* si, struct Ucontext* uc) {
  g_info = *si;
  g_info.signo = sig;
  g_pc = uc->mc->pc;
  uc->mc->pc += 4;
  uc->mc->x[7] = 0x1234;
}

// x0: the address; the instruction at `at` faults, every register is to be as it was, but for x7.
#define FAULTS(name, insn)                                                                      \
  static u64 name(void* p, u64* at) {                                                           \
    u64 bad;                                                                                    \
    asm volatile("adr x9, 1f\n str x9, [%[at]]\n mov x10, %[p]\n mov x11, #11\n mov x12, #12\n" \
                 " mov x13, #13\n mov x7, #0\n add x11, x11, #1\n1: " insn "\n"                  \
                 " eor x11, x11, #12\n eor x12, x12, #12\n orr %[b], x11, x12\n"                 \
                 " mov x9, #0x1234\n eor x9, x9, x7\n orr %[b], %[b], x9"                        \
                 : [b] "=&r"(bad) : [p] "r"(p), [at] "r"(at)                                    \
                 : "x7", "x9", "x10", "x11", "x12", "x13", "x14", "memory", "cc");              \
    return bad;                                                                                 \
  }
FAULTS(load, "ldr x13, [x10]")
FAULTS(store, "str x13, [x10]")
FAULTS(pair, "stp x13, x12, [x10]")
FAULTS(vector, "ldr q3, [x10]")
FAULTS(add, "ldadd x13, x14, [x10]")
FAULTS(max, "ldsmax x13, x14, [x10]")
FAULTS(compare, "cas x13, x14, [x10]")
FAULTS(swap_pair, "caspal x12, x13, x12, x13, [x10]")
FAULTS(exclusive, "ldxr x14, [x10]")
FAULTS(release, "stlr x13, [x10]")
FAULTS(undefined, "udf #7")
FAULTS(breakpoint, "brk #3")

static void one_fault(const char* what, u64 (*f)(void*, u64*), void* p, int sig) {
  u64 at = 0;
  g_info.signo = 0;
  g_pc = 1;
  u64 bad = f(p, &at);
  check(g_info.signo == sig && g_pc == at && !bad && (!p || g_info.addr == (u64)p), what);
  if (g_info.signo != sig || g_pc != at || bad || (p && g_info.addr != (u64)p)) {
    say("      signal "); number((u64)g_info.signo); say(" pc-at "); number(g_pc - at);
    say(" addr "); number(g_info.addr); say(" registers "); number(bad); say("\n");
  }
}

// Loads and stores of every width at `p`, of which every other address has `tag`.
__attribute__((noinline)) static u64 widths(char* p, u64 tag, int rounds) {
  u64 sum = 0;
  memset(p, 0x35, 256);
  for (int i = 0; i < rounds; ++i) {
    char* q = (char*)((u64)p | (i & 1 ? tag : 0));
    u64 a, b, c, d, e;
    asm volatile("ldrb %w0, [%5]\n ldrh %w1, [%5, #2]\n ldr %w2, [%5, #4]\n ldr %3, [%5, #8]\n ldr q3, [%5, #16]\n"
                 "add %3, %3, #1\n strb %w3, [%5, #1]\n strh %w3, [%5, #34]\n str %w3, [%5, #36]\n str %3, [%5, #8]\n"
                 "str q3, [%5, #48]\n ldar %4, [%5]\n stlr %4, [%5]\n mov %4, v3.d[1]"
                 : "=&r"(a), "=&r"(b), "=&r"(c), "=&r"(d), "=&r"(e) : "r"(q) : "v3", "memory");
    sum = sum * 31 + a + b + c + d + e;
  }
  for (int i = 0; i < 64; ++i) sum = sum * 31 + (unsigned char)p[i];
  return sum;
}

static void faults(void) {
  for (int s = 4; s <= 11; ++s) if (s == 4 || s == 5 || s == 10 || s == 11) on(s, fault, 0);
  char* p = map(0x8000, 3);
  C3(kMprotect, p, 0x4000, 0);
  one_fault("load, unmapped", load, (void*)0x40, 11);
  one_fault("load, protected", load, p + 8, 10);
  one_fault("store, protected", store, p + 16, 10);
  one_fault("pair, protected", pair, p + 16, 10);
  one_fault("vector, protected", vector, p + 32, 10);
  one_fault("atomic add, protected", add, p + 16, 10);
  one_fault("atomic max, protected", max, p + 16, 10);
  one_fault("compare and swap, protected", compare, p + 16, 10);
  one_fault("compare and swap of a pair, protected", swap_pair, p + 16, 10);
  one_fault("load-exclusive, protected", exclusive, p + 16, 10);
  one_fault("store-release, protected", release, p + 16, 10);
  one_fault("undefined instruction", undefined, 0, 4);
  one_fault("breakpoint", breakpoint, 0, 5);
  C3(kMprotect, p, 0x4000, 1);
  one_fault("atomic add, read only", add, p + 16, 10);
  // The top byte of an address is not looked at.
  u64 tagged = (u64)(p + 0x4000) | 0xabull << 56;
  asm volatile("str %1, [%0]" :: "r"(tagged), "r"(42ull) : "memory");
  same(*(u64*)(p + 0x4000), 42, "a store through a tagged address");
  // libobjc does it all the time, so no more than the first may cost a signal of the host's: a
  // hundred thousand would take a quarter of a second at the least.
  const u64 before = now();
  same(widths(p + 0x4000, 0xabull << 56, 100000), widths(p + 0x4000, 0, 100000), "tagged addresses, over and over");
  check(now() - before < 24000 * 150, "and fast");
  same(widths(p + 0x4000, 0x80ull << 56, 3), widths(p + 0x4000, 0, 3), "where the same code had others");
  // The code that knows tagged addresses by now still faults exactly.
  C3(kMprotect, p, 0x4000, 0);
  u64 at;
  for (int i = 0; i < 3; ++i) {
    load((void*)(tagged + 8), &at);
    store((void*)(tagged + 8), &at);
  }
  one_fault("load, protected, after tagged ones", load, p + 8, 10);
  one_fault("store, protected, after tagged ones", store, p + 16, 10);
}

static void signals(void) {
  u64 pid = C0(kGetpid).v0;
  on(30, count_signal, 0);
  C2(kKill, pid, 30);
  same((u64)g_signals, 1, "a signal to itself is there when kill returns");
  u32 set = 1u << 29, old;
  C3(kSigprocmask, 1, &set, 0);
  C2(kKill, pid, 30);
  same((u64)g_signals, 1, "a blocked signal waits");
  C3(kSigprocmask, 2, &set, &old);
  same((u64)g_signals, 2, "and comes when unblocked");
  // One from outside while guest code computes and calls nothing, with the vectors it computes in.
  if (C0(kFork).v1) {
    for (u64 t = now(); now() - t < 24000 * 20;) {}
    C2(kKill, pid, 30);
    C1(kExit, 0);
  }
  u64 lo, hi;
  asm volatile("movi v0.16b, #0x11\n movi v31.16b, #0x22\n"
               "1: ldar w9, [%2]\n cmp w9, #3\n b.lt 1b\n mov %0, v0.d[1]\n mov %1, v31.d[0]"
               : "=&r"(lo), "=&r"(hi) : "r"(&g_signals) : "x9", "v0", "v31", "cc", "memory");
  check(lo == 0x1111111111111111 && hi == 0x2222222222222222, "a signal in the middle of a loop keeps the vectors");
  int status = -1;
  C4(kWait4, -1, &status, 0, 0);
  same((u64)status, 0, "the sender ends");
}

// ---- threads ----

asm(".globl thread_start\nthread_start:\n  mov x19, x0\n  mov x0, x3\n  blr x2\n"
    "  mov x0, #0\n  mov x1, #0\n  mov x2, #0\n  mov x3, #0\n  mov x16, #361\n  svc #0x80\n  brk #1\n");
extern char thread_start[];

// A workqueue's thread: counts, waits for the others so that each request takes a thread, and goes
// back to the kernel (workq_kernreturn, WQOPS_THREAD_RETURN).
asm(".globl wqthread\nwqthread:\n  mov x19, x0\n  mov x0, x4\n  bl work\n"
    "  mov x0, #4\n  mov x1, #0\n  mov x2, #0\n  mov x3, #0\n  mov x16, #368\n  svc #0x80\n  brk #1\n");
extern char wqthread[];
enum { kWorkers = 3, kReused = 0x20000 /* WQ_FLAG_THREAD_REUSE */ };
static atomic_ulong g_worked, g_reused;
static atomic_int g_round;
__attribute__((used)) void work(u64 flags) {
  if (flags & kReused) atomic_fetch_add(&g_reused, 1);
  const int round = atomic_load(&g_round);
  atomic_fetch_add(&g_worked, 1);
  while (atomic_load(&g_round) == round) {}
}

static atomic_ulong g_sum, g_done, g_spins;
static atomic_int g_stop;
static u32 g_port;

static u64 thread_pointer(void) { u64 v; asm volatile("mrs %0, tpidrro_el0" : "=r"(v)); return v; }
static void add_many(u64 n) {
  for (u64 i = 0; i < 20000; ++i) atomic_fetch_add(&g_sum, 1);
  for (u64 i = 0; i < 2000; ++i) {  // the exclusive pair
    u64 v; u32 failed;
    asm volatile("1: ldaxr %0, [%2]\n add %0, %0, #1\n stlxr %w1, %0, [%2]\n cbnz %w1, 1b"
                 : "=&r"(v), "=&r"(failed) : "r"(&g_sum) : "memory");
  }
  atomic_fetch_add(&g_done, thread_pointer() == n);
}
static void spin(u64 unused) {
  g_port = (u32)C0(-27).v0;  // thread_self_trap
  while (!atomic_load(&g_stop)) atomic_fetch_add(&g_spins, 1);
  atomic_fetch_add(&g_done, 1);
}
static u64 start(void (*f)(u64), int own) {
  char* m = map(0x20000, 3);
  u64 pthread = (u64)m + 0x1c000;
  struct Ret r = call(kBsdthreadCreate, (u64)f, own ? pthread + 0xe0 : 0, pthread, pthread, 0x01000000, 0);
  return r.err ? 0 : pthread;
}

struct Header { u32 bits, size, remote, local, voucher, id; };
static int thread_call(u32 id) {  // a thread_act routine without arguments
  static u32 reply;
  if (!reply) reply = (u32)C0(-26).v0;
  struct { struct Header h; u32 rest[16]; } m = {{19 | 21 << 8, 24, g_port, reply, 0, id}, {0}};
  register u64 x0 asm("x0") = (u64)&m, x1 asm("x1") = 3, x2 asm("x2") = 24, x3 asm("x3") = sizeof m;
  register u64 x4 asm("x4") = reply, x5 asm("x5") = 0, x6 asm("x6") = 0, x16 asm("x16") = (u64)-31;
  asm volatile("svc #0x80" : "+r"(x0), "+r"(x1) : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x16) : "memory", "cc");
  return x0 ? (int)x0 : (int)m.rest[2];
}

static void wait_for(atomic_ulong* v, u64 want) {
  for (u64 t = now(); atomic_load(v) < want && now() - t < 24000000ull * 10;) {}
}

static void threads(void) {
  char data[56];
  memset(data, 0, sizeof data);
  *(u64*)data = sizeof data;
  *(u32*)(data + 24) = 0xe0;
  *(u32*)(data + 32) = 0x18;
  call(kBsdthreadRegister, (u64)thread_start, (u64)wqthread, 0x4000, (u64)data, sizeof data, 0);
  enum { kThreads = 8 };
  int made = 0;
  for (int i = 0; i < kThreads; ++i) made += start(add_many, 1) != 0;
  same((u64)made, kThreads, "threads start");
  wait_for(&g_done, kThreads);
  same(g_done, kThreads, "each has its own thread pointer");
  same(g_sum, kThreads * 22000ull, "and their atomic additions are all there");

  C0(367);  // workq_open
  for (int round = 1; round <= 3; ++round) {
    g_worked = 0;
    check(!C4(368, 0x20 /* WQOPS_QUEUE_REQTHREADS */, 0, kWorkers, 0x800 /* user initiated */).err, "workqueue threads asked for");
    wait_for(&g_worked, kWorkers);
    same(g_worked, kWorkers, "and at work together");
    atomic_store(&g_round, round);
  }
  check(g_reused >= 1, "a thread that went back is used again");

  g_done = 0;
  start(spin, 0);
  wait_for(&g_spins, 1000);
  same((u64)thread_call(3605), 0, "thread_suspend of a thread that computes");
  u64 at = g_spins;
  for (u64 t = now(); now() - t < 24000 * 20;) {}
  same(g_spins, at, "which stands still");
  same((u64)thread_call(3606), 0, "thread_resume");
  wait_for(&g_spins, at + 1000);
  check(g_spins >= at + 1000, "and it goes on");
  g_stop = 1;
  wait_for(&g_done, 1);
  same(g_done, 1, "and ends");
}

// ---- code that changes ----

static void flush(void* p) {
  asm volatile("dc cvau, %0\n dsb ish\n ic ivau, %0\n dsb ish\n isb" :: "r"(p) : "memory");
}

static void code(void) {
  u32* p = map(0x4000, 3);
  u64 (*f)(void) = (u64 (*)(void))p;
  u64 sum = 0;
  for (u32 i = 0; i < 100; ++i) {
    C3(kMprotect, p, 0x4000, 3);
    p[0] = 0xd2800000 | i << 5;  // mov x0, #i
    p[1] = 0xd65f03c0;           // ret
    C3(kMprotect, p, 0x4000, 5);
    flush(p);
    sum += f();
  }
  same(sum, 4950, "code written again and again");
  C2(kMunmap, p, 0x4000);
  on(11, 0, 0);
  if (C0(kFork).v1) {
    f();
    C1(kExit, 0);
  }
  int status = 0;
  C4(kWait4, -1, &status, 0, 0);
  same((u64)status & 0x7f, 11, "code that is gone faults");
}

// What the translator leaves to kernel/simd.cpp. The answers are the architecture's.
static u64 vectors(u32 which, u64 a, u64 b, u64 acc) {
  u64 r = 0;
#define DO(n, text)                                                                                     \
  case n:                                                                                               \
    asm volatile("fmov d0, %1\n fmov d1, %2\n fmov d2, %3\n " text "\n fmov %0, d0" : "=r"(r)           \
                 : "r"(acc), "r"(a), "r"(b) : "v0", "v1", "v2", "x9", "cc");                            \
    break;
  switch (which) {
    DO(0, ".inst 0x0e421420")                                      // fadd v0.4h, v1.4h, v2.4h
    DO(1, ".inst 0x0e420c20")                                      // fmla v0.4h, v1.4h, v2.4h
    DO(2, ".inst 0x2e423c20")                                      // fdiv v0.4h, v1.4h, v2.4h
    DO(3, ".inst 0x1ee22020\n cset x9, mi\n fmov d0, x9")          // fcmp h1, h2
    DO(4, ".inst 0x1ef80029\n fmov d0, x9")                        // fcvtzs w9, h1
    DO(5, "mov w9, #-3\n .inst 0x1ee20120")                        // scvtf h0, w9
    DO(7, ".inst 0x0e22ec20")                                      // fmlal v0.2s, v1.2h, v2.2h
    DO(8, ".inst 0x2e625c20")                                      // uqrshl v0.4h, v1.4h, v2.4h
    DO(9, ".inst 0x2e428420")                                      // sqrdmlah v0.4h, v1.4h, v2.4h
  }
#undef DO
  return r;
}

static void half_precision(void) {
  // 1, 2, -0.5, infinity and 1, 0.5, 0.5, -infinity
  const u64 a = 0x7c00b80040003c00, b = 0xfc00380038003c00;
  same(vectors(0, a, b, 0), 0x7e00000041004000, "fadd of halves");
  same(vectors(1, a, b, 0x3c003c003c003c00), 0xfc003a0040004000, "fmla of halves");
  same(vectors(2, a, b, 0), 0x7e00bc0044003c00, "fdiv of halves");
  same(vectors(3, 0x3c00, 0x4000, 0), 1, "fcmp of halves");
  same(vectors(4, 0xc500, 0, 0), 0xfffffffb, "fcvtzs of a half");
  same(vectors(5, 0, 0, 0), 0xc200, "scvtf to a half");
  same(vectors(7, 0x40003c00, 0x42003c00, 0x3f8000003f800000), 0x40e0000040000000, "fmlal");
  same(vectors(8, 0xffff000300100001, 0x0001ffffffff0004, 0), 0xffff000200080010, "uqrshl");
  same(vectors(9, 0x7fff400040008000, 0x7fff40002000c000, 0x7fff000100010000), 0x7fff200110014000, "sqrdmlah");
}

static void instructions(void) {
  u64 a = 0x180000000, b = a;
  asm volatile(".arch_extension pauth\n pacia %0, %1\n autia %0, %1" : "+r"(b) : "r"(7ull));
  same(b, a, "a pointer signed and authenticated");
  u64 g0, g1, g2;
  asm volatile(".arch_extension pauth\n pacga %0, %3, %4\n pacga %1, %3, %4\n pacga %2, %3, %3"
               : "=&r"(g0), "=&r"(g1), "=&r"(g2) : "r"(a), "r"(7ull));
  check(g0 == g1 && g0 != g2 && !(u32)g0 && g0, "pacga");
  static u64 pair[2] __attribute__((aligned(16))) = {1, 2};
  register u64 p0 asm("x0") = 1, p1 asm("x1") = 2, p2 asm("x2") = 3, p3 asm("x3") = 4;
  asm volatile("caspal x0, x1, x2, x3, [%4]" : "+r"(p0), "+r"(p1) : "r"(p2), "r"(p3), "r"(pair) : "memory");
  check(p0 == 1 && p1 == 2 && pair[0] == 3 && pair[1] == 4, "casp, equal");
  asm volatile("casp x0, x1, x2, x3, [%4]" : "+r"(p0), "+r"(p1) : "r"(p2), "r"(p3), "r"(pair) : "memory");
  check(p0 == 3 && p1 == 4 && pair[0] == 3 && pair[1] == 4, "casp, not equal");
  u32 w, z;
  double d = 4294967298.5;
  asm volatile(".inst 0x1e7e0000 | (0 << 5) | 9\n mov %w0, w9" : "=r"(w) : "w"(0) : "x9");
  asm volatile("fmov d0, %x2\n .inst 0x1e7e0009\n cset %w1, eq\n mov %w0, w9" : "=r"(w), "=&r"(z)
               : "r"(*(u64*)&d) : "x9", "v0", "cc");
  check(w == 2 && z == 0, "fjcvtzs");
  half_precision();
  static const u64 constant = 0x123456789abcdef0;  // in memory that cannot be written
  u64 loaded, exclusive;
  asm volatile("ldar %0, [%2]\n ldaxr %1, [%2]\n clrex" : "=&r"(loaded), "=&r"(exclusive) : "r"(&constant));
  check(loaded == constant && exclusive == constant, "ordered loads");
  u64 t0 = now(), c0 = counter(), t1 = now();
  check(t0 <= c0 && c0 <= t1 && t1 - t0 < 24000000, "the counter is mach_absolute_time");
}

// ---- the cache's memmove, memset and bzero (platform.S), which ikernel does itself ----

enum { kMove, kSet, kZero, kPattern };
static u64 g_ran;  // 0x77: platform.S's own code ran
static u64 platform(int which, u64 a, u64 b, u64 n) {
  register u64 x0 asm("x0") = a, x1 asm("x1") = b, x2 asm("x2") = n, x9 asm("x9") = 0;
  register u64 x10 asm("x10") = 0x180004000 + (u64)which * 256;
  asm volatile("blr x10" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x9), "+r"(x10) :: "x3", "x4", "x7", "x30", "memory", "cc");
  g_ran = x9;
  return x0;
}

static void platform_functions(void) {
  static const u64 sizes[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 47, 63, 64, 65, 100, 127, 128, 129,
                              200, 255, 256, 257, 258, 300, 383, 384, 385, 511, 1000, 4095, 4096, 4097, 9000};
  static const long apart[] = {0, 1, -1, 7, -7, 16, -16, 31, -33, 64, -64, 100, -129, 300, -300, 4000, -4096, 12288};
  enum { kRoom = 0xc000, kAt = 0x5000 };
  char *is = map(kRoom, 3), *want = map(kRoom, 3);
  int bad = 0, ours = 0;
  for (unsigned s = 0; s < sizeof sizes / sizeof *sizes; ++s) {
    const u64 n = sizes[s];
    for (unsigned d = 0; d < sizeof apart / sizeof *apart; ++d)
      for (u64 off = 0; off < 64; off += 21) {
        const u64 src = kAt + off, dst = src + (u64)apart[d];
        for (u64 i = src - 64; i < src + n + 64; ++i) is[i] = want[i] = (char)(i * 7 + (i >> 8) + d);
        for (u64 i = dst - 64; i < dst + n + 64; ++i) want[i] = is[i] = (char)(i * 7 + (i >> 8) + d);
        for (u64 i = 0; i < n; ++i) want[dst + i] = is[src + i];
        const u64 to = (u64)is + dst + (d & 1 ? 0xab00000000000000 : 0);
        bad += platform(kMove, to, (u64)is + src, n) != to;
        ours += g_ran != 0;
        for (u64 i = dst - 64; i < dst + n + 64; ++i) bad += is[i] != want[i];
      }
    for (int which = kSet; which <= kZero; ++which)
      for (u64 off = 0; off < 64; off += 7) {
        const u64 at = (u64)is + 0x1000 + off;
        for (u64 i = 0; i < n + 128; ++i) is[0x1000 + off - 64 + i] = 0x11;
        const u64 x0 = platform(which, at, which == kSet ? 0xffffff9c : n, n);
        bad += which == kSet && x0 != at;
        ours += g_ran != 0;
        for (u64 i = 0; i < n + 128; ++i)
          bad += is[0x1000 + off - 64 + i] != (i < 64 || i >= n + 64 ? 0x11 : which == kSet ? (char)0x9c : 0);
      }
  }
  same((u64)bad, 0, "memmove, memset and bzero of every size, overlap and alignment");
  same((u64)ours, 0, "  done by ikernel");
  platform(kPattern, 0, 0, 0);
  same(g_ran, 0x77, "  and not a function whose name begins as theirs");

  // The last byte is on a page that cannot be written, or read: the guest's own code meets it.
  on(10, fault, 0);
  on(11, fault, 0);
  for (int overlap = 0; overlap < 2; ++overlap) {
    for (u64 i = 0; i < 0x8000; ++i) is[i] = want[i] = (char)(i * 5 + (i >> 7));
    C3(kMprotect, is + 0x4000, 0x4000, 1);
    const u64 n = 5000, dst = 0x4001 - n, src = overlap ? dst - 300 : 0x4100;
    for (u64 i = 0; i < n - 1; ++i) want[dst + i] = is[src + i];
    if (src >= 0x4000) C3(kMprotect, is + 0x8000, 0x4000, 1);
    atomic_store(&g_signals, 0);
    g_info.signo = 0;
    platform(kMove, (u64)is + dst, (u64)is + src, n);
    check(g_ran == 0x77 && g_info.signo && g_info.addr == (u64)is + 0x4000 && g_pc > 0x180004000 && g_pc < 0x180004100,
          overlap ? "memmove of overlapping bytes to a page that cannot be written" : "memmove to a page that cannot be written");
    bad = 0;
    for (u64 i = 0; i < 0x8000; ++i) bad += is[i] != want[i];
    same((u64)bad, 0, "  leaves what the guest's own code does");
    C3(kMprotect, is + 0x4000, 0x8000, 3);
  }
  g_info.signo = 0;
  C3(kMprotect, is + 0x4000, 0x4000, 0);
  platform(kSet, (u64)is + 0x4001 - 200, 3, 200);
  check(g_ran == 0x77 && g_info.signo && g_info.addr == (u64)is + 0x4000 && is[0x3fff] == 3, "memset to a page that is not there to write");
  C3(kMprotect, is + 0x4000, 0x4000, 3);

  // (kept for a person to read: nanoseconds a call)
  static const u64 timed[] = {16, 64, 256, 1024, 16384};
  for (unsigned s = 0; s < sizeof timed / sizeof *timed; ++s) {
    const u64 t0 = now();
    for (int i = 0; i < 100000; ++i) platform(kMove, (u64)want, (u64)is, timed[s]);
    say("      memmove of 0x"); number(timed[s]); say(" bytes, 100000 times, ticks 0x"); number(now() - t0); say("\n");
  }
}

int main(u64* sp) {
  int argc = (int)sp[1];
  char** argv = (char**)&sp[2];
  if (argc > 1) {
    say("ok    exec: ");
    say(argv[1]);
    say("\n");
    return 0;
  }
  say("hello from arm64 code\n");
  instructions();
  faults();
  signals();
  threads();
  code();
  platform_functions();
  if (C0(kFork).v1) {
    char* args[] = {"/bin/bare", "again", 0};
    char* env[] = {0};
    C3(kExecve, args[0], args, env);
    C1(kExit, 9);
  }
  int status = -1;
  C4(kWait4, -1, &status, 0, 0);
  same((u64)status, 0, "the program run again in a child ends well");
  say(failures ? "FAILED\n" : "done\n");
  return failures != 0;
}

asm(".section .text.start,\"ax\"\n.globl _start\n_start:\n  mov x0, sp\n  bl main\n  mov x16, #1\n  svc #0x80\n");
