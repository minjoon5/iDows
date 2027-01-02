// SPDX-License-Identifier: GPL-3.0-or-later

#include "loader.h"
#include "identity.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "codesign_parse.h"
#include "cpu.h"
#include "cpu_topo.h"
#include "darwin.h"
#include "gpu.h"
#include "log.h"
#include "memobj.h"
#include "macho.h"
#include "path.h"
#include "readahead.h"
#include "shm.h"
#include "routines.h"
#include "signals.h"
#include "trap.h"
#include "vm.h"

namespace idows::loader {

SharedCache g_cache;
uint32_t g_platform = 2;  // PLATFORM_IOS by default; updated from LC_BUILD_VERSION

namespace {

struct CacheMapping { uint64_t addr, size, file_off; uint32_t max_prot, init_prot; };

// Pre-parsed shared cache layout captured during the first full map_shared_cache() and
// inherited across fork(). Read-only/RX subcache segments + the read-only dynamic region
// stay mapped across exec_image(); only the writable segments (3 .dylddata files on iOS
// 27) are remapped fresh per process.
constexpr int kMaxWrFiles = 64;
constexpr int kMaxWrMaps = 256;
constexpr int kMaxRoRanges = 256;

struct WrMap {
  uint64_t addr, size, file_off;
  uint32_t init_prot;
  int file_idx;
};

char g_cache_dir[256];

// The cache's executable mappings. Inherited across fork and kept across exec with the cache.
constexpr int kMaxExecMaps = 192;
vm::Range g_exec_maps[kMaxExecMaps];
struct ExecSource {
  uint8_t uuid[16];
  uint64_t file_off;
  std::string host_path;
};
ExecSource g_exec_sources[kMaxExecMaps];
int g_nexec_maps;
// The cache's main file as the guest names it: in g_cache_dir, wherever that is.
const char* cache_guest_path() {
  static char p[320];
  snprintf(p, sizeof p, "%s/dyld_shared_cache_arm64e", g_cache_dir);
  return p;
}
char g_wr_files[kMaxWrFiles][path::kMax];
int g_nwr_files = 0;
WrMap g_wr_maps[kMaxWrMaps];
int g_nwr_maps = 0;
vm::Range g_ro_ranges[kMaxRoRanges];
int g_nro_ranges = 0;
bool g_cache_ready = false;
// An exec can cross a --gpu-only or --gpu-not boundary. The inherited
// read-only mappings then have the wrong CAMetalContextCreate implementation.
bool g_cache_metal = false;
bool needs_metal() {
  if (!gpu::present()) return false;
  // In an apps-only iOS boot, backboardd keeps the software renderer while
  // applications and wallpaper extensions still need CAMetalContextCreate.
  if (gpu::restricted() || (identity::ios() && gpu::kept_from("backboardd")))
    return !gpu::kept_from_here();
  return true;
}
// A process excluded with --gpu-not has no accelerator even when the
// window server uses Metal. Its private app patches must not cross exec.
bool g_cache_cpu_apps = false;
bool needs_cpu_apps() {
  return identity::phone() && (!gpu::present() || gpu::kept_from_here());
}
bool g_cache_overflow = false;
std::vector<readahead::CacheImage> g_cache_index;

struct CachePrefetchState {
  static constexpr uint32_t kIdle = 0, kRunning = 1;
  std::atomic<uint32_t> state{kIdle};
  std::atomic<bool> cancel{false};
  uint64_t mhs[readahead::kMaxPrefetchImages]{};
  size_t count = 0;
} g_prefetch;

bool range_in_ro_cache(uint64_t addr, uint64_t len) {
  if (len == 0 || addr > UINT64_MAX - len) return false;
  const uint64_t end = addr + len;
  for (int i = 0; i < g_nro_ranges; ++i) {
    if (addr >= g_ro_ranges[i].lo && end <= g_ro_ranges[i].hi) return true;
  }
  return false;
}

bool range_in_wr_cache(uint64_t addr, uint64_t len) {
  if (len == 0 || addr > UINT64_MAX - len) return false;
  const uint64_t end = addr + len;
  for (int i = 0; i < g_nwr_maps; ++i) {
    const uint64_t lo = g_wr_maps[i].addr;
    const uint64_t hi = lo + vm::round_up(g_wr_maps[i].size);
    if (addr >= lo && end <= hi) return true;
  }
  return false;
}

void build_cache_index() {
  g_cache_index.clear();
  const uint64_t base = g_cache.base;
  if (!base || !g_cache_ready || !range_in_ro_cache(base + 0x1c0, 8)) return;
  uint32_t images[2] = {};
  memcpy(images, reinterpret_cast<const void*>(base + 0x1c0), sizeof images);
  if (images[1] == 0 || images[1] > 20000) return;
  struct ImgInfo {
    uint64_t address, mod_time, inode;
    uint32_t path_offset, pad;
  };
  if (!range_in_ro_cache(base + images[0], static_cast<uint64_t>(images[1]) * sizeof(ImgInfo))) return;
  g_cache_index.reserve(images[1]);
  for (uint32_t idx = 0; idx < images[1]; ++idx) {
    ImgInfo info{};
    memcpy(&info, reinterpret_cast<const void*>(base + images[0] + idx * sizeof(ImgInfo)), sizeof info);
    if (!info.address || !info.path_offset || !range_in_ro_cache(base + info.path_offset, 2)) continue;
    const char* name = reinterpret_cast<const char*>(base + info.path_offset);
    // Bound string scan inside its containing RO range.
    uint64_t max_len = 0;
    const uint64_t p_addr = base + info.path_offset;
    for (int r = 0; r < g_nro_ranges; ++r) {
      if (p_addr >= g_ro_ranges[r].lo && p_addr < g_ro_ranges[r].hi) {
        max_len = std::min<uint64_t>(g_ro_ranges[r].hi - p_addr, 512);
        break;
      }
    }
    const size_t len = strnlen(name, static_cast<size_t>(max_len));
    if (len == 0 || len >= max_len) continue;
    g_cache_index.push_back({readahead::hash_path(std::string_view(name, len)), info.address,
                             info.path_offset});
  }
  std::sort(g_cache_index.begin(), g_cache_index.end(),
            [](const readahead::CacheImage& a, const readahead::CacheImage& b) {
              return a.hash < b.hash;
            });
}

void add_prefetch_mh(uint64_t mh, uint64_t* list, size_t& count) {
  if (!mh || count >= readahead::kMaxPrefetchImages) return;
  if (!range_in_ro_cache(mh, macho::kHeaderSize)) return;
  for (size_t i = 0; i < count; ++i)
    if (list[i] == mh) return;
  list[count++] = mh;
}

void* prefetch_worker_main(void*) {
  pthread_setname_np(pthread_self(), "launch-prefetch");
  (void)setpriority(PRIO_PROCESS, 0, 2);
  const cpu_topo::Info& topo = cpu_topo::info();
  if (topo.heterogeneous && CPU_COUNT(&topo.e_mask) >= 1) {
    (void)sched_setaffinity(0, sizeof topo.e_mask, &topo.e_mask);
  }
  const long ps = sysconf(_SC_PAGESIZE);
  const size_t host_page = ps > 0 ? static_cast<size_t>(ps) : 4096u;
  constexpr size_t kWindowPages = 1024;  // 4 MiB per stack-buffered mincore() window
  unsigned char vec[kWindowPages];

  auto warm_header = [&](uint64_t mh) {
    const uint64_t page_addr = mh & ~(static_cast<uint64_t>(host_page) - 1);
    if (!range_in_ro_cache(page_addr, host_page)) return;
    unsigned char res = 0;
    if (mincore(reinterpret_cast<void*>(page_addr), host_page, &res) == 0 && (res & 1u) == 0) {
      const uint64_t span = range_in_ro_cache(page_addr, 16384) ? 16384 : host_page;
      (void)madvise(reinterpret_cast<void*>(page_addr), span, MADV_WILLNEED);
    }
  };

  const size_t n_direct = g_prefetch.count;

  // Pass 1: kick async header reads for all cold direct framework images in parallel.
  for (size_t i = 0; i < n_direct && !g_prefetch.cancel.load(std::memory_order_acquire); ++i) {
    warm_header(g_prefetch.mhs[i]);
  }

  uint64_t budget = readahead::kMaxCachePrefetchBytes;
  auto prefetch_seg = [&](uint64_t vmaddr, uint64_t vmsize, uint64_t seg_cap) {
    if (budget == 0 || seg_cap == 0 || vmsize == 0) return;
    const uint64_t start = vmaddr & ~(static_cast<uint64_t>(host_page) - 1);
    const uint64_t end_raw = vmaddr + vmsize;
    if (end_raw <= start) return;
    const uint64_t total_len = ((end_raw - start) + host_page - 1) & ~(static_cast<uint64_t>(host_page) - 1);
    const uint64_t window_bytes = static_cast<uint64_t>(kWindowPages) * host_page;
    uint64_t seg_cold = 0;
    for (uint64_t off = 0; off < total_len && budget > 0 && seg_cold < seg_cap; off += window_bytes) {
      if (g_prefetch.cancel.load(std::memory_order_acquire)) return;
      const uint64_t len = std::min(window_bytes, total_len - off);
      const size_t np = static_cast<size_t>(len / host_page);
      if (mincore(reinterpret_cast<void*>(start + off), static_cast<size_t>(len), vec) != 0) continue;
      const uint64_t cap = std::min(budget, seg_cap - seg_cold);
      const uint64_t cold = readahead::for_each_cold_run(
          vec, np, host_page, cap, readahead::kMergeGapBytes, [&](const readahead::ColdRun& run) {
            if (g_prefetch.cancel.load(std::memory_order_acquire)) return;
            readahead::advise_willneed_chunked(
                start + off + run.off, run.len, run.len,
                [](uint64_t p, uint64_t n) { (void)madvise(reinterpret_cast<void*>(p), n, MADV_WILLNEED); });
          });
      seg_cold += cold;
      budget = cold >= budget ? 0 : budget - cold;
    }
  };

  // Pass 2: prefetch cold __DATA_CONST / __AUTH_CONST / __DATA across all direct images
  // first (touched earliest by dyld/libobjc/Swift init), then cold __TEXT across all direct
  // images with the remaining budget so no single large framework starves the rest.
  for (int phase = 0; phase < 2 && budget > 0; ++phase) {
    const bool want_data = (phase == 0);
    for (size_t i = 0; i < n_direct && budget > 0 && !g_prefetch.cancel.load(std::memory_order_acquire); ++i) {
      const uint64_t mh_addr = g_prefetch.mhs[i];
      if (!range_in_ro_cache(mh_addr, macho::kHeaderSize)) continue;
      const auto* mh_ptr = reinterpret_cast<const uint8_t*>(mh_addr);
      const macho::Header h = macho::parse_header(mh_ptr);
      if (h.magic != macho::kMagic64 || h.sizeofcmds > 65536 ||
          !range_in_ro_cache(mh_addr, macho::kHeaderSize + h.sizeofcmds))
        continue;
      uint64_t img_left = want_data ? readahead::kMaxImageDataCold : readahead::kMaxImageTextCold;
      readahead::parse_macho_cache_segments(
          mh_ptr, macho::kHeaderSize + h.sizeofcmds, [&](const readahead::CacheSegment& seg) {
            if (budget == 0 || img_left == 0 || g_prefetch.cancel.load(std::memory_order_acquire)) return;
            if (want_data) {
              if (!seg.is_data) return;
              if (!range_in_wr_cache(seg.vmaddr, seg.vmsize) && !range_in_ro_cache(seg.vmaddr, seg.vmsize))
                return;
            } else {
              if (!seg.is_text || !range_in_ro_cache(seg.vmaddr, seg.vmsize)) return;
            }
            const uint64_t b0 = budget;
            prefetch_seg(seg.vmaddr, seg.vmsize, img_left);
            const uint64_t used = b0 - budget;
            img_left = used >= img_left ? 0 : img_left - used;
          });
    }
  }

  g_prefetch.state.store(CachePrefetchState::kIdle, std::memory_order_release);
  shm::futex_wake_all(&g_prefetch.state);
  return nullptr;
}

template <typename T>
T rd(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof v);
  return v;
}

uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }

bool is_cache_file(const char* name) {
  static const char kPrefix[] = "dyld_shared_cache_arm64e";
  if (strncmp(name, kPrefix, sizeof kPrefix - 1) != 0) return false;
  const char* dot = strrchr(name, '.');
  if (!dot) return true;
  return strcmp(dot, ".atlas") != 0 && strcmp(dot, ".symbols") != 0 &&
         strcmp(dot, ".map") != 0 && strcmp(dot, ".json") != 0;
}

int to_host_prot(uint32_t p) {
  int r = 0;
  if (p & 1) r |= PROT_READ;
  if (p & 2) r |= PROT_WRITE;
  if (p & 4) r |= PROT_EXEC;
  return r;
}

static bool pread_all(int fd, void* buf, size_t len, uint64_t off) {
  auto* dst = static_cast<uint8_t*>(buf);
  size_t done = 0;
  while (done < len) {
    ssize_t n = pread(fd, dst + done, len - done, static_cast<off_t>(off + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    done += static_cast<size_t>(n);
  }
  return true;
}

void map_cache_file(const char* host_path, bool first) {
  int fd = open(host_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) fatal("open %s: %s", host_path, strerror(errno));
  struct stat cache_st;
  if (fstat(fd, &cache_st) != 0 || cache_st.st_size < 0) {
    int e = errno;
    close(fd);
    fatal("fstat %s: %s", host_path, strerror(e));
  }
  const uint64_t cache_size = static_cast<uint64_t>(cache_st.st_size);
  uint8_t hdr[0x200];
  if (cache_size < sizeof hdr || !pread_all(fd, hdr, sizeof hdr, 0) ||
      memcmp(hdr, "dyld_v1", 7) != 0) {
    close(fd);
    return;
  }
  int wr_file_idx = -1;
  uint32_t moff = rd<uint32_t>(hdr + 0x10), mcount = rd<uint32_t>(hdr + 0x14);
  if (uint64_t{moff} > cache_size || uint64_t{mcount} > (cache_size - moff) / 32) {
    close(fd);
    fatal("corrupt mapping table in %s", host_path);
  }
  for (uint32_t i = 0; i < mcount; ++i) {
    uint8_t m[32];
    const uint64_t entry_off = uint64_t{moff} + uint64_t{i} * 32;
    if (!pread_all(fd, m, sizeof m, entry_off)) fatal("short read %s", host_path);
    CacheMapping cm{rd<uint64_t>(m), rd<uint64_t>(m + 8), rd<uint64_t>(m + 16),
                    rd<uint32_t>(m + 24), rd<uint32_t>(m + 28)};
    if (!vm::range_in_guest(cm.addr, cm.size)) fatal("cache mapping %#llx outside the guest", (unsigned long long)cm.addr);
    // __TPRO_CONST and __DATA_CONST start read-only; dyld makes them writable with
    // mprotect when it must. TPRO hardware is not there: dyld is told so (no
    // dyld_hw_tpro in apple[]).
    void* r = mmap(reinterpret_cast<void*>(cm.addr), cm.size, to_host_prot(cm.init_prot),
                   MAP_PRIVATE | MAP_FIXED, fd, static_cast<off_t>(cm.file_off));
    if (r == MAP_FAILED) fatal("map %s @%#llx: %s", host_path, (unsigned long long)cm.addr, strerror(errno));
    vm::mark(cm.addr, cm.size, true);
    memobj::bump_maps_gen();
    if ((cm.init_prot & 4) && g_nexec_maps < kMaxExecMaps) {
      auto& src = g_exec_sources[g_nexec_maps];
      memcpy(src.uuid, hdr + 0x58, 16);
      src.file_off = cm.file_off;
      src.host_path = host_path;
      g_exec_maps[g_nexec_maps++] = {cm.addr, cm.addr + cm.size};
    }
    if (first && (!g_cache.base || cm.addr < g_cache.base)) g_cache.base = cm.addr;
    if ((cm.addr & (vm::kPage - 1)) || (cm.size & (vm::kPage - 1))) {
      g_cache_overflow = true;
    } else if ((cm.max_prot & 2) || (cm.init_prot & 2)) {
      if (wr_file_idx < 0) {
        if (g_nwr_files < kMaxWrFiles) {
          wr_file_idx = g_nwr_files++;
          snprintf(g_wr_files[wr_file_idx], sizeof g_wr_files[0], "%s", host_path);
        } else {
          g_cache_overflow = true;
        }
      }
      if (wr_file_idx >= 0 && g_nwr_maps < kMaxWrMaps) {
        g_wr_maps[g_nwr_maps++] = {cm.addr, cm.size, cm.file_off, cm.init_prot, wr_file_idx};
      } else {
        g_cache_overflow = true;
      }
    } else {
      if (g_nro_ranges < kMaxRoRanges) {
        g_ro_ranges[g_nro_ranges++] = {cm.addr, cm.addr + vm::round_up(cm.size)};
      } else {
        g_cache_overflow = true;
      }
    }
    ILOG(kLoad, "cache %s: %#llx+%#llx prot %u", strrchr(host_path, '/') + 1,
         (unsigned long long)cm.addr, (unsigned long long)cm.size, cm.init_prot);
  }
  if (first) {
    memcpy(g_cache.uuid, hdr + 0x58, 16);
    // dyldInCacheMH / dyldInCacheEntry (dyld_cache_header offsets 0x78/0x80, dyld-1378)
    g_cache.dyld_mh = rd<uint64_t>(hdr + 0x78);
    g_cache.dyld_entry = rd<uint64_t>(hdr + 0x80);
    g_cache.size = rd<uint64_t>(hdr + 0xE8);  // sharedRegionSize
    g_cache.dynamic_offset = rd<uint64_t>(hdr + 0x1F0);
    g_cache.dynamic_size = rd<uint64_t>(hdr + 0x1F8);
    struct stat st;
    fstat(fd, &st);
    // As the guest's stat reports it: dyld compares the two.
    g_cache.dev = static_cast<uint32_t>(trap::volume_dev(host_path));
    g_cache.ino = st.st_ino;
  }
  close(fd);
}

// The cache's dynamic region: on iOS launchd's dyld builds it and the kernel copies it
// next to the cache. Layout (dyld-1378 DynamicRegion, v3): magic[16], FileIdTuple
// {fsid_t, fsobj_id_t}, u32 osCryptexPathOffset, u32 cachePathOffset, u64 pad,
// u128 systemWideFunctionVariantFlags, u128 processorFunctionVariantFlags; strings after.
void make_dynamic_region(const char* guest_dir) {
  if (!g_cache.dynamic_offset || !g_cache.dynamic_size) return;
  uint64_t addr = g_cache.base + g_cache.dynamic_offset;
  uint64_t len = vm::round_up(g_cache.dynamic_size);
  if (mmap(reinterpret_cast<void*>(addr), len, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
    fatal("dynamic region: %s", strerror(errno));
  vm::mark(addr, len, true);
  auto* p = reinterpret_cast<uint8_t*>(addr);
  memcpy(p, "dyld_data    v3", 16);
  uint32_t fsid[2] = {static_cast<uint32_t>(g_cache.dev), 0};
  uint32_t objid[2] = {static_cast<uint32_t>(g_cache.ino), static_cast<uint32_t>(g_cache.ino >> 32)};
  memcpy(p + 16, fsid, 8);
  memcpy(p + 24, objid, 8);
  // The OS cryptex's path is empty where the cache is on the System volume (watchOS).
  static const char kCryptex[] = "/System/Cryptexes/OS";
  bool cryptex = strncmp(guest_dir, kCryptex, sizeof kCryptex - 1) == 0;
  uint32_t cryptex_off = 80;
  memcpy(p + 32, &cryptex_off, 4);
  strcpy(reinterpret_cast<char*>(p + cryptex_off), cryptex ? kCryptex : "");
  uint32_t cache_off = 256;
  memcpy(p + 36, &cache_off, 4);
  strcpy(reinterpret_cast<char*>(p + cache_off), cache_guest_path());
  mprotect(p, len, PROT_READ);
  register_file(g_cache.dev, g_cache.ino, cache_guest_path());
}

// Where there is a GPU, the window server composites with Metal as it does on a phone:
// the two functions of QuartzCore that fwprep turned to the CPU renderer in the cache's
// file (codePatches in tools/fwprep/cache.go) get their first instructions back, in this
// process's copy of the pages. A word that is neither the patch's nor the original's is
// another cache: left alone.
constexpr struct { uint64_t addr; uint32_t patched, original; } kCompositorWords[] = {
    {0x184301BB4, 0x140DBE09, 0xD503237F},  // AccelServer::renderer: b sw_renderer / pacibsp
    {0x1846BA540, 0xD2800000, 0xD503237F},  // CAMetalContextCreate: mov x0, #0 / pacibsp
    {0x1846BA544, 0xD65F03C0, 0xA9BE4FF4},  //   ret / stp x20, x19, [sp, #-0x20]!
};

void restore_metal_compositor() {
  for (const auto& w : kCompositorWords) {
    auto* p = reinterpret_cast<uint32_t*>(w.addr);
    if (!vm::range_in_guest(w.addr, 4) || (*p != w.patched && *p != w.original)) {
      logf("ikernel: the cache's QuartzCore is not the one known: the window server stays on the CPU");
      return;
    }
  }
  for (const auto& w : kCompositorWords)
    if (*reinterpret_cast<uint32_t*>(w.addr) != w.original && !vm::write_code(w.addr, &w.original, 4))
      fatal("cache code at %#llx: %s", (unsigned long long)w.addr, strerror(errno));
}

// The same for a cache whose patches fwprep keeps a list of its own for (a watch's: the
// window server's two, and the face gallery left empty): fwprep wrote what its patches
// replaced into a file beside the cache when it prepared this firmware (restoreFile in
// tools/fwprep/cache.go: "uuid HEX", then "ADDRESS WORD" a line), and those words go back, in
// this process's copy of the pages. Nothing of the firmware is in ikernel for it. The file
// must be this cache's, by the UUID in the cache's header; a root without one (prepared
// before fwprep kept it) stays as it is, drawn on the CPU. Where the window server is kept
// from the GPU (--gpu-not backboardd: a GPU that draws for the apps alone), the words are
// those of fwprep's second file, which has all but the window server's (appsRestoreFile).
// With software compositing, idows-cpu supplies this cache's fallbacks;
// for a phone process without Metal, idows-cpu-apps supplies app fallbacks. idows-always is
// for what a system needs with a GPU too (HEVC has no encoder: a wallpaper is saved as PNG).
// Their terminators keep a short read from installing a partial overlay.
struct CacheWord { uint64_t addr; uint32_t word; };
constexpr int kMaxCacheWords = 64;

// How many of the file's words, 0 where there is none to use.
int read_cache_words(const char* host_dir, const char* file, CacheWord (&words)[kMaxCacheWords]) {
  char p[path::kMax];
  snprintf(p, sizeof p, "%s/%s", host_dir, file);
  int fd = open(p, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (errno != ENOENT) logf("ikernel: cannot open %s", p);
    return 0;
  }
  char text[4096];
  ssize_t n = read(fd, text, sizeof text - 1);
  close(fd);
  if (n < 38 || n == sizeof(text) - 1 || memchr(text, 0, n)) return 0;
  if (strcmp(file, "idows-cpu") == 0 || strcmp(file, "idows-cpu-apps") == 0 ||
      strcmp(file, "idows-always") == 0) {
    if (memcmp(text + n - 4, "end\n", 4) != 0) return 0;
    n -= 4;
  }
  text[n] = 0;
  static const char kHex[] = "0123456789abcdef";
  char uuid[40] = "uuid ";
  for (int i = 0; i < 16; i++) {
    uuid[5 + 2 * i] = kHex[g_cache.uuid[i] >> 4];
    uuid[6 + 2 * i] = kHex[g_cache.uuid[i] & 15];
  }
  uuid[37] = '\n';
  uuid[38] = 0;
  if (strncmp(text, uuid, 38) != 0) {
    logf("ikernel: %s is another cache's: ignored", p);
    return 0;
  }
  int count = 0;
  for (char* line = text + 38; *line;) {
    if (count == kMaxCacheWords) return 0;
    char* end;
    uint64_t addr = strtoull(line, &end, 16);
    if (end == line || *end != ' ') return 0;
    char* word = end + 1;
    uint64_t w = strtoull(word, &end, 16);
    if (end == word || (*end != '\n' && *end != 0) || w > 0xFFFFFFFFull) return 0;
    if (!vm::range_in_guest(addr, 4) || (addr & 3)) {
      logf("ikernel: %s names %#llx, which is not the cache's code: nothing restored", p,
           (unsigned long long)addr);
      return 0;
    }
    words[count++] = {addr, static_cast<uint32_t>(w)};
    line = *end ? end + 1 : end;
  }
  return count;
}

void apply_cache_words(const char* host_dir, const char* file) {
  CacheWord words[kMaxCacheWords];
  const int count = read_cache_words(host_dir, file, words);
  if (!count) return;
  for (int i = 0; i < count; i++)
    if (*reinterpret_cast<uint32_t*>(words[i].addr) != words[i].word &&
        !vm::write_code(words[i].addr, &words[i].word, 4))
      fatal("cache code at %#llx: %s", (unsigned long long)words[i].addr, strerror(errno));
  logf("ikernel: %d cache words applied (%s/%s)", count, host_dir, file);
}

// Another number for another cache, or for this one changed in place (fwprep cache -patch-only): its
// files as they are, and those of the words above.
uint64_t cache_identity(const char* host_dir) {
  uint64_t all = 0;
  for (unsigned char c : g_cache.uuid) all = (all ^ c) * 0x100000001B3;
  DIR* d = opendir(host_dir);
  if (!d) return all;
  while (dirent* e = readdir(d)) {
    struct stat st;
    if ((!is_cache_file(e->d_name) && strncmp(e->d_name, "idows-", 6) != 0) || fstatat(dirfd(d), e->d_name, &st, 0) != 0)
      continue;
    uint64_t one = 0xCBF29CE484222325;
    for (const char* c = e->d_name; *c; ++c) one = (one ^ static_cast<unsigned char>(*c)) * 0x100000001B3;
    for (uint64_t v : {uint64_t(st.st_size), uint64_t(st.st_ino), uint64_t(st.st_mtim.tv_sec), uint64_t(st.st_mtim.tv_nsec)}) {
      one = (one ^ v) * 0x9E3779B97F4A7C15;
      one ^= one >> 29;
    }
    all += one;  // (in whatever order the directory has them)
  }
  closedir(d);
  return all;
}

// Tells the processor which code of the cache is everybody's: all of it, but for the pages that a
// process may have changed above, whether this one did or not.
void share_cache_code(const char* host_dir) {
  static std::vector<uint64_t> varying;  // (kept over a fork and an exec: there is one cache)
  if (varying.empty()) {
    for (const auto& w : kCompositorWords) varying.push_back(w.addr);
    for (const char* file : {"idows-restore", "idows-restore-apps", "idows-cpu", "idows-always", "idows-cpu-apps"}) {
      CacheWord words[kMaxCacheWords];
      const int count = read_cache_words(host_dir, file, words);
      for (int i = 0; i < count; i++) varying.push_back(words[i].addr);
    }
    routines::find(g_cache.base);
    cpu::keep_translations(cache_identity(host_dir));
  }
  cpu::share(g_exec_maps, g_nexec_maps, varying.data(), static_cast<int>(varying.size()));
}

}  // namespace

namespace {
struct KnownFile { uint64_t dev, ino; char path[path::kMax]; };

// Main stack reservation shared between map_macho (to exclude it from PIE ASLR slides)
// and build_stack.
constexpr uint64_t kMainStackSize = 8 << 20;
constexpr uint64_t kMainStackTop = 0x170000000ull;
constexpr uint64_t kMainStackGuard = kMainStackTop - kMainStackSize - vm::kPage;
KnownFile g_known[16];
int g_nknown;
}  // namespace

void register_file(uint64_t dev, uint64_t ino, const char* guest_path) {
  if (g_nknown < 16) {
    // Exec restarts at slot zero. Keep identical inherited records shared
    // and write only the new C string when a path changes.
    KnownFile& file = g_known[g_nknown];
    if (file.dev != dev || file.ino != ino || strcmp(file.path, guest_path) != 0) {
      file.dev = dev;
      file.ino = ino;
      snprintf(file.path, sizeof file.path, "%s", guest_path);
    }
    ++g_nknown;
  }
}

const char* known_path(uint64_t dev, uint64_t ino) {
  for (int i = 0; i < g_nknown; ++i)
    if (static_cast<uint32_t>(g_known[i].dev) == static_cast<uint32_t>(dev) && g_known[i].ino == ino)
      return g_known[i].path;
  return nullptr;
}

const char* cache_region_path(const char* name, uint64_t lo, uint64_t hi, uint64_t& off) {
  if (strcmp(name, "/memfd:ikernel-tsd (deleted)") && strcmp(name, "/memfd:ikernel-tsd")) return name;
  // Subcaches have the same layout in every guest process. A later
  // mprotect may have split a run, so use the queried VMA's start.
  for (int i = 0; i < g_nexec_maps; ++i) {
    const auto r = g_exec_maps[i];
    if (lo < r.lo || hi > r.hi || off > lo - r.lo) continue;
    off = g_exec_sources[i].file_off + (lo - r.lo);
    return g_exec_sources[i].host_path.c_str();
  }
  return name;
}

const char* shared_cache_dir() {
  // iOS keeps the cache in the OS cryptex; watchOS keeps it on System; macOS uses System/Library/dyld.
  static const char* const kDirs[] = {
      "/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld",
      "/System/Cryptexes/OS/System/Library/dyld",
      "/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld",
      "/System/Library/Caches/com.apple.dyld",
  };
  static const char* found = nullptr;
  if (found) return found;
  for (const char* d : kDirs) {
    char guest[path::kMax], host[path::kMax];
    int glen = snprintf(guest, sizeof guest, "%s/dyld_shared_cache_arm64e", d);
    if (glen < 0 || static_cast<size_t>(glen) >= sizeof guest) continue;
    if (path::resolve(guest, true, host) == 0 && access(host, R_OK) == 0) return found = d;
  }
  return found = kDirs[0];
}

void map_shared_cache(const char* guest_dir) {
  g_nknown = 0;
  g_cache = SharedCache{};
  g_nwr_files = 0;
  g_nwr_maps = 0;
  g_nro_ranges = 0;
  g_cache_ready = false;
  g_cache_overflow = false;
  g_cache_index.clear();
  g_nexec_maps = 0;
  snprintf(g_cache_dir, sizeof g_cache_dir, "%s", guest_dir);
  char host[path::kMax];
  if (path::resolve(guest_dir, true, host) != 0) fatal("cache dir %s", guest_dir);
  DIR* d = opendir(host);
  if (!d) fatal("cache dir %s: %s", host, strerror(errno));
  char main_path[path::kMax];
  int mlen = snprintf(main_path, sizeof main_path, "%s/dyld_shared_cache_arm64e", host);
  if (mlen < 0 || static_cast<size_t>(mlen) >= sizeof main_path) fatal("cache dir %s too long", host);
  map_cache_file(main_path, true);
  if (!g_cache.base) fatal("no shared cache at %s", main_path);
  while (dirent* e = readdir(d)) {
    if (!is_cache_file(e->d_name) || strcmp(e->d_name, "dyld_shared_cache_arm64e") == 0) continue;
    char p[path::kMax];
    int plen = snprintf(p, sizeof p, "%s/%s", host, e->d_name);
    if (plen < 0 || static_cast<size_t>(plen) >= sizeof p) fatal("cache path %s/%s too long", host, e->d_name);
    map_cache_file(p, false);
  }
  g_cache_metal = needs_metal();
  if (g_cache_metal) {
    // An iPad's QuartzCore is the phone's, at the phone's addresses (restore_metal_compositor
    // looks before it writes). macOS has no CPU-only QuartzCore patches to undo.
    if (identity::ios()) restore_metal_compositor();
    else if (!identity::mac())
      apply_cache_words(host, gpu::kept_from("backboardd") ? "idows-restore-apps" : "idows-restore");
  }
  // Even GPU-backed extensions send their snapshots to the CPU window server.
  if (identity::ios() && (!gpu::present() || gpu::kept_from("backboardd"))) {
    apply_cache_words(host, "idows-cpu");
  }
  if (identity::ios()) apply_cache_words(host, "idows-always");
  g_cache_cpu_apps = needs_cpu_apps();
  if (g_cache_cpu_apps) apply_cache_words(host, "idows-cpu-apps");
  make_dynamic_region(guest_dir);
  if (g_cache.dynamic_offset && g_cache.dynamic_size) {
    uint64_t daddr = g_cache.base + g_cache.dynamic_offset;
    uint64_t dlen = vm::round_up(g_cache.dynamic_size);
    if ((daddr & (vm::kPage - 1)) == 0 && g_nro_ranges < kMaxRoRanges) {
      g_ro_ranges[g_nro_ranges++] = {daddr, daddr + dlen};
    } else {
      g_cache_overflow = true;
    }
  }
  closedir(d);
  if (!g_cache_overflow && g_nro_ranges > 0) {
    std::sort(g_ro_ranges, g_ro_ranges + g_nro_ranges,
              [](const vm::Range& a, const vm::Range& b) { return a.lo < b.lo; });
    int merged = 0;
    for (int i = 0; i < g_nro_ranges; ++i) {
      if (merged > 0 && g_ro_ranges[i].lo <= g_ro_ranges[merged - 1].hi) {
        if (g_ro_ranges[i].hi > g_ro_ranges[merged - 1].hi)
          g_ro_ranges[merged - 1].hi = g_ro_ranges[i].hi;
      } else {
        g_ro_ranges[merged++] = g_ro_ranges[i];
      }
    }
    g_nro_ranges = merged;
    bool overlap = false;
    for (int m = 0; m < g_nwr_maps && !overlap; ++m) {
      uint64_t mlo = g_wr_maps[m].addr, mhi = mlo + vm::round_up(g_wr_maps[m].size);
      for (int r = 0; r < g_nro_ranges; ++r) {
        if (mlo < g_ro_ranges[r].hi && g_ro_ranges[r].lo < mhi) { overlap = true; break; }
      }
    }
    if (!overlap) {
      vm::set_ro_cache_ranges(g_ro_ranges, g_nro_ranges);
      g_cache_ready = true;
      build_cache_index();
    }
  }
  share_cache_code(host);
  ILOG(kLoad, "shared cache base %#llx size %#llx dyld %#llx entry %#llx (ro %d ranges, wr %d maps/%d files)",
       (unsigned long long)g_cache.base, (unsigned long long)g_cache.size,
       (unsigned long long)g_cache.dyld_mh, (unsigned long long)g_cache.dyld_entry,
       g_nro_ranges, g_nwr_maps, g_nwr_files);
}

void reset_and_map_shared_cache(const char* guest_dir) {
  if (g_cache_ready && g_cache_metal == needs_metal() && g_cache_cpu_apps == needs_cpu_apps() &&
      !vm::ro_cache_dirty() && strcmp(guest_dir, g_cache_dir) == 0) {
    vm::reset_keeping(g_ro_ranges, g_nro_ranges);
    g_nknown = 0;
    register_file(g_cache.dev, g_cache.ino, cache_guest_path());
    for (int f = 0; f < g_nwr_files; ++f) {
      int fd = open(g_wr_files[f], O_RDONLY | O_CLOEXEC);
      if (fd < 0) fatal("open %s: %s", g_wr_files[f], strerror(errno));
      for (int m = 0; m < g_nwr_maps; ++m) {
        if (g_wr_maps[m].file_idx != f) continue;
        const WrMap& wm = g_wr_maps[m];
        void* r = mmap(reinterpret_cast<void*>(wm.addr), wm.size, to_host_prot(wm.init_prot),
                       MAP_PRIVATE | MAP_FIXED, fd, static_cast<off_t>(wm.file_off));
        if (r == MAP_FAILED)
          fatal("remap %s @%#llx: %s", g_wr_files[f], (unsigned long long)wm.addr, strerror(errno));
        vm::mark(wm.addr, wm.size, true);
      }
      close(fd);
    }
    share_cache_code("");  // (what varies was found by whoever mapped it)
    ILOG(kLoad, "shared cache reused (%d ro ranges kept, %d wr maps from %d files)",
         g_nro_ranges, g_nwr_maps, g_nwr_files);
    return;
  }
  vm::reset();
  vm::clear_ro_cache_dirty();
  map_shared_cache(guest_dir);
}

// Look only in mapped dyld data segments. An absent or inconsistent section
// leaves the initial record empty and does not change whether the image loads.
static void find_dyld_info(const uint8_t* seg, uint32_t cmdsize, uint64_t mapped, Image* out) {
  const char* name = reinterpret_cast<const char*>(seg + 8);
  if (strncmp(name, "__DATA", 16) && strncmp(name, "__DATA_DIRTY", 16)) return;
  uint32_t nsects = rd<uint32_t>(seg + 64);
  if (nsects > (cmdsize - 72) / 80) return;  // segment_command_64 followed by section_64
  uint64_t base = rd<uint64_t>(seg + 24), span = rd<uint64_t>(seg + 32);
  if (mapped < base) return;
  for (uint32_t i = 0; i < nsects; ++i) {
    const uint8_t* sect = seg + 72 + i * 80;
    if (memcmp(sect, "__all_image_info", 16) || memcmp(sect + 16, seg + 8, 16)) continue;
    uint64_t addr = rd<uint64_t>(sect + 32), size = rd<uint64_t>(sect + 40);
    if (!size || size > span || addr < base || addr - base > span - size) continue;
    out->all_image_info_addr = mapped + (addr - base);
    out->all_image_info_size = size;
    return;
  }
}

// Reuse a complete thin-image probe; fat slices retain their own header read.
static bool read_macho_header(int fd, const char* guest_path, uint64_t& base, uint64_t& limit,
                              uint8_t (&hdr)[macho::kHeaderSize]) {
  if (limit < sizeof hdr) return false;
  if (!pread_all(fd, hdr, sizeof hdr, 0)) return false;
  uint32_t magic = be32(hdr);
  if (magic == 0xCAFEBABE || magic == 0xCAFEBABF) {
    bool wide = magic == 0xCAFEBABF;
    uint32_t n = be32(hdr + 4), entsize = wide ? 32 : 20;
    const uint64_t file_size = limit;
    const uint64_t max_n = file_size > 8 ? (file_size - 8) / entsize : 0;
    if (uint64_t{n} > max_n) n = static_cast<uint32_t>(max_n);
    std::vector<uint8_t> arch(entsize);
    bool found = false;
    // Universal Mac binaries can carry both arm64 and arm64e. Keep the first
    // usable arm64 slice as a fallback while looking for the native arm64e one.
    for (uint32_t i = 0; i < n; ++i) {
      const uint64_t off_ent = 8 + uint64_t{i} * entsize;
      if (!pread_all(fd, arch.data(), entsize, off_ent)) break;
      if (be32(arch.data()) != 0x0100000C) continue;
      uint64_t off = wide ? be64(arch.data() + 8) : be32(arch.data() + 8);
      uint64_t size = wide ? be64(arch.data() + 16) : be32(arch.data() + 12);
      bool arm64e = (be32(arch.data() + 4) & 0x00ffffff) == 2;
      if ((!found || arm64e) && off <= file_size && size <= file_size - off) {
        base = off;
        limit = size;
        found = true;
        if (arm64e || !identity::mac()) break;
      }
    }
    if (!found) return false;
    ILOG(kLoad, "fat %s: slice at %#llx+%#llx", guest_path, (unsigned long long)base,
         (unsigned long long)limit);
    return limit >= sizeof hdr && pread_all(fd, hdr, sizeof hdr, base);
  }
  return true;
}

static int map_macho(const char* guest_path, uint32_t filetype, Image* out) {
  *out = Image{};
  char host[path::kMax], canonical[path::kMax];
  if (int e = path::resolve(guest_path, true, host, canonical)) return e;
  trap::VolumeAccess opening(host);
  if (!opening) return darwin::EBUSY_;
  int fd = open(host, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return darwin::err(errno);
  struct stat st;
  if (fstat(fd, &st)) { int e = darwin::err(errno); close(fd); return e; }
  uint64_t base = 0, limit = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
  uint8_t hdr[macho::kHeaderSize];
  if (!read_macho_header(fd, guest_path, base, limit, hdr)) {
    close(fd);
    return 8;  // ENOEXEC
  }
  const macho::Header header = macho::parse_header(hdr);
  if (header.magic != macho::kMagic64 || header.cputype != macho::kCpuTypeArm64 ||
      header.filetype != filetype) {
    close(fd);
    return 8;  // ENOEXEC
  }
  // The header states the command table's size; it has to be in the slice, and the
  // commands inside it (XNU checks both before it reads any command).
  uint32_t ncmds = header.ncmds, sizeofcmds = header.sizeofcmds;
  if (!macho::commands_in_file(sizeofcmds, limit)) {
    close(fd);
    return 8;  // ENOEXEC
  }
  std::vector<uint8_t> command_bytes(sizeofcmds);
  uint8_t* cmds = command_bytes.data();
  if (!pread_all(fd, cmds, sizeofcmds, base + macho::kHeaderSize)) { close(fd); return 8; }
  // Code the App Store encrypted is refused before anything of the file is mapped.
  for (uint32_t i = 0, off = 0; i < ncmds; ++i) {
    uint32_t cmd, size = macho::command_at(cmds, sizeofcmds, off, &cmd);
    if (!size) { close(fd); return 8; }
    if (cmd == macho::kEncryptionInfo || cmd == macho::kEncryptionInfo64) {
      uint32_t at = 0, len = 0;
      if (int e = macho::encrypted_errno(cmds + off, size, &at, &len)) {
        // Say why: the errno alone reads like a broken file.
        if (e == 80 /* EAUTH */)
          logf("ikernel: %s is still encrypted by the App Store (%#x bytes at %#x): it cannot run",
               guest_path, len, at);
        close(fd);
        return e;
      }
    }
    off += size;
  }
  uint64_t mh = 0, entry = 0;
  uint32_t platform = 2;
  uint8_t cdhash[20] = {};
  bool has_cdhash = false;
  const long host_page = sysconf(_SC_PAGESIZE);
  // dyld is linked at 0: slide it to a free range above the executable, as XNU does.
  // PIE executables also receive a non-zero page-aligned ASLR slide, matching XNU
  // (skipped when --probe/--poke is active so absolute guest addresses stay deterministic).
  uint64_t slide = 0;
  if (filetype == 2 && (header.flags & 0x200000u /* MH_PIE */) && !probes_configured()) {
    uint64_t lo = ~0ull, hi = 0;
    for (uint32_t i = 0, off = 0; i < ncmds; ++i) {
      uint32_t cmd, size = macho::command_at(cmds, sizeofcmds, off, &cmd);
      if (!size) { close(fd); return 8; }
      if (cmd == 0x19 /* LC_SEGMENT_64 */) {
        if (size < 72 /* sizeof(segment_command_64) */) { close(fd); return 8; }
        uint64_t seg_vm = rd<uint64_t>(cmds + off + 24);
        uint64_t seg_sz = rd<uint64_t>(cmds + off + 32);
        if (seg_sz && seg_vm >= vm::kGuestLo) {
          if (seg_vm < lo) lo = seg_vm;
          if (seg_vm + seg_sz > hi) hi = seg_vm + seg_sz;
        }
      }
      off += size;
    }
    uint64_t ceiling = g_cache.base ? g_cache.base : vm::guest_hi();
    if (hi <= kMainStackGuard && kMainStackGuard < ceiling) ceiling = kMainStackGuard;
    if (lo < hi && hi + vm::kPage <= ceiling) {
      uint32_t r = 0;
      if (getrandom(&r, sizeof r, 0) != sizeof r) r = static_cast<uint32_t>(getpid());
      uint64_t max_pages = (ceiling - hi) / vm::kPage;
      uint64_t cap = max_pages < 0x400ull ? max_pages : 0x400ull;  // up to 16 MiB
      uint64_t cand = (1ull + (r % cap)) * vm::kPage;
      // Exclude any slide that would overlap the fixed main stack or its guard page.
      if (lo + cand >= kMainStackTop || hi + cand <= kMainStackGuard) slide = cand;
    }
  }
  if (filetype == 7) {
    uint64_t total = 0;
    for (uint32_t i = 0, off = 0; i < ncmds; ++i) {
      uint32_t cmd, size = macho::command_at(cmds, sizeofcmds, off, &cmd);
      if (!size) { close(fd); return 8; }
      if (cmd == 0x19 /* LC_SEGMENT_64 */) {
        if (size < 72 /* sizeof(segment_command_64) */) { close(fd); return 8; }
        uint64_t end = rd<uint64_t>(cmds + off + 24) + rd<uint64_t>(cmds + off + 32);
        if (end > total) total = end;
      }
      off += size;
    }
    uint64_t aligned_total = vm::round_up(total);
    slide = vm::allocate(aligned_total, 0x104000000ull);
    if (!slide) { close(fd); return 12; }
  }
  uint64_t prefetched_ro = 0;
  constexpr uint64_t kMaxPrefetchRo = readahead::kMaxExePrefetch;
  if (filetype == 2) {
    g_prefetch.count = 0;
    if (g_cache_ready && !g_cache_index.empty()) {
      readahead::parse_macho_dylib_loads(cmds, ncmds, sizeofcmds, true, [&](std::string_view dep) {
        const uint64_t dep_mh =
            readahead::find_cache_image(g_cache_index.data(), g_cache_index.size(), g_cache.base, dep);
        add_prefetch_mh(dep_mh, g_prefetch.mhs, g_prefetch.count);
      });
    }
  }
  for (uint32_t i = 0, off = 0; i < ncmds; ++i) {
    uint32_t cmd, size = macho::command_at(cmds, sizeofcmds, off, &cmd);
    if (!size) { close(fd); return 8; }
    if (cmd == 0x32 /* LC_BUILD_VERSION */ && size >= 12) {
      platform = rd<uint32_t>(cmds + off + 8);
    }
    if (filetype == 2 && cmd == 0x1d /* LC_CODE_SIGNATURE */ && size >= 16) {
      const uint32_t dataoff = rd<uint32_t>(cmds + off + 8);
      const uint32_t datasize = rd<uint32_t>(cmds + off + 12);
      if (datasize >= 12 && (!limit || (dataoff <= limit && datasize <= limit - dataoff))) {
        has_cdhash = trap::codesign_parse::parse_cdhash_at(fd, base + dataoff, datasize, cdhash);
      }
    }
    if (cmd == 0x5 /* LC_UNIXTHREAD */ && size >= 16 + 34 * 8 /* flavor, count, ARM_THREAD_STATE64 */ &&
        rd<uint32_t>(cmds + off + 8) == 6 /* ARM_THREAD_STATE64 */) {
      entry = rd<uint64_t>(cmds + off + 16 + 32 * 8) + slide;  // pc after x0..x28, fp, lr, sp
    }
    if (cmd == 0x19 /* LC_SEGMENT_64 */) {
      if (size < 72 /* sizeof(segment_command_64) */) { close(fd); return 8; }
      const uint8_t* c = cmds + off;
      char name[17] = {};
      memcpy(name, c + 8, 16);
      uint64_t vmaddr = rd<uint64_t>(c + 24) + slide, vmsize = rd<uint64_t>(c + 32);
      uint64_t fileoff = rd<uint64_t>(c + 40), filesize = rd<uint64_t>(c + 48);
      uint32_t initprot = rd<uint32_t>(c + 60);
      if (vmsize && vmaddr >= vm::kGuestLo) {
        if (!vm::range_in_guest(vmaddr, vmsize)) { close(fd); return 8; }
        uint64_t mapped = 0;
        if (filesize) {
          if (base && (fileoff > limit || filesize > limit - fileoff)) { close(fd); return 8; }
          mapped = (filesize + host_page - 1) & ~(host_page - 1);
          int prot = to_host_prot(initprot) | (initprot ? PROT_READ : 0);
          void* r = mmap(reinterpret_cast<void*>(vmaddr), mapped, prot | PROT_WRITE,
                         MAP_PRIVATE | MAP_FIXED, fd, static_cast<off_t>(base + fileoff));
          if (r == MAP_FAILED) { close(fd); return darwin::err(errno); }
          if (mapped > filesize) memset(reinterpret_cast<void*>(vmaddr + filesize), 0, mapped - filesize);
          const bool seq_scan = (initprot & 4) && filetype == 2 && mapped >= 64 * 1024;
          if (seq_scan) (void)madvise(r, mapped, MADV_SEQUENTIAL);
          mprotect(r, mapped, prot);
          if (seq_scan) (void)madvise(r, mapped, MADV_NORMAL);
          if (filetype == 2 && !(initprot & 4) && (initprot & 1) &&
              prefetched_ro < kMaxPrefetchRo) {
            const uint64_t take = readahead::advise_willneed_chunked(
                reinterpret_cast<uint64_t>(r), mapped, kMaxPrefetchRo - prefetched_ro,
                [](uint64_t p, uint64_t n) { (void)madvise(reinterpret_cast<void*>(p), n, MADV_WILLNEED); });
            prefetched_ro += take;
          }
          if (fileoff == 0) mh = vmaddr;
        }
        if (vmsize > mapped) {
          void* r = mmap(reinterpret_cast<void*>(vmaddr + mapped), vmsize - mapped,
                         to_host_prot(initprot), MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
          if (r == MAP_FAILED) { close(fd); return darwin::err(errno); }
        }
        vm::mark(vmaddr, vmsize, true);
        memobj::bump_maps_gen();
        if (filetype == 7 && !out->all_image_info_addr) find_dyld_info(c, size, vmaddr, out);
        ILOG(kLoad, "exe %s %#llx+%#llx prot %u", name, (unsigned long long)vmaddr,
             (unsigned long long)vmsize, initprot);
      }
    }
    off += size;
  }
  close(fd);
  if (!mh) return 8;
  out->mh = mh;
  out->entry = entry;
  out->platform = platform;
  out->has_cdhash = has_cdhash;
  if (has_cdhash) memcpy(out->cdhash, cdhash, sizeof cdhash);
  else memset(out->cdhash, 0, sizeof out->cdhash);
  if (filetype == 2 && platform) g_platform = platform;
  const uint32_t dev = static_cast<uint32_t>(trap::volume_dev(host));
  register_file(dev, st.st_ino, canonical);
  out->dev = dev;
  out->ino = st.st_ino;
  return 0;
}

int map_executable(const char* guest_path, Image* out) { return map_macho(guest_path, 2, out); }
int map_dylinker(const char* guest_path, Image* out) { return map_macho(guest_path, 7, out); }

void start_cache_prefetch() {
  if (!g_cache_ready || g_prefetch.count == 0) return;
  uint32_t expected = CachePrefetchState::kIdle;
  if (!g_prefetch.state.compare_exchange_strong(expected, CachePrefetchState::kRunning,
                                                std::memory_order_acq_rel))
    return;
  g_prefetch.cancel.store(false, std::memory_order_release);
  pthread_t th;
  if (create_host_thread(&th, nullptr, prefetch_worker_main, nullptr) == 0) {
    pthread_detach(th);
  } else {
    g_prefetch.state.store(CachePrefetchState::kIdle, std::memory_order_release);
    shm::futex_wake_all(&g_prefetch.state);
  }
}

void stop_cache_prefetch() {
  if (g_prefetch.state.load(std::memory_order_acquire) == CachePrefetchState::kIdle) return;
  g_prefetch.cancel.store(true, std::memory_order_release);
  while (g_prefetch.state.load(std::memory_order_acquire) == CachePrefetchState::kRunning) {
    shm::wait_raw(&g_prefetch.state, CachePrefetchState::kRunning, -1);
  }
}

namespace {

constexpr uint64_t kStackTopZeroPad = 16;

// Populates KernelArgs and the XNU-ordered string area inside [lo, hi), returning the
// 16-byte-aligned initial sp or 0 if the arguments do not fit.
//
// Matching XNU's exec_copyout_strings (bsd/kern/kern_exec.c), strings are placed in ascending
// address order from string_area toward hi:
//   [executable_path\0 + 8B NUL pad]
//   [argv[0]\0 ... argv[argc-1]\0]
//   [envp[0]\0 ... envp[nenv-1]\0 + 8B NUL pad]
//   [apple[0]\0 ... apple[napple-1]\0 + 8B NUL pad]
//   [16 zero bytes up to hi]
//
// Keeping strings in ascending order places envp[1..] and apple[] above envp[0] as on Darwin,
// and the trailing 16 zero bytes ensure callers scanning forward from environ[0] with 8-byte
// (or 16-byte) loads until a zero word stop inside the main stack instead of faulting into the
// guard page mapped immediately above kMainStackTop.
uint64_t layout_stack_args(uint64_t lo, uint64_t hi, uint64_t exe_mh, const char* exec_apple,
                           int argc, const char* const* argv, int nenv, const char* const* envp,
                           int napple, const char* const* apple) {
  if (lo >= hi || (hi & 15ull) != 0 || !exec_apple || argc < 0 || nenv < 0 || napple < 0) return 0;
  if ((argc > 0 && !argv) || (nenv > 0 && !envp) || (napple > 0 && !apple)) return 0;
  const uint64_t stack_size = hi - lo;
  constexpr uint64_t kMaxU64 = ~uint64_t{0};

  auto add_checked = [](uint64_t& dst, uint64_t delta) -> bool {
    if (delta > kMaxU64 - dst) return false;
    dst += delta;
    return true;
  };
  auto align8_checked = [](uint64_t v, uint64_t& out) -> bool {
    if (v > kMaxU64 - 7ull) return false;
    out = (v + 7ull) & ~7ull;
    return true;
  };

  uint64_t pos = strlen(exec_apple) + 1;
  uint64_t argv_off = 0;
  if (!align8_checked(pos, argv_off)) return 0;
  pos = argv_off;
  for (int i = 0; i < argc; ++i) {
    if (!argv[i] || !add_checked(pos, strlen(argv[i]) + 1)) return 0;
  }
  for (int i = 0; i < nenv; ++i) {
    if (!envp[i] || !add_checked(pos, strlen(envp[i]) + 1)) return 0;
  }
  uint64_t apple_off = 0;
  if (!align8_checked(pos, apple_off)) return 0;
  pos = apple_off;
  for (int i = 0; i < napple; ++i) {
    if (!apple[i] || !add_checked(pos, strlen(apple[i]) + 1)) return 0;
  }
  uint64_t string_size = 0;
  if (!align8_checked(pos, string_size)) return 0;

  uint64_t top_reserved = string_size;
  if (!add_checked(top_reserved, kStackTopZeroPad) || top_reserved > stack_size) return 0;

  // Pointer block: mh, argc, argv[0..argc-1], 0, envp[0..nenv-1], 0, exec_apple, apple[0..napple-1], 0.
  const uint64_t np = 6ull + static_cast<uint64_t>(argc) + static_cast<uint64_t>(nenv) +
                      static_cast<uint64_t>(napple);
  if (np > (stack_size - top_reserved) / sizeof(uint64_t)) return 0;
  const uint64_t ptr_bytes = np * sizeof(uint64_t);

  const uint64_t string_area = hi - top_reserved;
  const uint64_t raw_sp = string_area - ptr_bytes;
  const uint64_t sp = raw_sp & ~15ull;
  if (sp < lo) return 0;

  memset(reinterpret_cast<void*>(sp), 0, static_cast<size_t>(hi - sp));

  auto put_str = [](uint64_t& cursor, const char* s) -> uint64_t {
    const size_t n = strlen(s) + 1;
    const uint64_t addr = cursor;
    memcpy(reinterpret_cast<void*>(addr), s, n);
    cursor += n;
    return addr;
  };

  uint64_t* p = reinterpret_cast<uint64_t*>(sp);
  uint64_t exec_cur = string_area;
  const uint64_t exec_addr = put_str(exec_cur, exec_apple);
  uint64_t arg_cur = string_area + argv_off;
  *p++ = exe_mh;
  *p++ = static_cast<uint64_t>(argc);
  for (int i = 0; i < argc; ++i) *p++ = put_str(arg_cur, argv[i]);
  *p++ = 0;
  for (int i = 0; i < nenv; ++i) *p++ = put_str(arg_cur, envp[i]);
  *p++ = 0;
  *p++ = exec_addr;
  uint64_t apple_cur = string_area + apple_off;
  for (int i = 0; i < napple; ++i) *p++ = put_str(apple_cur, apple[i]);
  *p++ = 0;
  return sp;
}

}  // namespace

uint64_t build_stack(const Image& exe, const char* guest_path, int argc, const char* const* argv,
                     const char* const* envp, uint64_t* stack_lo, uint64_t* stack_hi, uint32_t main_thread_port) {
  // iOS: a 1 MiB main stack just below the shared region's neighbourhood; we take 8 MiB.
  constexpr uint64_t kSize = kMainStackSize;
  constexpr uint64_t kTop = kMainStackTop;
  uint64_t lo = kTop - kSize;
  if (!vm::is_free(lo - vm::kPage, kSize + vm::kPage)) fatal("stack range taken");
  vm::mark(lo - vm::kPage, kSize + vm::kPage, true);  // guard page stays PROT_NONE
  if (mmap(reinterpret_cast<void*>(lo), kSize, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
    fatal("stack: %s", strerror(errno));
  memobj::bump_maps_gen();
  *stack_lo = lo;
  *stack_hi = kTop;

  uint64_t rnd[6];
  if (getrandom(rnd, sizeof rnd, 0) != sizeof rnd) memset(rnd, 0, sizeof rnd);
  // XNU populates apple[0] executable_path from vn_getpath(imgp->ip_vp) — the canonical
  // symlink-resolved path (e.g. /private/var/containers/...) rather than the unresolved
  // caller path (/var/containers/...). Frameworks such as Meta's PNGraphQLModel match
  // _dyld_get_image_name(i) against NSBundle.mainBundle.bundlePath (which is canonicalized);
  // passing /var/... caused every app-bundle image to miss the prefix check.
  char host[path::kMax], canonical[path::kMax];
  const char* exe_path =
      path::resolve(guest_path, true, host, canonical) == 0 ? canonical : guest_path;
  char exec_apple[path::kMax + 32];
  snprintf(exec_apple, sizeof exec_apple, "executable_path=%s", exe_path);
  char apple[12][160];
  int napple = 0;
  snprintf(apple[napple++], 160, "ptr_munge=0x%llx", (unsigned long long)rnd[0]);
  snprintf(apple[napple++], 160, "main_stack=0x%llx,0x%llx,0x%llx,0x%llx",
           (unsigned long long)kTop, (unsigned long long)kSize, (unsigned long long)lo, 0ull);
  snprintf(apple[napple++], 160, "executable_file=0x%llx,0x%llx", (unsigned long long)exe.dev,
           (unsigned long long)exe.ino);
  snprintf(apple[napple++], 160, "dyld_file=0x%llx,0x%llx", (unsigned long long)g_cache.dev,
           (unsigned long long)g_cache.ino);
  char cdhash_hex[41];
  if (exe.has_cdhash) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (int k = 0; k < 20; ++k) {
      cdhash_hex[k * 2 + 0] = kHex[(exe.cdhash[k] >> 4) & 0xfu];
      cdhash_hex[k * 2 + 1] = kHex[exe.cdhash[k] & 0xfu];
    }
    cdhash_hex[40] = '\0';
  } else {
    memset(cdhash_hex, '0', 40);
    cdhash_hex[40] = '\0';
  }
  snprintf(apple[napple++], 160, "executable_cdhash=%s", cdhash_hex);
  snprintf(apple[napple++], 160, "executable_boothash=%040llx", 0ull);
  snprintf(apple[napple++], 160, "arm64e_abi=os");
  snprintf(apple[napple++], 160, "th_port=0x%x", main_thread_port);
  snprintf(apple[napple++], 160, "stack_guard=0x%llx", (unsigned long long)(rnd[1] & ~0xFFull));
  snprintf(apple[napple++], 160, "malloc_entropy=0x%llx,0x%llx", (unsigned long long)rnd[2],
           (unsigned long long)rnd[3]);

  int nenv = 0;
  while (envp && envp[nenv]) ++nenv;

  const char* apple_ptrs[12];
  for (int i = 0; i < napple; ++i) apple_ptrs[i] = apple[i];
  uint64_t sp =
      layout_stack_args(lo, kTop, exe.mh, exec_apple, argc, argv, nenv, envp, napple, apple_ptrs);
  if (!sp) fatal("stack args overflow");
  return sp;
}

}  // namespace idows::loader
