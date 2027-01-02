// SPDX-License-Identifier: GPL-3.0-or-later

// The library's graphics device as gpu-host calls it, where the device is on Windows
// (gpu-device.exe, bridge.h): the few functions of reims_vgpu.h it uses, under their names.
//
// IDOWS_SHARED is the directory WSL's shared memory is mounted at, IDOWS_DEVICE the program.
// IDOWS_BRIDGE_TCP=1 has the socket on the loopback in place of Hyper-V's (for tests under Wine).
#pragma once
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vm_sockets.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bridge.h"
#include "reims_vgpu.h"
#include "reims_graphics_wire.h"

struct RvgGraphicsDevice {};

namespace bridge {

struct File {
  std::string name;
  int fd = -1;
  void* at = nullptr;
};

struct Far {
  File control, region, ram;
  Control* c = nullptr;
  int link = -1;
  RvgGraphicsCallbacks callbacks{};
  std::mutex post;      // the ring's one writer
  std::mutex calls;     // free_calls
  uint32_t free_calls = ~0u;
  RvgGraphicsDevice device;
};
inline Far g_far;

inline uint64_t now_us() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return static_cast<uint64_t>(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}

[[noreturn]] inline void lost(const char* what) {
  fprintf(stderr, "gpu-host: the graphics device on Windows: %s\n", what);
  _exit(1);
}

// A file of zeros in the shared memory, mapped.
inline bool make(File* f, uint64_t size) {
  const char* dir = getenv("IDOWS_SHARED");
  char id[40] = {};
  FILE* u = fopen("/proc/sys/kernel/random/uuid", "r");
  const bool named = u && fscanf(u, "%36s", id) == 1;
  if (u) fclose(u);
  if (!dir || !named) return false;
  f->name = "{" + std::string(id) + "}";
  const std::string path = std::string(dir) + "/" + f->name;
  f->fd = open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
  if (f->fd >= 0 && fallocate(f->fd, 0, 0, static_cast<off_t>(size)) == 0) {
    f->at = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, 0);
    if (f->at != MAP_FAILED) return true;
  }
  fprintf(stderr, "gpu-host: %s: %s\n", path.c_str(), strerror(errno));
  f->at = nullptr;
  if (f->fd >= 0) close(f->fd), unlink(path.c_str());
  f->fd = -1;
  return false;
}

inline void forget_name(const File& f) {
  if (f.fd >= 0) unlink((std::string(getenv("IDOWS_SHARED")) + "/" + f.name).c_str());
}

inline void put(uint32_t op, uint32_t a, uint32_t b, uint32_t call) {
  Far& f = g_far;
  {
    std::lock_guard<std::mutex> hold(f.post);
    const uint32_t at = f.c->posted.load(std::memory_order_relaxed);
    while (at - f.c->taken.load(std::memory_order_acquire) >= kRing) usleep(50);
    f.c->ring[at % kRing] = {op, a, b, call};
    f.c->posted.store(at + 1, std::memory_order_seq_cst);
  }
  if (f.c->device_sleeps.load(std::memory_order_seq_cst) && f.c->device_sleeps.exchange(0)) {
    const char wake = 1;
    if (send(f.link, &wake, 1, MSG_NOSIGNAL) != 1) lost("its socket closed");
  }
}

// `data`, where there is any, goes there and what the device wrote comes back.
inline uint32_t ask(uint32_t op, uint32_t a, uint32_t b, const void* data = nullptr, size_t size = 0,
                    void* out = nullptr, size_t room = 0) {
  Far& f = g_far;
  int slot = -1;
  while (slot < 0) {
    {
      std::lock_guard<std::mutex> hold(f.calls);
      if (f.free_calls) {
        slot = __builtin_ctz(f.free_calls);
        f.free_calls &= f.free_calls - 1;
      }
    }
    if (slot < 0) usleep(50);
  }
  Call& call = f.c->calls[slot];
  call.done.store(0, std::memory_order_relaxed);
  call.size = static_cast<uint32_t>(size);
  call.room = static_cast<uint32_t>(room);
  if (size) memcpy(call.data, data, size);
  put(op, a, b, static_cast<uint32_t>(slot));
  auto done = [&] { return call.done.load(std::memory_order_acquire) != 0; };
  if (!spin(done, now_us, 200))
    while (!done()) usleep(100);  // (the end of the other side ends this process: `listen_raised`)
  const uint32_t answer = call.answer;
  if (room) memcpy(out, call.data, room);
  std::lock_guard<std::mutex> hold(f.calls);
  f.free_calls |= 1u << slot;
  return answer;
}

inline void listen_raised() {
  Far& f = g_far;
  pthread_setname_np(pthread_self(), "gpu-bridge");
  auto ready = [&] { return f.c->raised.load(std::memory_order_acquire) != 0; };
  for (;;) {
    if (!spin(ready, now_us, kSpinUs)) {
      f.c->host_sleeps.store(1, std::memory_order_seq_cst);
      if (f.c->raised.load(std::memory_order_seq_cst) == 0) {
        char wake[64];
        const ssize_t n = recv(f.link, wake, sizeof wake, 0);
        if (n == 0 || (n < 0 && errno != EINTR)) lost("it ended (its log is above)");
      }
      f.c->host_sleeps.store(0, std::memory_order_seq_cst);
    }
    for (uint32_t v = f.c->raised.exchange(0, std::memory_order_acq_rel); v; v &= v - 1)
      if (f.callbacks.raise_interrupt) f.callbacks.raise_interrupt(f.callbacks.ctx, __builtin_ctz(v));
  }
}

// The socket the device's program connects to, and the port as that program takes it.
inline int listener(std::string* port) {
  if (getenv("IDOWS_BRIDGE_TCP")) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    if (s < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), n) || listen(s, 1) ||
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &n))
      return -1;
    *port = "tcp:" + std::to_string(ntohs(a.sin_port));
    return s;
  }
  int s = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_vm a = {};
  a.svm_family = AF_VSOCK;
  a.svm_cid = VMADDR_CID_ANY;
  a.svm_port = VMADDR_PORT_ANY;
  socklen_t n = sizeof a;
  if (s < 0 || bind(s, reinterpret_cast<sockaddr*>(&a), n) || listen(s, 1) ||
      getsockname(s, reinterpret_cast<sockaddr*>(&a), &n))
    return -1;
  *port = "hv:" + std::to_string(a.svm_port);
  return s;
}

// The surfaces' memory: a file the device's program maps too.
inline int surface_ram(uint64_t bytes, void** at) {
  if (!make(&g_far.ram, bytes)) return -1;
  *at = g_far.ram.at;
  return g_far.ram.fd;
}

inline RvgStatus start(const RvgGraphicsDeviceConfig* config, RvgGraphicsDevice** out) {
  Far& f = g_far;
  const char* program = getenv("IDOWS_DEVICE");
  if (!program || !make(&f.control, kControlSize) || !make(&f.region, kRegionSize)) return RVG_ERR_HOST_RESOURCES;
  f.callbacks = *config->callbacks;
  f.c = static_cast<Control*>(f.control.at);
  f.c->magic = kMagic;
  f.c->version = kVersion;
  if (config->memory_map && config->memory_map->range_count == 1) {
    f.c->ram_physical = config->memory_map->ranges[0].physical_address;
    f.c->ram_length = config->memory_map->ranges[0].physical_length;
  }
  std::string port;
  int listening = listener(&port);
  if (listening < 0) {
    fprintf(stderr, "gpu-host: no socket for the device on Windows: %s\n", strerror(errno));
    return RVG_ERR_HOST_RESOURCES;
  }
  std::vector<std::string> args = {program, f.control.name, f.region.name, f.ram.fd >= 0 ? f.ram.name : "-", port};
  if (const char* panel = getenv("IDOWS_WINDOW")) {  // the panel link's port, and where iDows is (Home in window.h)
    const char* distro = getenv("WSL_DISTRO_NAME");
    const passwd* user = getpwuid(getuid());
    char dir[4096];
    const bool known = distro && user && getcwd(dir, sizeof dir);
    args.insert(args.end(), {panel, known ? distro : "", known ? user->pw_name : "", known ? dir : ""});
  }
  std::vector<char*> argv;  // (nothing is allocated between the fork and the exec)
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  const pid_t pid = fork();
  if (pid == 0) {
    sigset_t none;
    sigemptyset(&none);
    pthread_sigmask(SIG_SETMASK, &none, nullptr);
    execv(program, argv.data());
    fprintf(stderr, "gpu-host: %s: %s\n", program, strerror(errno));
    _exit(127);
  }
  auto ended = [&] { return pid < 0 || waitpid(pid, nullptr, WNOHANG) != 0; };
  while (f.link < 0) {
    pollfd p = {listening, POLLIN, 0};
    if (poll(&p, 1, 200) > 0) {
      sockaddr_storage from;
      socklen_t n = sizeof from;
      const int s = accept4(listening, reinterpret_cast<sockaddr*>(&from), &n, SOCK_CLOEXEC);
      // It says the control page's name first, which only the program started here was told.
      std::string name(f.control.name.size(), 0);
      if (s >= 0 && recv(s, name.data(), name.size(), MSG_WAITALL) == static_cast<ssize_t>(name.size()) &&
          name == f.control.name)
        f.link = s;
      else if (s >= 0)
        close(s);
    } else if (ended()) {
      break;
    }
  }
  close(listening);
  // (creating the device takes it a second; a shader cache of an older driver, more)
  while (f.link >= 0 && f.c->state.load(std::memory_order_acquire) == 0) {
    if (ended()) break;
    usleep(2000);
  }
  for (const File* file : {&f.control, &f.region, &f.ram}) forget_name(*file);
  if (f.link < 0 || f.c->state.load() != 1) {
    fprintf(stderr, "gpu-host: the program on Windows made no device (status %u)\n", f.c->status);
    return f.c->status ? static_cast<RvgStatus>(f.c->status) : RVG_ERR_HOST_RESOURCES;
  }
  const int on = 1;
  setsockopt(f.link, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
  std::thread(listen_raised).detach();
  *out = &f.device;
  return RVG_OK;
}

}  // namespace bridge

extern "C" {
inline RvgStatus rvg_graphics_device_create(const RvgGraphicsDeviceConfig* config, RvgGraphicsDevice** device) {
  return bridge::start(config, device);
}
inline void* rvg_graphics_device_region(const RvgGraphicsDevice*, uint64_t* size) {
  if (size) *size = bridge::g_far.c->region_length;
  return bridge::g_far.region.at;
}
inline uint64_t rvg_graphics_device_pool_range(const RvgGraphicsDevice*, uint64_t* length) {
  if (length) *length = 0;
  return 0;
}
inline RvgStatus rvg_graphics_device_pool_added(RvgGraphicsDevice*, uint64_t) { return RVG_ERR_UNSUPPORTED; }
inline RvgStatus rvg_graphics_device_pool_removed(RvgGraphicsDevice*, uint64_t) { return RVG_ERR_UNSUPPORTED; }
inline uint32_t rvg_graphics_device_mmio_read(RvgGraphicsDevice*, uint64_t offset) {
  return bridge::ask(bridge::kRead, static_cast<uint32_t>(offset), 0);
}
inline void rvg_graphics_device_mmio_write_taking(RvgGraphicsDevice*, uint64_t offset, uint32_t value) {
  if (offset == RGFX_REG_DOORBELL)
    bridge::put(bridge::kWrite, static_cast<uint32_t>(offset), value, 0);
  else
    bridge::ask(bridge::kWriteWait, static_cast<uint32_t>(offset), value);
}
inline RvgStatus rvg_graphics_device_heap_texture_size(const RvgGraphicsDevice*, const uint8_t* msg, size_t size,
                                                       uint8_t* answer, size_t room) {
  if (!msg || !answer || size > bridge::kCallBytes || room > bridge::kCallBytes) return RVG_ERR_INVALID_ARGUMENT;
  return static_cast<RvgStatus>(bridge::ask(bridge::kTextureSize, 0, 0, msg, size, answer, room));
}
inline bool rvg_quiesce_for_exit(uint64_t ms) {
  return bridge::g_far.link < 0 || bridge::ask(bridge::kQuiesce, static_cast<uint32_t>(ms), 0) != 0;
}
}
