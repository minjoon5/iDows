// SPDX-License-Identifier: GPL-3.0-or-later

// What an operating system asks of the translator beyond speed:
//   threads N   N threads share counters, a lock and a compare-and-swap list
//   idle N      N threads that each run a little code, then wait (iOS has hundreds)
//   fork        a child goes on in the translation it inherited, sharing an atomic
//   fault       a store to a page that is not mapped; the reported pc must be its own
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { kOps = 1000000 };
static _Atomic uint64_t count;
static _Atomic uint32_t lock;
static uint64_t plain;
struct item { struct item* next; };
static _Atomic(struct item*) head;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready, go, workers;

static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void* worker(void* arg) {
  struct item* items = malloc(1000 * sizeof *items);
  for (int i = 0; i < kOps / workers; i++) {
    atomic_fetch_add(&count, 1);
    if (i % 16 == 0) {  // a spin lock around plain memory shows a lost or reordered access
      uint32_t z = 0;
      while (!atomic_compare_exchange_weak_explicit(&lock, &z, 1, memory_order_acquire, memory_order_relaxed)) z = 0, sched_yield();
      plain++;
      atomic_store_explicit(&lock, 0, memory_order_release);
    }
    if (i < 1000) {
      items[i].next = atomic_load(&head);
      while (!atomic_compare_exchange_weak(&head, &items[i].next, &items[i])) {}
    }
  }
  return arg;
}
static void* idler(void* arg) {
  char b[64];
  snprintf(b, sizeof b, "%d %g", (int)(intptr_t)arg, 1.5);
  pthread_mutex_lock(&mu);
  ready++;
  pthread_cond_broadcast(&cv);
  while (!go) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  return arg;
}

int main(int argc, char** argv) {
  const char* what = argc > 1 ? argv[1] : "";
  const int n = argc > 2 ? atoi(argv[2]) : 4;
  static pthread_t t[2048];
  if (!strcmp(what, "threads")) {
    workers = n;
    double a = now();
    for (int i = 0; i < n; i++) pthread_create(&t[i], 0, worker, 0);
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    a = now() - a;
    long len = 0, want = 0, wlen = (long)n * 1000;
    for (struct item* p = head; p; p = p->next) len++;
    for (int k = 0; k < n; k++) want += (kOps / n + 15) / 16;
    const int ok = count == (uint64_t)(kOps / n * n) && plain == (uint64_t)want && len == wlen;
    printf("threads %d: %s, %.1f ms\n", n, ok ? "ok" : "LOST UPDATES", a);
    return !ok;
  }
  if (!strcmp(what, "idle")) {
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 128 << 10);
    double a = now();
    for (int i = 0; i < n; i++) if (pthread_create(&t[i], &at, idler, (void*)(intptr_t)i)) return puts("cannot create"), 1;
    pthread_mutex_lock(&mu);
    while (ready < n) pthread_cond_wait(&cv, &mu);
    char b[4096] = {0};
    FILE* f = fopen("/proc/self/statm", "r");
    long pages = 0, rss = 0;
    if (f && fgets(b, sizeof b, f)) sscanf(b, "%ld %ld", &pages, &rss);
    printf("idle %d: %ld MiB resident, %.2f ms to start one\n", n, rss / 256, (now() - a) / n);
    go = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < n; i++) pthread_join(t[i], 0);
    return 0;
  }
  if (!strcmp(what, "fork")) {
    _Atomic uint64_t* shared = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    double a = now();
    enum { kids = 20 };
    for (int i = 0; i < kids; i++) {
      pid_t p = fork();
      if (p == 0) {
        for (int k = 0; k < 100000; k++) atomic_fetch_add(shared, 1);
        _exit(i);
      }
    }
    int st, codes = 0;
    while (wait(&st) > 0) codes += WEXITSTATUS(st);
    const int ok = *shared == kids * 100000ull && codes == kids * (kids - 1) / 2;
    printf("fork: %s, %.1f ms\n", ok ? "ok" : "WRONG", now() - a);
    return !ok;
  }
  if (!strcmp(what, "fault")) {
#ifdef __aarch64__
    char* bad = mmap(0, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t pc;
    __asm__ volatile("adrp %0, fault_site\n add %0, %0, :lo12:fault_site" : "=r"(pc));
    printf("expect write fault at %p, pc %#llx\n", (void*)(bad + 24), (unsigned long long)pc);
    fflush(stdout);
    __asm__ volatile("add x9, %0, #8\n mov x10, #3\nfault_site: str x10, [x9, #16]\n add x10, x10, #1" : : "r"(bad) : "x9", "x10", "memory");
#endif
    return 0;
  }
  return 2;
}
