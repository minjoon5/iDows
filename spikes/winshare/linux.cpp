// SPDX-License-Identifier: GPL-3.0-or-later

// The Linux half: makes a file in WSL's shared memory (a virtiofs mount whose files are Windows
// sections), starts the Windows half on it, and checks what that and the GPU write.
//   linux DIR windows.exe [arguments for it]
#include <errno.h>
#include <fcntl.h>
#include <linux/vm_sockets.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <thread>
#include <vector>

#include "shared.h"

static double now() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

static bool all(const uint32_t* p, size_t bytes, uint32_t want) {
  for (size_t i = 0; i < bytes / 4; i++)
    if (p[i] != want) {
      printf("linux: word %zu is %#x, not %#x\n", i, p[i], want);
      return false;
    }
  return true;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc < 3) return 2;
  char id[64] = {};
  FILE* f = fopen("/proc/sys/kernel/random/uuid", "r");
  if (!f || fscanf(f, "%60s", id) != 1) return 1;
  fclose(f);
  const std::string name = "{" + std::string(id) + "}", path = std::string(argv[1]) + "/" + name;
  int fd = open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) return printf("linux: open: %s\n", strerror(errno)), 1;
  void* at = MAP_FAILED;
  if (fallocate(fd, 0, 0, PROBE_SIZE) != 0)
    printf("linux: fallocate: %s\n", strerror(errno));
  else if ((at = mmap(nullptr, PROBE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED)
    printf("linux: mmap: %s\n", strerror(errno));
  if (at == MAP_FAILED) return unlink(path.c_str()), 1;
  auto* p = static_cast<Probe*>(at);
  auto* bulk = reinterpret_cast<uint32_t*>(static_cast<char*>(at) + PROBE_BULK);

  double t = now();
  for (size_t i = 0; i < PROBE_BULK_SIZE / 4; i++) bulk[i] = kFromLinux;
  const double first = now() - t;
  std::vector<char> own(PROBE_BULK_SIZE, 1);
  t = now();
  memcpy(own.data(), bulk, PROBE_BULK_SIZE);
  const double rd = now() - t;
  t = now();
  memcpy(bulk, own.data(), PROBE_BULK_SIZE);
  const double wr = now() - t;
  printf("linux: first write %.2f GB/s, read %.2f GB/s, write %.2f GB/s\n", PROBE_BULK_SIZE / first / 1e9,
         PROBE_BULK_SIZE / rd / 1e9, PROBE_BULK_SIZE / wr / 1e9);

  int listener = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_vm sa = {};
  sa.svm_family = AF_VSOCK;
  sa.svm_cid = VMADDR_CID_ANY;
  sa.svm_port = PROBE_PORT;
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0 || listen(listener, 1) != 0)
    printf("linux: vsock: %s\n", strerror(errno));

  const pid_t pid = fork();
  if (pid == 0) {
    std::vector<char*> args = {argv[2], const_cast<char*>(name.c_str())};
    for (int i = 3; i < argc; i++) args.push_back(argv[i]);
    args.push_back(nullptr);
    execvp(argv[2], args.data());
    printf("linux: %s: %s\n", argv[2], strerror(errno));
    _exit(127);
  }
  std::thread([listener] {
    int s = accept(listener, nullptr, nullptr);
    char c;
    while (s >= 0 && read(s, &c, 1) == 1 && write(s, &c, 1) == 1) {
    }
  }).detach();

  int status = 0;
  bool alive = true;
  auto wait_stage = [&](uint32_t stage) {
    const double end = now() + 60;
    while (p->stage < stage && alive && now() < end) {
      alive = waitpid(pid, &status, WNOHANG) == 0;
      if (alive) usleep(1000);
    }
    return p->stage >= stage;
  };
  bool ok = false;
  if (!wait_stage(1)) {
    printf("linux: Windows did not find the memory\n");
  } else {
    printf("linux: what Windows wrote: %s\n", all(bulk, PROBE_BULK_SIZE, kFromWindows) ? "ok" : "WRONG");
    t = now();
    uint32_t i = 1;
    for (; i <= PROBE_ROUNDS; i++) {
      p->ping = i;
      const double end = now() + 5;
      for (uint32_t n = 1; p->pong != i; n++) {
        __builtin_ia32_pause();
        if (n % 4096 == 0 && now() > end) break;
      }
      if (p->pong != i) break;
    }
    if (i > PROBE_ROUNDS)
      printf("linux: a word there and back: %.0f ns\n", (now() - t) / PROBE_ROUNDS * 1e9);
    else
      printf("linux: Windows did not answer round %u\n", i);
    if (wait_stage(2)) {
      __sync_synchronize();
      ok = all(bulk, PROBE_BULK_SIZE, kFromGpu);
      printf("linux: what the GPU wrote: %s\n", ok ? "ok" : "WRONG");
    } else {
      printf("linux: the GPU wrote nothing\n");
    }
  }
  if (alive) waitpid(pid, &status, 0);
  unlink(path.c_str());
  printf("%s\n", ok ? "RESULT: the GPU can use WSL's memory in place" : "RESULT: no");
  return !ok;
}
