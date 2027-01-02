// SPDX-License-Identifier: GPL-3.0-or-later

#include "routines.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "log.h"
#include "signals.h"
#include "vm.h"

namespace idows::routines {
namespace {

constexpr uint64_t kTop = 1ull << 47;  // no address of a process's is beyond
constexpr uint64_t kHostPage = 4096;

// The processor does not look at an address's top byte.
uint64_t untagged(uint64_t addr) { return addr & ((1ull << 56) - 1); }
bool within(uint64_t addr, uint64_t n) { return addr < kTop && n < kTop; }
void* at_guest(uint64_t addr) { return reinterpret_cast<void*>(addr); }

// x0 = memmove(x0, x1, x2)
bool move(uint64_t* x) {
  const uint64_t dst = untagged(x[0]), src = untagged(x[1]), n = x[2];
  if (!n) return true;
  if (!within(dst, n) || !within(src, n)) return false;
  // Where the two overlap, what is done before a fault would be read by the guest's own code as if it
  // were the source: so it is known first that none comes. (What is read is read before, or written
  // over, by the same bytes.)
  if (dst - src < n || src - dst < n) {
    const uint64_t last = dst + n - 1;
    if (idows_guest_writable(at_guest(last)) != 0) return false;
    for (uint64_t p = dst; p <= last; p = (p | (kHostPage - 1)) + 1)
      if (idows_guest_writable(at_guest(p)) != 0) return false;
    uint8_t byte;
    if (idows_guest_write(&byte, at_guest(src + n - 1), 1) != 0) return false;
    for (uint64_t p = src; p < src + n; p = (p | (kHostPage - 1)) + 1)
      if (idows_guest_write(&byte, at_guest(p), 1) != 0) return false;
  }
  return idows_guest_move(at_guest(dst), at_guest(src), n) == 0;
}

bool fill(uint64_t dst, int byte, uint64_t n) {
  dst = untagged(dst);
  return !n || (within(dst, n) && idows_guest_fill(at_guest(dst), byte, n) == 0);
}
// x0 = memset(x0, w1, x2)
bool set(uint64_t* x) { return fill(x[0], static_cast<int>(x[1] & 0xff), x[2]); }
// bzero(x0, x1)
bool zero(uint64_t* x) { return fill(x[0], 0, x[1]); }

// As the library's list of exports names them
constexpr struct { const char* name; Routine routine; } kNames[] = {
    {"__platform_memmove", move},
    {"__platform_memcpy", move},
    {"__platform_memset", set},
    {"__platform_bzero", zero},
};
constexpr char kLibrary[] = "/usr/lib/system/libsystem_platform.dylib";

struct Found { uint64_t pc; Routine routine; };
Found g_found[16];
int g_nfound;

void add(uint64_t pc, Routine routine) {
  if (pc & 3 || !vm::range_in_guest(pc, 4) || at(pc) || g_nfound == static_cast<int>(std::size(g_found))) return;
  g_found[g_nfound++] = {pc, routine};
}

bool read(uint64_t addr, void* out, size_t n) {
  return vm::range_in_guest(addr, n) && idows_guest_write(out, at_guest(addr), n) == 0;
}
template <class T>
T word(const std::vector<uint8_t>& b, size_t at) {
  T v{};
  if (at <= b.size() && sizeof v <= b.size() - at) memcpy(&v, &b[at], sizeof v);
  return v;
}

// The list of a library's exports is a tree of the names' letters (mach-o/loader.h, LC_DYLD_EXPORTS_TRIE).
// A node is the length of what it says of the name that ends there (flags, and the address from the
// library's header on), that, the number of its children, and for each the letters that lead to it and
// where it is.
struct Exports {
  const std::vector<uint8_t>& trie;
  uint64_t header;

  bool number(size_t& at, uint64_t& v) const {
    v = 0;
    for (int shift = 0; at < trie.size() && shift < 64; shift += 7) {
      const uint8_t b = trie[at++];
      v |= uint64_t{b & 0x7fu} << shift;
      if (!(b & 0x80)) return true;
    }
    return false;
  }
  void name(std::string_view n, size_t at) const {
    uint64_t flags, offset;
    if (!number(at, flags) || flags & 0x0b || !number(at, offset)) return;  // of another library, or no code
    for (const auto& k : kNames) {
      const std::string_view known = k.name;
      // (one processor's variant is called NAME$VARIANT$WHICH)
      if (n == known || (n.starts_with(known) && n.substr(known.size()).starts_with("$VARIANT$")))
        add(header + offset, k.routine);
    }
  }
  void walk(size_t at, std::string& prefix, int depth) const {
    uint64_t size;
    if (depth > 128 || !number(at, size) || size >= trie.size() - at) return;
    if (size) name(prefix, at);
    at += size;
    for (unsigned children = trie[at++]; children; --children) {
      const size_t end = at;
      const void* nul = at < trie.size() ? memchr(&trie[at], 0, trie.size() - at) : nullptr;
      if (!nul) return;
      at = static_cast<size_t>(static_cast<const uint8_t*>(nul) - trie.data()) + 1;
      uint64_t child;
      const size_t before = prefix.size();
      prefix.append(reinterpret_cast<const char*>(&trie[end]), at - 1 - end);
      if (!number(at, child) || child >= trie.size()) return;
      // (only towards a name that is looked for)
      for (const auto& k : kNames) {
        const size_t common = std::min(prefix.size(), strlen(k.name));
        if (prefix.compare(0, common, k.name, common) == 0) {
          walk(child, prefix, depth + 1);
          break;
        }
      }
      prefix.resize(before);
    }
  }
};

// The library's header, from the cache's list of libraries (dyld_cache_header's imagesOffset and
// imagesCount, and before dyld-940 where the header's first version had them).
uint64_t library(uint64_t cache) {
  uint32_t start = 0, list[2] = {};
  if (!read(cache + 0x10, &start, 4)) return 0;  // where the header ends
  if (start < 0x1c8 || !read(cache + 0x1c0, list, 8) || !list[1])
    if (!read(cache + 0x18, list, 8)) return 0;
  for (uint32_t i = 0; i < list[1] && i < 20000; ++i) {
    struct { uint64_t address, modified, inode; uint32_t path, pad; } image;
    char path[sizeof kLibrary];
    if (!read(cache + list[0] + uint64_t{i} * sizeof image, &image, sizeof image)) return 0;
    if (read(cache + image.path, path, sizeof path) && !memcmp(path, kLibrary, sizeof path)) return image.address;
  }
  return 0;
}

}  // namespace

Routine at(uint64_t pc) {
  for (int i = 0; i < g_nfound; ++i)
    if (g_found[i].pc == pc) return g_found[i].routine;
  return nullptr;
}

void find(uint64_t cache) {
  const uint64_t header = library(cache);
  std::vector<uint8_t> head(32);
  if (!header || !read(header, head.data(), head.size()) || word<uint32_t>(head, 0) != 0xfeedfacf) {
    logf("ikernel: no libsystem_platform in the cache's list: memmove and memset are translated");
    return;
  }
  const uint32_t count = word<uint32_t>(head, 16), size = word<uint32_t>(head, 20);
  std::vector<uint8_t> commands(size <= 1 << 16 ? size : 0);
  if (commands.empty() || !read(header + 32, commands.data(), size)) return;
  uint64_t linkedit = 0;  // the address of the file's first byte, as that segment has it
  uint32_t offset = 0, length = 0;
  for (size_t i = 0, at = 0; i < count && at + 8 <= size; ++i) {
    const uint32_t kind = word<uint32_t>(commands, at), n = word<uint32_t>(commands, at + 4);
    if (n < 8) break;
    if (kind == 0x19 && at + 72 <= size && !memcmp(&commands[at + 8], "__LINKEDIT", 11))  // LC_SEGMENT_64
      linkedit = word<uint64_t>(commands, at + 24) - word<uint64_t>(commands, at + 40);
    if (kind == 0x80000033)  // LC_DYLD_EXPORTS_TRIE
      offset = word<uint32_t>(commands, at + 8), length = word<uint32_t>(commands, at + 12);
    if (kind == 0x22 || kind == 0x80000022)  // LC_DYLD_INFO(_ONLY)
      offset = word<uint32_t>(commands, at + 40), length = word<uint32_t>(commands, at + 44);
    at += n;
  }
  std::vector<uint8_t> trie(length <= 1 << 20 ? length : 0);
  if (!linkedit || trie.empty() || !read(linkedit + offset, trie.data(), length)) return;
  std::string prefix;
  Exports{trie, header}.walk(0, prefix, 0);
  logf("ikernel: %d of the cache's memmove, memset and bzero are the host's", g_nfound);
}

}  // namespace idows::routines
