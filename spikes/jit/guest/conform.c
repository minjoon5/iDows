// SPDX-License-Identifier: GPL-3.0-or-later

// Runs instructions iPhone14,7's processor has and iOS uses, over many operands, one group a
// run: `conform` lists the groups, `conform GROUP` prints a checksum of every result. QEMU's
// checksum is the reference. The pac, pacga and rcpcneg groups check themselves: under the translator a pointer is
// never changed, which is what ikernel asks of a processor by switching the keys off.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t u64;
static u64 seed, sum;
static u64 rnd(void) { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed; }
static void add(u64 v) { sum = (sum ^ v) * 1099511628211ull; sum ^= sum >> 29; }
// Values at the edges as often as values in the middle.
static u64 pick(void) {
  static const u64 e[] = {0, 1, ~0ull, 0x7F, 0x80, 0x7FFF, 0x8000, 0x7FFFFFFF, 0x80000000, 1ull << 63, ~0ull >> 1};
  u64 r = rnd();
  return r & 1 ? e[(r >> 8) % 11] : rnd();
}
#define ROUNDS 2000
#define ARCH ".arch armv8.6-a+fp16+fp16fml+sha3+sm4+crypto+rcpc+lse+pauth\n"

#define RMW(INS, W) for (int i = 0; i < ROUNDS; i++) { \
    u64 mem[2] = {pick(), pick()}, in = pick(), out = rnd(); \
    __asm__ volatile(ARCH INS " %" W "2, %" W "0, [%1]" : "+&r"(out) : "r"(mem), "r"(in) : "memory"); \
    add(mem[0]), add(mem[1]), add(out); }
#define RMWS(N) RMW(N "alb", "w") RMW(N "h", "w") RMW(N "al", "w") RMW(N "a", "x") RMW(N "l", "x")
static void g_lse(void) {
  RMWS("ldadd") RMWS("ldclr") RMWS("ldeor") RMWS("ldset") RMWS("ldsmax") RMWS("ldsmin") RMWS("ldumax") RMWS("ldumin") RMWS("swp")
}
#define CASX(INS, W) for (int i = 0; i < ROUNDS; i++) { \
    u64 mem[2] = {pick(), pick()}, want = i & 1 ? mem[0] : pick(), next = pick(); \
    __asm__ volatile(ARCH INS " %" W "0, %" W "2, [%1]" : "+&r"(want) : "r"(mem), "r"(next) : "memory"); \
    add(mem[0]), add(mem[1]), add(want); }
static void g_cas(void) { CASX("casalb", "w") CASX("cash", "w") CASX("casal", "w") CASX("casa", "x") CASX("casl", "x") }
static void g_casp(void) {
  for (int i = 0; i < ROUNDS; i++) {
    u64 mem[2] __attribute__((aligned(16))) = {pick(), pick()};
    register u64 a __asm__("x2") = i & 1 ? mem[0] : pick();
    register u64 b __asm__("x3") = i & 1 ? mem[1] : pick();
    register u64 c __asm__("x4") = pick();
    register u64 d __asm__("x5") = pick();
    register u64* p __asm__("x6") = mem;
    __asm__ volatile(ARCH "caspal x2, x3, x4, x5, [x6]" : "+r"(a), "+r"(b) : "r"(c), "r"(d), "r"(p) : "memory");
    u64 ra = a, rb = b;
    add(mem[0]), add(mem[1]), add(ra), add(rb);
  }
}
static void g_excl(void) {
  for (int i = 0; i < ROUNDS; i++) {
    u64 mem[2] __attribute__((aligned(16))) = {pick(), pick()}, in = pick(), a, b;
    uint32_t st;
    __asm__ volatile("1: ldaxr %0, [%3]\n add %1, %0, %4\n stlxr %w2, %1, [%3]\n cbnz %w2, 1b" : "=&r"(a), "=&r"(b), "=&r"(st) : "r"(mem), "r"(in) : "memory");
    add(a), add(mem[0]);
    __asm__ volatile("1: ldaxp %0, %1, [%3]\n stlxp %w2, %1, %0, [%3]\n cbnz %w2, 1b" : "=&r"(a), "=&r"(b), "=&r"(st) : "r"(mem) : "memory");
    add(a), add(b), add(mem[0]), add(mem[1]);
    __asm__ volatile("1: ldxrb %w0, [%3]\n eor %1, %0, %4\n stxrb %w2, %w1, [%3]\n cbnz %w2, 1b" : "=&r"(a), "=&r"(b), "=&r"(st) : "r"(mem), "r"(in) : "memory");
    add(a), add(mem[0]);
  }
}
#define LD(INS, W) for (int i = 0; i < ROUNDS / 10; i++) { u64 mem[6] __attribute__((aligned(16))), o = rnd(); for (int k = 0; k < 6; k++) mem[k] = pick(); \
    __asm__ volatile(ARCH INS : "+&r"(o) : "r"(mem + 2) : "memory"); add(o); }
static void g_rcpc(void) {
  LD("ldapr %0, [%1]", "") LD("ldapr %w0, [%1]", "") LD("ldaprb %w0, [%1]", "") LD("ldaprh %w0, [%1]", "")
  LD("ldapur %0, [%1, #3]", "") LD("ldapurb %w0, [%1, #5]", "") LD("ldapursb %0, [%1, #7]", "") LD("ldapursb %w0, [%1, #7]", "")
  LD("ldapursh %0, [%1, #2]", "") LD("ldapursw %0, [%1, #4]", "")
  for (int i = 0; i < ROUNDS / 10; i++) {
    u64 mem[4] __attribute__((aligned(16))) = {pick(), pick(), pick(), pick()}, v = pick();
    __asm__ volatile(ARCH "stlur %1, [%0, #5]\n stlurb %w1, [%0, #1]\n stlurh %w1, [%0, #14]" : : "r"(mem + 2), "r"(v) : "memory");
    for (int k = 0; k < 4; k++) add(mem[k]);
  }
}
// Checks itself: QEMU 8.2 takes the offset of these as unsigned.
static void g_rcpcneg(void) {
  u64 bad = 0;
  for (int i = 0; i < ROUNDS / 10; i++) {
    u64 mem[4] __attribute__((aligned(16))) = {pick(), pick(), pick(), pick()}, v = pick(), o, want;
    memcpy(&want, (char*)mem + 3, 8);
    __asm__ volatile(ARCH "ldapur %0, [%1, #-13]" : "=r"(o) : "r"(mem + 2) : "memory");
    bad += o != want;
    __asm__ volatile(ARCH "stlur %1, [%0, #-15]" : : "r"(mem + 2), "r"(v) : "memory");
    memcpy(&want, (char*)mem + 1, 8);
    bad += v != want;
  }
  add(bad);
}
static u64 callee(u64 x) { return x + 7; }
static void g_pac(void) {
  u64 bad = 0;
  for (int i = 0; i < ROUNDS; i++) {
    u64 p = (u64)&sum, q = p, m = rnd(), r;
    __asm__ volatile(ARCH "pacia %0, %1\n autia %0, %1\n pacdb %0, %1\n autdb %0, %1\n paciza %0\n autiza %0" : "+r"(q) : "r"(m));
    bad += q != p;
    q = p;
    __asm__ volatile(ARCH "pacda %0, %1\n xpacd %0\n pacib %0, %1\n xpaci %0" : "+r"(q) : "r"(m));
    bad += q != p;
    register u64 x0 __asm__("x0") = m;
    register u64 f __asm__("x9") = (u64)callee;
    __asm__ volatile(ARCH "mov x10, #77\n pacia x9, x10\n blraa x9, x10" : "+r"(x0), "+r"(f) : : "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x30", "cc", "memory");
    r = x0;
    bad += r != m + 7;
    __asm__ volatile(ARCH "mov x9, x30\n bl 1f\n b 2f\n1: pacibsp\n mov %0, #5\n retab\n2: mov x30, x9\n adr x10, 3f\n paciza x10\n braaz x10\n brk #1\n3:" : "=r"(r) : : "x9", "x10", "x30");
    bad += r != 5;
    u64 mem[4] = {1, 2, m, 4}, *at = mem;
    __asm__ volatile(ARCH "pacdza %1\n ldraa %0, [%1, #16]!\n" : "=&r"(r), "+&r"(at) : : "memory");
    bad += r != m || at != mem + 2;
  }
  add(bad);
}
static void g_pacga(void) {
  u64 bad = 0;
  for (int i = 0; i < ROUNDS; i++) {
    u64 a = rnd(), b = rnd(), x, y, z;
    __asm__ volatile(ARCH "pacga %0, %3, %4\n pacga %1, %3, %4\n pacga %2, %4, %3" : "=&r"(x), "=&r"(y), "=&r"(z) : "r"(a), "r"(b));
    bad += x != y || (uint32_t)x != 0 || x == z;
  }
  add(bad);
}

typedef struct { u64 d[2]; } v128 __attribute__((aligned(16)));
// Lanes that make sense as the group's element type: integers and floats at their edges.
static void lanes(v128* v, int half) {
  static const uint16_t h[] = {0, 0x8000, 0x3C00, 0xBC00, 0x7BFF, 0x0400, 0x0001, 0x7C00, 0xFC00, 0x4248, 0x3555, 0x5640};
  static const uint32_t s[] = {0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F7FFFFF, 0x7F800000, 0x40490FDB, 0x4F000000, 0xCF000000, 0x3EAAAAAB};
  for (int i = 0; i < 2; i++) {
    if (half == 1) for (int k = 0; k < 4; k++) v->d[i] = v->d[i] << 16 | h[rnd() % 12];
    else if (half == 2) for (int k = 0; k < 2; k++) v->d[i] = v->d[i] << 32 | s[rnd() % 10];
    else v->d[i] = pick();
  }
}
#define VEC(KIND, INS) for (int i = 0; i < ROUNDS / 4; i++) { v128 a, b, c; lanes(&a, KIND), lanes(&b, KIND), lanes(&c, KIND); \
    __asm__ volatile(ARCH "ldr q0, [%0]\n ldr q1, [%1]\n ldr q2, [%2]\n" INS "\n str q0, [%0]" : : "r"(&a), "r"(&b), "r"(&c) : "v0", "v1", "v2", "x9", "cc", "memory"); \
    add(a.d[0]), add(a.d[1]); }
static void g_fp16s(void) { VEC(1, "fadd h0, h1, h2") VEC(1, "fmul h0, h1, h2") VEC(1, "fcvt s0, h1") VEC(2, "fcvt h0, s1") VEC(1, "fcvtzs w9, h1\n fmov s0, w9") VEC(1, "fmadd h0, h0, h1, h2") }
static void g_fp16v(void) { VEC(1, "fadd v0.8h, v1.8h, v2.8h") VEC(1, "fmul v0.8h, v1.8h, v2.8h") VEC(1, "fmla v0.8h, v1.8h, v2.8h") VEC(1, "fcmgt v0.8h, v1.8h, v2.8h") VEC(1, "fcvtl v0.4s, v1.4h") VEC(2, "fcvtn v0.4h, v1.4s") }
static void g_fhm(void) { VEC(1, "fmlal v0.4s, v1.4h, v2.4h") }
static void g_dot(void) { VEC(0, "sdot v0.4s, v1.16b, v2.16b") VEC(0, "udot v0.4s, v1.16b, v2.4b[2]") }
static void g_i8mm(void) { VEC(0, "smmla v0.4s, v1.16b, v2.16b") VEC(0, "usdot v0.4s, v1.16b, v2.16b") }
static void g_bf16(void) { VEC(2, "bfdot v0.4s, v1.8h, v2.8h") }
static void g_rdm(void) { VEC(0, "sqrdmlah v0.4s, v1.4s, v2.4s") VEC(0, "sqrdmlsh v0.8h, v1.8h, v2.8h") }
static void g_fcma(void) { VEC(2, "fcmla v0.4s, v1.4s, v2.4s, #90") VEC(2, "fcadd v0.4s, v1.4s, v2.4s, #270") }
static void g_sha3(void) { VEC(0, "eor3 v0.16b, v0.16b, v1.16b, v2.16b") VEC(0, "bcax v0.16b, v0.16b, v1.16b, v2.16b") VEC(0, "rax1 v0.2d, v1.2d, v2.2d") VEC(0, "xar v0.2d, v1.2d, v2.2d, #11") }
static void g_sha512(void) { VEC(0, "sha512h q0, q1, v2.2d") VEC(0, "sha512h2 q0, q1, v2.2d") VEC(0, "sha512su0 v0.2d, v1.2d") VEC(0, "sha512su1 v0.2d, v1.2d, v2.2d") }
static void g_sha(void) { VEC(0, "sha256h q0, q1, v2.4s") VEC(0, "sha256su1 v0.4s, v1.4s, v2.4s") VEC(0, "sha1c q0, s1, v2.4s") }
static void g_aes(void) { VEC(0, "aese v0.16b, v1.16b\n aesmc v0.16b, v0.16b") VEC(0, "aesd v0.16b, v1.16b\n aesimc v0.16b, v0.16b") VEC(0, "pmull v0.1q, v1.1d, v2.1d") }
static void g_frint(void) { VEC(2, "frint32z v0.4s, v1.4s") VEC(2, "frint64x s0, s1") }
static void g_neon(void) { VEC(0, "uqadd v0.16b, v1.16b, v2.16b") VEC(0, "sqrdmulh v0.8h, v1.8h, v2.8h") VEC(0, "tbl v0.16b, {v1.16b}, v2.16b") VEC(0, "uhadd v0.8h, v1.8h, v2.8h") VEC(2, "fmla v0.4s, v1.4s, v2.4s") VEC(2, "fcvtzs v0.4s, v1.4s") VEC(2, "frecpe v0.4s, v1.4s") VEC(0, "sshl v0.4s, v1.4s, v2.4s") VEC(2, "fmaxnm v0.4s, v1.4s, v2.4s") }
static void g_jscvt(void) {
  for (int i = 0; i < ROUNDS; i++) {
    double d = i & 1 ? (double)(int64_t)rnd() * 1e-6 : (double)(int64_t)rnd();
    uint32_t r;
    __asm__ volatile(ARCH "fjcvtzs %w0, %d1" : "=r"(r) : "w"(d) : "cc");
    add(r);
  }
}
static void g_crc(void) {
  for (int i = 0; i < ROUNDS; i++) {
    uint32_t c = (uint32_t)rnd();
    u64 v = pick();
    __asm__ volatile(ARCH "crc32cx %w0, %w0, %1\n crc32b %w0, %w0, %w1" : "+r"(c) : "r"(v));
    add(c);
  }
}
static void g_flagm(void) {
  for (int i = 0; i < ROUNDS; i++) {
    u64 a = pick(), b = pick(), f;
    __asm__ volatile(ARCH "cmp %1, %2\n cfinv\n mrs %0, nzcv" : "=r"(f) : "r"(a), "r"(b) : "cc");
    add(f);
    __asm__ volatile(ARCH "rmif %1, #13, #5\n mrs %0, nzcv" : "=r"(f) : "r"(a) : "cc");
    add(f & 0x50000000);
  }
}
static void g_setf(void) {
  for (int i = 0; i < ROUNDS; i++) {
    u64 a = pick(), f;
    __asm__ volatile(ARCH "cmp %1, #0\n setf8 %w1\n mrs %0, nzcv" : "=r"(f) : "r"(a) : "cc");
    add(f);
  }
}
static void g_sys(void) {
  u64 a, b;
  __asm__ volatile("isb\n mrs %0, cntvct_el0\n isb\n mrs %1, cntvct_el0" : "=r"(a), "=r"(b));
  add(b >= a && a != 0);
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(a));
  static char z[4096] __attribute__((aligned(2048)));  // the block is up to 2 KiB

  memset(z, 1, sizeof z);
  __asm__ volatile("dc zva, %0\n dsb ish\n dmb ishld" : : "r"(z) : "memory");
  u64 t = 0;
  for (int i = 0; i < 64; i++) t += (u64)z[i];
  add(t);
}
static void g_hint(void) { __asm__ volatile(ARCH "bti c\n csdb\n yield\n paciasp\n autiasp\n xpaclri" : : : "x30"); add(1); }
static void g_sb(void) { __asm__ volatile(".inst 0xd50330ff"); add(1); }
static void g_dit(void) { u64 a; __asm__ volatile("mrs %0, s3_3_c4_c2_5\n msr s3_3_c4_c2_5, %0" : "=r"(a)); add(a); }

int main(int argc, char** argv) {
#define G(n) {#n, g_##n}
  static const struct { const char* name; void (*f)(void); } t[] = {
      G(lse), G(cas), G(casp), G(excl), G(rcpc), G(rcpcneg), G(pac), G(pacga), G(neon), G(aes), G(sha), G(sha512), G(sha3), G(crc), G(dot),
      G(fcma), G(flagm), G(sys), G(hint), G(setf), G(rdm), G(fp16s), G(fp16v), G(fhm), G(i8mm), G(bf16), G(frint), G(jscvt), G(sb), G(dit)};
  for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
    if (argc < 2) { puts(t[i].name); continue; }
    if (strcmp(argv[1], t[i].name)) continue;
    seed = 0x123456789ABCDEFull, sum = 14695981039346656037ull;
    t[i].f();
    printf("%016llx\n", (unsigned long long)sum);
  }
  return 0;
}
