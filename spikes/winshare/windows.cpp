// SPDX-License-Identifier: GPL-3.0-or-later

// The Windows half: finds the section of that name under \Sessions\N\BaseNamedObjects\WSL\<VM>\wslg
// (where WSL's service, src/windows/common/GuestDeviceManager.cpp, puts the shared memory's), gives
// it to Vulkan as host memory and has the GPU read and write it.
//   windows.exe NAME
#include <winsock2.h>
#include <windows.h>
#include <winternl.h>

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "shared.h"

using OpenDir = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
using QueryDir = NTSTATUS(NTAPI*)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);
using OpenSection = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
struct DirEntry { UNICODE_STRING name, type; };

static double now() {
  LARGE_INTEGER c, f;
  QueryPerformanceCounter(&c);
  QueryPerformanceFrequency(&f);
  return static_cast<double>(c.QuadPart) / f.QuadPart;
}

template <typename F>
static F nt(const char* name) {
  return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ntdll.dll"), name)));
}

static NTSTATUS open_section(const std::wstring& path, HANDLE* out) {
  UNICODE_STRING s = {static_cast<USHORT>(path.size() * 2), static_cast<USHORT>(path.size() * 2),
                      const_cast<PWSTR>(path.c_str())};
  OBJECT_ATTRIBUTES a = {};
  a.Length = sizeof a;
  a.ObjectName = &s;
  a.Attributes = OBJ_CASE_INSENSITIVE;
  return nt<OpenSection>("NtOpenSection")(out, SECTION_MAP_READ | SECTION_MAP_WRITE | SECTION_QUERY, &a);
}

static HANDLE find(const std::wstring& name, std::wstring* vm) {
  DWORD session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  std::wstring base = (session ? L"\\Sessions\\" + std::to_wstring(session) : L"") + L"\\BaseNamedObjects\\WSL";
  UNICODE_STRING s = {static_cast<USHORT>(base.size() * 2), static_cast<USHORT>(base.size() * 2), base.data()};
  OBJECT_ATTRIBUTES a = {};
  a.Length = sizeof a;
  a.ObjectName = &s;
  a.Attributes = OBJ_CASE_INSENSITIVE;
  HANDLE dir;
  NTSTATUS r = nt<OpenDir>("NtOpenDirectoryObject")(&dir, 3 /* query, traverse */, &a);
  if (r) {
    printf("windows: %ls: status %#lx\n", base.c_str(), static_cast<unsigned long>(r));
    return nullptr;
  }
  std::vector<char> buf(65536);
  ULONG at = 0, got = 0;
  while (nt<QueryDir>("NtQueryDirectoryObject")(dir, buf.data(), buf.size(), TRUE, FALSE, &at, &got) == 0) {
    auto* e = reinterpret_cast<DirEntry*>(buf.data());
    const std::wstring id(e->name.Buffer, e->name.Length / 2);
    HANDLE h;
    r = open_section(base + L"\\" + id + L"\\wslg\\" + name, &h);
    if (r == 0) return *vm = id, h;
    printf("windows: VM %ls: status %#lx\n", id.c_str(), static_cast<unsigned long>(r));
  }
  return nullptr;
}

// A byte there and back over a Hyper-V socket: what waking the other side costs.
static void wakes(const std::wstring& vm) {
  struct Addr { ADDRESS_FAMILY family; USHORT reserved; GUID vm, service; } a = {};  // SOCKADDR_HV
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
  unsigned v[11];
  if (swscanf(vm[0] == L'{' ? vm.c_str() + 1 : vm.c_str(), L"%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &v[0], &v[1],
              &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10]) != 11) {
    printf("windows: socket: VM id %ls\n", vm.c_str());
    return;
  }
  a.family = 34;  // AF_HYPERV
  a.vm = {v[0], static_cast<USHORT>(v[1]), static_cast<USHORT>(v[2]), {}};
  for (int i = 0; i < 8; i++) a.vm.Data4[i] = static_cast<BYTE>(v[3 + i]);
  a.service = {PROBE_PORT, 0xfacb, 0x11e6, {0xbd, 0x58, 0x64, 0x00, 0x6a, 0x79, 0x86, 0xd3}};  // a vsock port
  SOCKET s = socket(34, SOCK_STREAM, 1 /* HV_PROTOCOL_RAW */);
  if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    printf("windows: socket: error %d\n", WSAGetLastError());
    return;
  }
  const DWORD limit = 5000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&limit), sizeof limit);
  char c = 1;
  double t = now();
  for (int i = 0; i < PROBE_WAKES; i++)
    if (send(s, &c, 1, 0) != 1 || recv(s, &c, 1, 0) != 1) {
      printf("windows: socket: round %d: error %d\n", i, WSAGetLastError());
      return;
    }
  printf("windows: a byte over the socket and back: %.1f us\n", (now() - t) / PROBE_WAKES * 1e6);
  closesocket(s);
}

#define VK(name) auto name = reinterpret_cast<PFN_##name>(get(instance, #name))
#define TRY(call) \
  do { VkResult r_ = (call); if (r_) { printf("windows: vulkan: %s: %d\n", #call, r_); return false; } } while (0)

template <typename T>
static void bits(const char* name, const T& s) {
  auto* b = reinterpret_cast<const VkBool32*>(reinterpret_cast<const char*>(&s) + offsetof(VkPhysicalDeviceFeatures2, features));
  printf("windows: features %s ", name);
  for (size_t i = 0; i < (sizeof s - offsetof(VkPhysicalDeviceFeatures2, features)) / 4; i++) printf("%u", b[i] & 1);
  printf("\n");
}

static bool gpu(char* base) {
  HMODULE lib = LoadLibraryA("vulkan-1.dll");
  if (!lib) return printf("windows: no vulkan-1.dll\n"), false;
  auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
  VkInstance instance = nullptr;
  VK(vkCreateInstance);
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "probe", 1, "probe", 1, VK_API_VERSION_1_3};
  VkInstanceCreateInfo ici = {};
  ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ici.pApplicationInfo = &app;
  TRY(vkCreateInstance(&ici, nullptr, &instance));
  VK(vkEnumeratePhysicalDevices); VK(vkGetPhysicalDeviceProperties2); VK(vkGetPhysicalDeviceFeatures2);
  VK(vkEnumerateDeviceExtensionProperties); VK(vkGetPhysicalDeviceMemoryProperties); VK(vkCreateDevice);
  VK(vkGetPhysicalDeviceQueueFamilyProperties);
  uint32_t n = 8;
  VkPhysicalDevice all[8], pd = nullptr;
  VkResult r = vkEnumeratePhysicalDevices(instance, &n, all);
  if (r < 0 || n == 0) return printf("windows: vulkan: no device (%d)\n", r), false;
  VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT, nullptr, 0};
  VkPhysicalDeviceDriverProperties drv = {};
  drv.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
  drv.pNext = &host;
  VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv, {}};
  for (uint32_t i = 0; i < n; i++) {
    vkGetPhysicalDeviceProperties2(all[i], &props);
    const auto& p = props.properties;
    printf("windows: device %s, Vulkan %u.%u.%u, %s %s, host pointers aligned to %llu\n", p.deviceName,
           VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), drv.driverName,
           drv.driverInfo, static_cast<unsigned long long>(host.minImportedHostPointerAlignment));
    if (!pd || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) pd = all[i];
  }
  vkGetPhysicalDeviceProperties2(pd, &props);
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> exts(n);
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data());
  printf("windows: extensions");
  bool imports = false;
  for (auto& e : exts) {
    printf(" %s", !strncmp(e.extensionName, "VK_", 3) ? e.extensionName + 3 : e.extensionName);
    imports |= !strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
  }
  printf("\n");
  VkPhysicalDeviceVulkan13Features f13 = {};
  f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  VkPhysicalDeviceVulkan12Features f12 = {};
  f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  f12.pNext = &f13;
  VkPhysicalDeviceVulkan11Features f11 = {};
  f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
  f11.pNext = &f12;
  VkPhysicalDeviceFeatures2 f10 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11, {}};
  vkGetPhysicalDeviceFeatures2(pd, &f10);
  bits("1.0", f10); bits("1.1", f11); bits("1.2", f12); bits("1.3", f13);
  if (!imports) return printf("windows: no VK_EXT_external_memory_host\n"), false;

  const float one = 1;
  uint32_t nf = 16;
  VkQueueFamilyProperties families[16];
  vkGetPhysicalDeviceQueueFamilyProperties(pd, &nf, families);
  uint32_t family = 0;
  while (family < nf && !(families[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) family++;
  if (family == nf) return printf("windows: no graphics queue\n"), false;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &one};
  const char* want[] = {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
  VkDeviceCreateInfo dci = {};
  dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 1;
  dci.ppEnabledExtensionNames = want;
  VkDevice dev;
  TRY(vkCreateDevice(pd, &dci, nullptr, &dev));
  VK(vkGetMemoryHostPointerPropertiesEXT); VK(vkAllocateMemory); VK(vkCreateBuffer); VK(vkBindBufferMemory);
  VK(vkGetBufferMemoryRequirements); VK(vkCreateCommandPool); VK(vkAllocateCommandBuffers); VK(vkBeginCommandBuffer);
  VK(vkEndCommandBuffer); VK(vkCmdFillBuffer); VK(vkCmdCopyBuffer); VK(vkCmdPipelineBarrier); VK(vkGetDeviceQueue);
  VK(vkQueueSubmit); VK(vkQueueWaitIdle); VK(vkMapMemory);
  VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT, nullptr, 0};
  const auto kHost = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  TRY(vkGetMemoryHostPointerPropertiesEXT(dev, kHost, base, &hp));
  VkPhysicalDeviceMemoryProperties mem;
  vkGetPhysicalDeviceMemoryProperties(pd, &mem);
  // One buffer of all the shared memory, one of the GPU's own.
  VkBuffer buf[2];
  VkDeviceMemory backing[2];
  for (int i = 0; i < 2; i++) {
    VkExternalMemoryBufferCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, static_cast<VkFlags>(kHost)};
    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = i ? nullptr : &ext;
    bci.size = i ? PROBE_BULK_SIZE : PROBE_SIZE;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    TRY(vkCreateBuffer(dev, &bci, nullptr, &buf[i]));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, buf[i], &req);
    uint32_t types = req.memoryTypeBits & (i ? ~0u : hp.memoryTypeBits), type = 32;
    for (uint32_t k = 0; k < mem.memoryTypeCount; k++) {
      const auto flags = mem.memoryTypes[k].propertyFlags;
      if (!i) printf("windows: memory type %u flags %#x%s\n", k, flags, types & (1u << k) ? ", imports" : "");
      if (type == 32 && (types & (1u << k)) && (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) type = k;
    }
    if (type == 32) return printf("windows: no memory type for it\n"), false;
    VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr, kHost, base};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, i ? nullptr : &imp, i ? req.size : PROBE_SIZE, type};
    double t = now();
    TRY(vkAllocateMemory(dev, &mai, nullptr, &backing[i]));
    if (!i) printf("windows: 1 GiB of WSL's memory imported in %.1f ms\n", (now() - t) * 1e3);
    TRY(vkBindBufferMemory(dev, buf[i], backing[i], 0));
  }
  VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
  VkCommandPool pool;
  TRY(vkCreateCommandPool(dev, &pci, nullptr, &pool));
  VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
  VkCommandBuffer cb[2];
  TRY(vkAllocateCommandBuffers(dev, &cai, cb));
  VkQueue queue;
  vkGetDeviceQueue(dev, family, 0, &queue);
  void* own;
  TRY(vkMapMemory(dev, backing[1], 0, VK_WHOLE_SIZE, 0, &own));
  for (int i = 0; i < 2; i++) {
    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    TRY(vkBeginCommandBuffer(cb[i], &bi));
    if (i == 0) {
      VkBufferCopy c = {PROBE_BULK, 0, PROBE_BULK_SIZE};
      vkCmdCopyBuffer(cb[i], buf[0], buf[1], 1, &c);
    } else {
      vkCmdFillBuffer(cb[i], buf[0], PROBE_BULK, PROBE_BULK_SIZE, kFromGpu);
    }
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    TRY(vkEndCommandBuffer(cb[i]));
    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb[i];
    double t = now();
    TRY(vkQueueSubmit(queue, 1, &si, nullptr));
    TRY(vkQueueWaitIdle(queue));
    printf("windows: the GPU %s it at %.1f GB/s\n", i ? "wrote" : "read", PROBE_BULK_SIZE / (now() - t) / 1e9);
    if (i == 0) {
      auto* w = static_cast<uint32_t*>(own);
      size_t k = 0;
      while (k < PROBE_BULK_SIZE / 4 && w[k] == kFromWindows) k++;
      printf("windows: what the GPU read: %s\n", k == PROBE_BULK_SIZE / 4 ? "ok" : "WRONG");
    }
  }
  return true;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 2) return 2;
  std::wstring vm;
  HANDLE h = find(std::wstring(argv[1], argv[1] + strlen(argv[1])), &vm);
  if (!h) return 1;
  auto* base = static_cast<char*>(MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, PROBE_SIZE));
  if (!base) return printf("windows: MapViewOfFile: error %lu\n", GetLastError()), 1;
  auto* p = reinterpret_cast<Probe*>(base);
  auto* bulk = reinterpret_cast<uint32_t*>(base + PROBE_BULK);
  // (the Linux half's last write there was of bytes of kFromLinux)
  size_t k = 0;
  while (k < PROBE_BULK_SIZE / 4 && bulk[k] == kFromLinux) k++;
  printf("windows: what Linux wrote: %s\n", k == PROBE_BULK_SIZE / 4 ? "ok" : "WRONG");
  for (k = 0; k < PROBE_BULK_SIZE / 4; k++) bulk[k] = kFromWindows;
  MemoryBarrier();
  p->stage = 1;
  const double end = now() + 10;
  uint32_t last = 0;
  for (uint32_t n = 1; last < PROBE_ROUNDS; n++) {
    const uint32_t v = p->ping;
    if (v != last) p->pong = last = v;
    else YieldProcessor();
    if (n % 4096 == 0 && now() > end) break;
  }
  wakes(vm);
  const bool ok = gpu(base);
  MemoryBarrier();
  if (ok) p->stage = 2;
  return !ok;
}
