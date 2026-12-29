// SPDX-License-Identifier: GPL-3.0-or-later

// Small loops, each stressing one thing iOS code does a lot. The same source is built for
// arm64 (run by the translator and by QEMU) and for the host. Prints: name, ns per
// operation (the best of three runs), and a checksum that must agree everywhere.
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define NOINLINE __attribute__((noinline))

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}
static uint64_t rnd(uint64_t* s) {
  *s ^= *s << 13, *s ^= *s >> 7, *s ^= *s << 17;
  return *s;
}

// Integer work: sorting, hashing.
static NOINLINE void quick(uint32_t* a, long lo, long hi) {
  while (lo < hi) {
    uint32_t p = a[(lo + hi) / 2];
    long i = lo, j = hi;
    while (i <= j) {
      while (a[i] < p) i++;
      while (a[j] > p) j--;
      if (i <= j) { uint32_t t = a[i]; a[i++] = a[j]; a[j--] = t; }
    }
    if (j - lo < hi - i) { quick(a, lo, j); lo = i; }
    else { quick(a, i, hi); hi = j; }
  }
}
static uint32_t buf32[1 << 16];
static uint64_t sort(long n) {
  uint64_t s = 88172645463325252ull, h = 0;
  for (long r = 0; r < n; r += 1 << 16) {
    for (long i = 0; i < 1 << 16; i++) buf32[i] = (uint32_t)rnd(&s);
    quick(buf32, 0, (1 << 16) - 1);
    h = h * 31 + buf32[1234];
  }
  return h;
}
static unsigned char bytes[1 << 16];
static uint64_t hash(long n) {
  uint64_t h = 14695981039346656037ull;
  for (long i = 0; i < n; i++) h = (h ^ bytes[i & 0xFFFF]) * 1099511628211ull;
  return h;
}

// Dynamic dispatch through a per-class cache, as objc_msgSend does.
typedef uint64_t (*imp)(void*, uint64_t);
struct bucket { uint64_t sel; imp fn; };
struct cls { uint64_t mask; struct bucket b[8]; };
struct obj { struct cls* isa; _Atomic uint64_t refs; uint64_t v; };
static NOINLINE uint64_t m0(void* o, uint64_t x) { return ((struct obj*)o)->v + x; }
static NOINLINE uint64_t m1(void* o, uint64_t x) { return ((struct obj*)o)->v ^ x; }
static NOINLINE uint64_t m2(void* o, uint64_t x) { return ((struct obj*)o)->v - x; }
static NOINLINE uint64_t m3(void* o, uint64_t x) { return ((struct obj*)o)->v * 3 + x; }
static struct cls classes[4];
static struct obj objs[64];
static NOINLINE uint64_t send(struct obj* o, uint64_t sel, uint64_t x) {
  struct cls* c = o->isa;
  uint64_t i = sel & c->mask;
  while (c->b[i].sel != sel) i = (i + 1) & c->mask;
  return c->b[i].fn(o, x);
}
static uint64_t dispatch(long n) {
  uint64_t x = 1;
  for (long i = 0; i < n; i++) x = send(&objs[(x ^ (uint64_t)i) & 63], 0x1000 + (uint64_t)(i & 3), x);
  return x;
}

// Reference counts nobody else touches: two atomics an operation.
static uint64_t retain(long n) {
  uint64_t x = 0;
  for (long i = 0; i < n; i++) {
    struct obj* o = &objs[i & 63];
    x += atomic_fetch_add_explicit(&o->refs, 1, memory_order_relaxed);
    atomic_fetch_sub_explicit(&o->refs, 1, memory_order_release);
  }
  return x;
}
static uint64_t lock_cas(long n) {
  static _Atomic uint32_t l;
  uint64_t x = 0;
  for (long i = 0; i < n; i++) {
    uint32_t want = 0;
    while (!atomic_compare_exchange_weak_explicit(&l, &want, 1, memory_order_acquire, memory_order_relaxed)) want = 0;
    x += (uint64_t)i;
    atomic_store_explicit(&l, 0, memory_order_release);
  }
  return x;
}

// A linked list bigger than the first cache: loads that wait on each other.
struct node { struct node* next; uint64_t v; uint64_t pad[2]; };
static struct node nodes[1 << 14];
static uint64_t chase(long n) {
  struct node* p = nodes;
  uint64_t x = 0;
  for (long i = 0; i < n; i++) x += p->v, p = p->next;
  return x;
}

// Compositing: source-over of premultiplied pixels, which compilers turn into NEON.
static unsigned char src[1 << 16], dst[1 << 16];
static uint64_t blend(long n) {
  for (long r = 0; r < n; r += 1 << 14)
    for (long i = 0; i < 1 << 16; i += 16)
      for (int k = 0; k < 16; k++) {
        unsigned a = 255 - src[(i + k) | 3], t = dst[i + k] * a + 128;
        dst[i + k] = (unsigned char)(src[i + k] + ((t + (t >> 8)) >> 8));
      }
  uint64_t h = 0;
  for (long i = 0; i < 1 << 16; i++) h = h * 31 + dst[i];
  return h;
}

static uint64_t fp(long n) {
  double m[4][4], v[4] = {1, 2, 3, 4};
  for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) m[i][j] = (i == j) + 1e-3 * (i - j);
  for (long r = 0; r < n; r++) {
    double o[4];
    for (int i = 0; i < 4; i++) o[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2] + m[i][3] * v[3];
    double k = 1 / (1 + (o[0] * o[0] + o[1] * o[1]) * 1e-3);
    for (int i = 0; i < 4; i++) v[i] = o[i] * k + 1e-2;
  }
  uint64_t h;
  memcpy(&h, &v[2], 8);
  return h;
}
static uint64_t copy(long n) {
  for (long i = 0; i < n; i++) memcpy(dst + (i & 15), src + (i & 31), 16384), src[i & 1023] ^= dst[100];
  return dst[77];
}
static uint64_t sys(long n) {
  uint64_t x = 0;
  for (long i = 0; i < n; i++) x += syscall(SYS_getuid) == 0;
  return x > 0 ? 1 : 1;
}

static void init(void) {
  uint64_t s = 1234567;
  for (int i = 0; i < 1 << 16; i++) bytes[i] = (unsigned char)rnd(&s), src[i] = (unsigned char)(rnd(&s) >> 1 & 127), dst[i] = (unsigned char)rnd(&s);
  imp f[4] = {m0, m1, m2, m3};
  for (int c = 0; c < 4; c++) {
    classes[c].mask = 7;
    for (int k = 0; k < 4; k++) classes[c].b[k] = (struct bucket){0x1000 + (uint64_t)k, f[(k + c) & 3]};
  }
  for (int i = 0; i < 64; i++) objs[i].isa = &classes[rnd(&s) & 3], objs[i].v = rnd(&s), objs[i].refs = 1;
  for (int i = 0; i < 1 << 14; i++) nodes[i].next = &nodes[(i * 5 + 1) & 16383], nodes[i].v = rnd(&s);
}

int main(int argc, char** argv) {
  static const struct { const char* name; uint64_t (*f)(long); long n; } t[] = {
      {"sort", sort, 1 << 20}, {"hash", hash, 30000000}, {"dispatch", dispatch, 10000000},
      {"retain", retain, 10000000}, {"lock", lock_cas, 10000000}, {"chase", chase, 20000000},
      {"blend", blend, 1 << 25}, {"fp", fp, 10000000}, {"memcpy16k", copy, 200000}, {"syscall", sys, 1000000},
  };
  for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
    if (argc > 1 && strcmp(argv[1], t[i].name)) continue;
    double best = 1e30;
    uint64_t h = 0;
    init();
    for (int r = 0; r < 3; r++) {
      double a = now();
      uint64_t x = t[i].f(t[i].n);
      double d = now() - a;
      if (d < best) best = d;
      h = h * 31 + x;
    }
    printf("%-10s %9.3f %016llx\n", t[i].name, best / (double)t[i].n, (unsigned long long)h);
    fflush(stdout);
  }
  return 0;
}
