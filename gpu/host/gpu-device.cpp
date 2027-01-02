// SPDX-License-Identifier: GPL-3.0-or-later

// gpu-device.exe: reims-vgpu's graphics device on Windows' Vulkan driver, for a gpu-host in WSL
// (bridge.h), which starts it.
//
//   gpu-device.exe CONTROL REGION RAM PORT [PANEL DISTRO USER DIR]
//
// The first three are names of files in WSL's shared memory, which are sections under
// \Sessions\N\BaseNamedObjects\WSL\<the VM>\wslg here (RAM may be "-"); PORT is "hv:N", the VM's
// vsock port, or "tcp:N". With PANEL, the port of ikernel's panel link on the loopback interface, it
// shows iOS's screen in a window (window.cpp). It ends when gpu-host does.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winternl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <thread>
#include <vector>

#include "bridge.h"
#include "reims_vgpu.h"
#include "window.h"

extern "C" void rvg_graphics_give_region_memory(void* base, size_t length);

namespace {
using namespace bridge;

Control* g;
SOCKET g_link = INVALID_SOCKET;

uint64_t now_us() {
  static const uint64_t hz = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return static_cast<uint64_t>(f.QuadPart); }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  const uint64_t t = static_cast<uint64_t>(c.QuadPart);
  return t / hz * 1000000 + t % hz * 1000000 / hz;
}

template <typename F>
F nt(const char* name) {
  return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ntdll.dll"), name)));
}
using Open = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
using QueryDir = NTSTATUS(NTAPI*)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);

NTSTATUS open_named(const char* call, ACCESS_MASK access, std::wstring path, HANDLE* out) {
  UNICODE_STRING s = {static_cast<USHORT>(path.size() * 2), static_cast<USHORT>(path.size() * 2), path.data()};
  OBJECT_ATTRIBUTES a = {};
  a.Length = sizeof a;
  a.ObjectName = &s;
  a.Attributes = OBJ_CASE_INSENSITIVE;
  return nt<Open>(call)(out, access, &a);
}

std::wstring wide(const char* s) { return std::wstring(s, s + strlen(s)); }

std::wstring sections() {
  DWORD session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  return (session ? L"\\Sessions\\" + std::to_wstring(session) : L"") + L"\\BaseNamedObjects\\WSL";
}

// The file's bytes, from the section of VM `vm`; `vm` is found where it is empty.
void* view(std::wstring* vm, const char* name) {
  HANDLE h = nullptr;
  const ACCESS_MASK access = SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY;
  if (vm->empty()) {
    HANDLE dir;
    if (NTSTATUS r = open_named("NtOpenDirectoryObject", 3 /* query, traverse */, sections(), &dir)) {
      fprintf(stderr, "gpu-device: no shared memory of WSL's (%#lx)\n", static_cast<unsigned long>(r));
      return nullptr;
    }
    std::vector<char> buf(65536);
    ULONG at = 0, got = 0;
    while (!h && nt<QueryDir>("NtQueryDirectoryObject")(dir, buf.data(), static_cast<ULONG>(buf.size()), TRUE, FALSE, &at, &got) == 0) {
      auto* e = reinterpret_cast<UNICODE_STRING*>(buf.data());
      const std::wstring id(e->Buffer, e->Length / 2);
      if (open_named("NtOpenSection", access, sections() + L"\\" + id + L"\\wslg\\" + wide(name), &h) == 0) *vm = id;
      else h = nullptr;
    }
    CloseHandle(dir);
  } else if (open_named("NtOpenSection", access, sections() + L"\\" + *vm + L"\\wslg\\" + wide(name), &h)) {
    h = nullptr;
  }
  void* at = h ? MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0) : nullptr;
  if (!at) fprintf(stderr, "gpu-device: the shared file %s cannot be mapped (error %lu)\n", name, GetLastError());
  return at;
}

SOCKET connect_to(const std::wstring& vm, const char* port) {
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
  if (!strncmp(port, "tcp:", 4)) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<u_short>(atoi(port + 4)));
    const DWORD on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
    return connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) ? INVALID_SOCKET : s;
  }
  struct { ADDRESS_FAMILY family; USHORT reserved; GUID vm, service; } a = {};  // SOCKADDR_HV
  unsigned v[11];
  if (strncmp(port, "hv:", 3) ||
      swscanf(vm.c_str() + (vm[0] == L'{'), L"%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &v[0], &v[1], &v[2], &v[3], &v[4],
              &v[5], &v[6], &v[7], &v[8], &v[9], &v[10]) != 11)
    return INVALID_SOCKET;
  a.family = 34;  // AF_HYPERV
  a.vm = {v[0], static_cast<USHORT>(v[1]), static_cast<USHORT>(v[2]), {}};
  for (int i = 0; i < 8; i++) a.vm.Data4[i] = static_cast<BYTE>(v[3 + i]);
  // a vsock port of the VM's, as a service
  a.service = {strtoul(port + 3, nullptr, 10), 0xfacb, 0x11e6, {0xbd, 0x58, 0x64, 0x00, 0x6a, 0x79, 0x86, 0xd3}};
  SOCKET s = socket(34, SOCK_STREAM, 1 /* HV_PROTOCOL_RAW */);
  return s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) ? INVALID_SOCKET : s;
}

void raise(void*, uint32_t vector) {
  g->raised.fetch_or(1u << (vector & 31), std::memory_order_seq_cst);
  if (g->host_sleeps.load(std::memory_order_seq_cst) && g->host_sleeps.exchange(0)) {
    const char wake = 1;
    send(g_link, &wake, 1, 0);
  }
}

uint32_t answer(RvgGraphicsDevice* device, const Entry& e) {
  switch (e.op) {
    case kWrite:
    case kWriteWait:
      rvg_graphics_device_mmio_write_taking(device, e.a, e.b);
      return 0;
    case kRead:
      return rvg_graphics_device_mmio_read(device, e.a);
    case kTextureSize: {
      Call& c = g->calls[e.call % kCalls];
      std::vector<uint8_t> in(c.data, c.data + std::min(c.size, kCallBytes));
      return rvg_graphics_device_heap_texture_size(device, in.data(), in.size(), c.data, std::min(c.room, kCallBytes));
    }
    case kQuiesce:
      return rvg_quiesce_for_exit(e.a);
  }
  return 0;
}
}  // namespace

void end_device() {
  remove_icon();
  rvg_quiesce_for_exit(2000);
  TerminateProcess(GetCurrentProcess(), 0);
  for (;;) Sleep(INFINITE);
}

int main(int argc, char** argv) {
  if (argc == 2 && !strcmp(argv[1], "--show")) return show_running();
  if (argc == 2 && !strcmp(argv[1], "--error")) return show_error();
  if (argc == 4 && !strcmp(argv[1], "--choose")) return choose_system(!strcmp(argv[2], "mac"), argv[3]);
  if (argc == 6 && !strcmp(argv[1], "--terminal")) return run_in_terminal(argv[2], argv[3], argv[4], argv[5]);
  setvbuf(stderr, nullptr, _IONBF, 0);
  if (argc != 5 && argc != 9) {
    fprintf(stderr, "usage: gpu-device CONTROL REGION RAM PORT [PANEL DISTRO USER DIR] (gpu-host starts it)\n");
    return 2;
  }
  std::wstring vm;
  g = static_cast<Control*>(view(&vm, argv[1]));
  void* region = g ? view(&vm, argv[2]) : nullptr;
  const bool has_ram = strcmp(argv[3], "-") != 0;
  void* ram = region && has_ram ? view(&vm, argv[3]) : nullptr;
  if (!region || (has_ram && !ram)) return 1;
  if (g->magic != kMagic || g->version != kVersion) {
    fprintf(stderr, "gpu-device: gpu-host is of another version\n");
    return 1;
  }
  g_link = connect_to(vm, argv[4]);
  if (g_link == INVALID_SOCKET) {
    fprintf(stderr, "gpu-device: no socket to WSL (error %d)\n", WSAGetLastError());
    return 1;
  }
  send(g_link, argv[1], static_cast<int>(strlen(argv[1])), 0);
  // (Windows' timers tick every 15.6 ms otherwise, and a program with no window is run slowly to
  // save power: both hold frames up)
  timeBeginPeriod(1);
  PROCESS_POWER_THROTTLING_STATE power = {PROCESS_POWER_THROTTLING_CURRENT_VERSION,
      PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 4 /* IGNORE_TIMER_RESOLUTION */, 0};
  SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power, sizeof power);

  rvg_graphics_give_region_memory(region, kRegionSize);
  RvgMemoryRange range = {};
  range.physical_address = g->ram_physical;
  range.physical_length = g->ram_length;
  range.host_address = ram;
  RvgMemoryMap map = {&range, 1};
  RvgGraphicsCallbacks callbacks = {};
  callbacks.struct_size = sizeof callbacks;
  callbacks.raise_interrupt = raise;
  RvgGraphicsDeviceConfig config = {};
  config.struct_size = sizeof config;
  config.callbacks = &callbacks;
  config.guest_arch = RVG_GUEST_ARCH_ARM64;
  if (ram) config.memory_map = &map;
  RvgGraphicsDevice* device = nullptr;
  g->status = rvg_graphics_device_create(&config, &device);
  uint64_t size = 0;
  if (device && rvg_graphics_device_region(device, &size) != region) {
    fprintf(stderr, "gpu-device: the device's region of %llu MiB is not in the shared memory\n",
            static_cast<unsigned long long>(size >> 20));
    device = nullptr;
  }
  g->region_length = size;
  g->state.store(device ? 1 : 2, std::memory_order_release);
  if (!device) return 1;
  if (argc == 9) show_window(ram, g->ram_length, atoi(argv[5]), {argv[6], argv[7], argv[8]});

  uint32_t at = 0;
  auto ready = [&] { return g->posted.load(std::memory_order_acquire) != at; };
  for (;;) {
    if (!spin(ready, now_us, kSpinUs)) {
      g->device_sleeps.store(1, std::memory_order_seq_cst);
      if (g->posted.load(std::memory_order_seq_cst) == at) {
        char wake[64];
        if (recv(g_link, wake, sizeof wake, 0) <= 0) {
          fprintf(stderr, "gpu-device: gpu-host ended\n");
          end_device();
        }
      }
      g->device_sleeps.store(0, std::memory_order_seq_cst);
    }
    while (ready()) {
      const Entry e = g->ring[at % kRing];
      g->taken.store(++at, std::memory_order_release);
      const uint32_t a = answer(device, e);
      if (e.op != kWrite) {
        Call& c = g->calls[e.call % kCalls];
        c.answer = a;
        c.done.store(1, std::memory_order_release);
      }
    }
  }
}
