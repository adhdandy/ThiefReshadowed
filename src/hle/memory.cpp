// Guest memory for the 64-bit host: VirtualAlloc-style regions in the guest's
// 4 GB, and heaps (a TLSF allocator) on top of them. Portable.
#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"
#include "platform/memory.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kPage = 0x1000, kGranule = 0x10000;
constexpr uint32_t kLowest = 0x00010000, kHighest = 0xFFE00000;  // thunks live above
constexpr uint32_t kMemFree = 0x10000, kMemPrivate = 0x20000, kMemImage = 0x1000000;
constexpr uint32_t kPageReadWrite = 0x04;

struct Region {
  uint32_t size = 0;
  bool image = false;
  std::vector<uint8_t> committed;  // per page
};
std::mutex g_mem;
std::map<uint32_t, Region> g_regions;  // by base

uint8_t* Host(uint32_t va) { return t3r_membase + va; }

// The region holding va (end() if none). Under g_mem.
std::map<uint32_t, Region>::iterator Find(uint32_t va) {
  auto it = g_regions.upper_bound(va);
  if (it == g_regions.begin()) return g_regions.end();
  --it;
  return va - it->first < it->second.size ? it : g_regions.end();
}

bool Overlaps(uint32_t va, uint32_t size) {
  auto it = g_regions.lower_bound(va);
  if (it != g_regions.end() && it->first < va + size) return true;
  if (it != g_regions.begin()) {
    --it;
    if (it->first + it->second.size > va) return true;
  }
  return false;
}

// A free range of size bytes (64 KB aligned); 0 if none.
uint32_t FindFree(uint32_t size, bool topDown) {
  if (!topDown) {
    uint32_t at = kLowest;
    for (auto& [base, r] : g_regions) {
      if (base >= at && base - at >= size) break;
      at = std::max(at, (base + r.size + kGranule - 1) & ~(kGranule - 1));
    }
    return at <= kHighest && kHighest - at >= size ? at : 0;
  }
  uint32_t top = kHighest;
  for (auto it = g_regions.rbegin(); it != g_regions.rend(); ++it) {
    const uint32_t end = it->first + it->second.size;
    if (end <= top && top - end >= size) break;
    top = std::min(top, it->first);
  }
  const uint32_t at = (top - size) & ~(kGranule - 1);
  return top >= size && at >= kLowest && !Overlaps(at, size) ? at : 0;
}

bool CommitPages(uint32_t base, Region& r, uint32_t va, uint32_t size) {
  const uint32_t lo = va & ~(kPage - 1), hi = (va + size + kPage - 1) & ~(kPage - 1);
  if (lo < base || hi - base > r.size) return false;
  if (!platform::Commit(Host(lo), hi - lo)) return false;
  std::fill(r.committed.begin() + (lo - base) / kPage, r.committed.begin() + (hi - base) / kPage, 1);
  return true;
}

}  // namespace

uint32_t VirtualAlloc(uint32_t va, uint32_t size, uint32_t type) {
  if (!size) return 0;
  std::lock_guard<std::mutex> lock(g_mem);
  if (va && !(type & kMemReserve)) {
    // Commit inside a reservation.
    auto it = Find(va);
    if (it == g_regions.end() || !CommitPages(it->first, it->second, va, size)) return 0;
    return va & ~(kPage - 1);
  }
  const uint32_t lo = va & ~(kGranule - 1);
  const uint32_t bytes = ((va ? va - lo : 0) + size + kPage - 1) & ~(kPage - 1);
  uint32_t at = lo;
  if (va) {
    if (Overlaps(lo, bytes)) return 0;
  } else {
    at = FindFree((bytes + kGranule - 1) & ~(kGranule - 1), type & kMemTopDown);
    if (!at) return 0;
  }
  Region& r = g_regions[at];
  r.size = bytes;
  r.committed.assign(bytes / kPage, 0);
  if ((type & kMemCommit) && !CommitPages(at, r, at, bytes)) {
    g_regions.erase(at);
    return 0;
  }
  return va ? va & ~(kPage - 1) : at;
}

bool VirtualFree(uint32_t va, uint32_t size, uint32_t type) {
  std::lock_guard<std::mutex> lock(g_mem);
  auto it = Find(va);
  if (it == g_regions.end()) return false;
  Region& r = it->second;
  if (type & kMemRelease) {
    if (va != it->first || size) return false;
    platform::Decommit(Host(it->first), r.size);
    g_regions.erase(it);
    return true;
  }
  if (!(type & kMemDecommit)) return false;
  const uint32_t lo = va & ~(kPage - 1);
  uint32_t hi = size ? (va + size + kPage - 1) & ~(kPage - 1) : it->first + r.size;
  if (hi - it->first > r.size) return false;
  platform::Decommit(Host(lo), hi - lo);
  std::fill(r.committed.begin() + (lo - it->first) / kPage, r.committed.begin() + (hi - it->first) / kPage, 0);
  return true;
}

bool VirtualQuery(uint32_t va, MemInfo* out) {
  std::lock_guard<std::mutex> lock(g_mem);
  const uint32_t page = va & ~(kPage - 1);
  *out = MemInfo{};
  out->base = page;
  auto it = Find(va);
  if (it == g_regions.end()) {
    auto next = g_regions.upper_bound(va);
    const uint64_t end = next == g_regions.end() ? 0x100000000ull : next->first;
    out->regionSize = static_cast<uint32_t>(std::min<uint64_t>(end - page, 0xFFFFF000u));
    out->state = kMemFree;
    out->protect = 0x01;  // PAGE_NOACCESS
    return true;
  }
  const Region& r = it->second;
  size_t i = (page - it->first) / kPage, j = i;
  while (j < r.committed.size() && r.committed[j] == r.committed[i]) ++j;
  out->allocationBase = it->first;
  out->allocationProtect = kPageReadWrite;
  out->regionSize = static_cast<uint32_t>((j - i) * kPage);
  out->state = r.committed[i] ? kMemCommit : kMemReserve;
  out->protect = r.committed[i] ? kPageReadWrite : 0;
  out->type = r.image ? kMemImage : kMemPrivate;
  return true;
}

bool Readable(uint32_t va, uint32_t size) {
  if (!size) return true;
  if (uint64_t{va} + size > 0x100000000ull) return false;
  std::lock_guard<std::mutex> lock(g_mem);
  for (uint32_t p = va & ~(kPage - 1); p < va + size && p >= (va & ~(kPage - 1)); p += kPage) {
    auto it = Find(p);
    if (it == g_regions.end() || !it->second.committed[(p - it->first) / kPage]) return false;
  }
  return true;
}

bool MapFixed(uint32_t va, uint32_t size) {
  std::lock_guard<std::mutex> lock(g_mem);
  const uint32_t bytes = (size + kPage - 1) & ~(kPage - 1);
  if ((va & (kPage - 1)) || Overlaps(va, bytes)) return false;
  Region& r = g_regions[va];
  r.size = bytes;
  r.image = true;
  r.committed.assign(bytes / kPage, 0);
  return CommitPages(va, r, va, bytes);
}

// --- heaps: TLSF -------------------------------------------------------------
// Block: a 16-byte header in guest memory, then the payload.
//   +0 previous physical block (0 for a pool's first), +4 size | flags
//   (total, a multiple of 16), +8 requested bytes, +12 unused;
//   free blocks: +16 next free, +20 previous free.
// A pool ends with a used header of size 0, so coalescing stops there.
namespace {

constexpr uint32_t kHeader = 16, kMinBlock = 32;
constexpr uint32_t kFree = 1, kLarge = 2, kFlags = 15;
constexpr uint32_t kSlLog2 = 4, kSl = 1u << kSlLog2, kSmall = kSl * 16;  // 256
constexpr unsigned kFl = 26;
constexpr uint32_t kPoolBytes = 4u << 20, kLargeBytes = 1u << 20;

int Fls(uint32_t v) {
  int n = 31;
  while (!(v >> n)) --n;
  return n;
}
int Ffs(uint32_t v) {
  int n = 0;
  while (!(v >> n & 1)) ++n;
  return n;
}

struct Heap {
  std::mutex lock;
  uint32_t flMap = 0;
  uint32_t slMap[kFl] = {};
  uint32_t heads[kFl][kSl] = {};
  std::vector<uint32_t> pools;  // regions, released with the heap
  std::vector<uint32_t> large;  // live large blocks' regions

  static uint32_t Size(uint32_t b) { return R32(b + 4) & ~kFlags; }
  static uint32_t Flags(uint32_t b) { return R32(b + 4) & kFlags; }
  static void Set(uint32_t b, uint32_t size, uint32_t flags) { W32(b + 4, size | flags); }

  static void Mapping(uint32_t size, unsigned* fl, unsigned* sl) {
    if (size < kSmall) {
      *fl = 0;
      *sl = size / 16;
      return;
    }
    const int f = Fls(size);
    *sl = (size >> (f - kSlLog2)) ^ kSl;
    *fl = static_cast<unsigned>(f - 7);
  }
  void Insert(uint32_t b) {
    unsigned fl, sl;
    Mapping(Size(b), &fl, &sl);
    const uint32_t head = heads[fl][sl];
    W32(b + 16, head);
    W32(b + 20, 0);
    if (head) W32(head + 20, b);
    heads[fl][sl] = b;
    flMap |= 1u << fl;
    slMap[fl] |= 1u << sl;
  }
  void Remove(uint32_t b) {
    unsigned fl, sl;
    Mapping(Size(b), &fl, &sl);
    const uint32_t next = R32(b + 16), prev = R32(b + 20);
    if (next) W32(next + 20, prev);
    if (prev)
      W32(prev + 16, next);
    else
      heads[fl][sl] = next;
    if (!heads[fl][sl]) {
      slMap[fl] &= ~(1u << sl);
      if (!slMap[fl]) flMap &= ~(1u << fl);
    }
  }
  uint32_t FindFit(uint32_t size) {
    if (size >= kSmall) size += (1u << (Fls(size) - kSlLog2)) - 1;
    unsigned fl, sl;
    Mapping(size, &fl, &sl);
    if (fl >= kFl) return 0;
    uint32_t slm = slMap[fl] & (sl < 32 ? ~0u << sl : 0);
    if (!slm) {
      const uint32_t flm = fl + 1 < 32 ? flMap & (~0u << (fl + 1)) : 0;
      if (!flm) return 0;
      fl = static_cast<unsigned>(Ffs(flm));
      slm = slMap[fl];
    }
    return heads[fl][Ffs(slm)];
  }
  bool Grow(uint32_t need) {
    const uint32_t bytes = std::max(kPoolBytes, (need + 2 * kHeader + kGranule - 1) & ~(kGranule - 1));
    const uint32_t pool = VirtualAlloc(0, bytes, kMemReserve | kMemCommit);
    if (!pool) return false;
    pools.push_back(pool);
    const uint32_t b = pool, end = pool + bytes - kHeader;
    W32(b, 0);
    Set(b, end - b, kFree);
    W32(end, b);
    Set(end, 0, 0);
    Insert(b);
    return true;
  }
  // Splits b (used, not in a list) to size, freeing the rest.
  void Trim(uint32_t b, uint32_t size) {
    const uint32_t total = Size(b);
    if (total - size < kMinBlock) return;
    const uint32_t rest = b + size, next = b + total;
    Set(b, size, Flags(b));
    W32(rest, b);
    Set(rest, total - size, kFree);
    W32(next, rest);
    Merge(rest);
  }
  // Coalesces free block b (not in a list) with its free neighbours, then lists it.
  void Merge(uint32_t b) {
    uint32_t next = b + Size(b);
    if (Flags(next) & kFree) {
      Remove(next);
      Set(b, Size(b) + Size(next), kFree);
      next = b + Size(b);
      W32(next, b);
    }
    const uint32_t prev = R32(b);
    if (prev && (Flags(prev) & kFree)) {
      Remove(prev);
      Set(prev, Size(prev) + Size(b), kFree);
      W32(next, prev);
      b = prev;
    }
    Insert(b);
  }

  uint32_t Alloc(uint32_t want, bool zero) {
    const uint32_t size = std::max(kMinBlock, (want + kHeader + 15) & ~15u);
    if (size >= kLargeBytes) {
      const uint32_t r = VirtualAlloc(0, size, kMemReserve | kMemCommit);
      if (!r) return 0;
      large.push_back(r);
      W32(r, 0);
      Set(r, size, kLarge);
      W32(r + 8, want);
      return r + kHeader;  // fresh pages are zero
    }
    uint32_t b = FindFit(size);
    if (!b) {
      if (!Grow(size)) return 0;
      b = FindFit(size);
      if (!b) return 0;
    }
    Remove(b);
    Set(b, Size(b), 0);
    Trim(b, size);
    W32(b + 8, want);
    if (zero) std::memset(T3R_PTR(b + kHeader), 0, want);
    return b + kHeader;
  }
  void Free(uint32_t p) {
    const uint32_t b = p - kHeader;
    if (Flags(b) & kLarge) {
      large.erase(std::remove(large.begin(), large.end(), b), large.end());
      VirtualFree(b, 0, kMemRelease);
      return;
    }
    Set(b, Size(b), kFree);
    Merge(b);
  }
  uint32_t Realloc(uint32_t p, uint32_t want, bool zero, bool inPlaceOnly) {
    const uint32_t b = p - kHeader;
    const uint32_t old = R32(b + 8);
    const uint32_t size = std::max(kMinBlock, (want + kHeader + 15) & ~15u);
    if (!(Flags(b) & kLarge)) {
      if (size <= Size(b)) {
        Trim(b, size);
        W32(b + 8, want);
        if (zero && want > old) std::memset(T3R_PTR(p + old), 0, want - old);
        return p;
      }
      const uint32_t next = b + Size(b);
      if ((Flags(next) & kFree) && Size(b) + Size(next) >= size) {
        Remove(next);
        Set(b, Size(b) + Size(next), 0);
        W32(b + Size(b), b);
        Trim(b, size);
        W32(b + 8, want);
        if (zero && want > old) std::memset(T3R_PTR(p + old), 0, want - old);
        return p;
      }
    } else if (size <= Size(b)) {
      W32(b + 8, want);
      if (zero && want > old) std::memset(T3R_PTR(p + old), 0, want - old);
      return p;
    }
    if (inPlaceOnly) return 0;
    const uint32_t q = Alloc(want, zero);
    if (!q) return 0;
    std::memcpy(T3R_PTR(q), T3R_PTR(p), std::min(old, want));
    Free(p);
    return q;
  }
};

std::mutex g_heapsLock;
std::map<uint32_t, Heap*> g_heaps;
uint32_t g_processHeap = 0;

Heap* Get(uint32_t handle) {
  std::lock_guard<std::mutex> lock(g_heapsLock);
  auto it = g_heaps.find(handle);
  return it == g_heaps.end() ? nullptr : it->second;
}

}  // namespace

uint32_t HeapCreate(uint32_t initial) {
  auto* h = new Heap;
  if (!h->Grow(std::max(initial, kPoolBytes / 2))) {
    delete h;
    return 0;
  }
  const uint32_t handle = h->pools.front();
  std::lock_guard<std::mutex> lock(g_heapsLock);
  g_heaps[handle] = h;
  return handle;
}

bool HeapDestroy(uint32_t handle) {
  Heap* h;
  {
    std::lock_guard<std::mutex> lock(g_heapsLock);
    auto it = g_heaps.find(handle);
    if (it == g_heaps.end() || handle == g_processHeap) return false;
    h = it->second;
    g_heaps.erase(it);
  }
  for (uint32_t r : h->pools) VirtualFree(r, 0, kMemRelease);
  for (uint32_t r : h->large) VirtualFree(r, 0, kMemRelease);
  delete h;
  return true;
}

uint32_t ProcessHeap() {
  static const uint32_t heap = [] {
    g_processHeap = HeapCreate(kPoolBytes);
    return g_processHeap;
  }();
  return heap;
}

uint32_t HeapAlloc(uint32_t heap, uint32_t flags, uint32_t size) {
  Heap* h = Get(heap);
  if (!h) return 0;
  std::lock_guard<std::mutex> lock(h->lock);
  return h->Alloc(size, flags & kHeapZeroMemory);
}

bool HeapFree(uint32_t heap, uint32_t p) {
  if (!p) return true;
  Heap* h = Get(heap);
  if (!h) return false;
  std::lock_guard<std::mutex> lock(h->lock);
  h->Free(p);
  return true;
}

uint32_t HeapReAlloc(uint32_t heap, uint32_t flags, uint32_t p, uint32_t size) {
  Heap* h = Get(heap);
  if (!h || !p) return 0;
  std::lock_guard<std::mutex> lock(h->lock);
  return h->Realloc(p, size, flags & kHeapZeroMemory, flags & kHeapReallocInPlaceOnly);
}

uint32_t HeapSize(uint32_t heap, uint32_t p) {
  if (!Get(heap) || !p) return UINT32_MAX;
  return R32(p - kHeader + 8);
}

// --- runs -------------------------------------------------------------------
namespace {
std::vector<uint32_t> g_keptRegions;  // sorted
std::vector<uint32_t> g_keptHeaps;
}  // namespace

void MarkRunMemory() {
  ProcessHeap();
  {
    std::lock_guard<std::mutex> lock(g_mem);
    g_keptRegions.clear();
    for (const auto& [base, r] : g_regions) g_keptRegions.push_back(base);
  }
  std::lock_guard<std::mutex> lock(g_heapsLock);
  g_keptHeaps.clear();
  for (const auto& [handle, h] : g_heaps) g_keptHeaps.push_back(handle);
}

// The run's heaps, then its regions. The process heap is the host's too (COM
// wrappers, vtables, lock mirrors), so it stays, with what the run left in it.
void ReleaseRunMemory() {
  std::vector<uint32_t> heaps;
  {
    std::lock_guard<std::mutex> lock(g_heapsLock);
    for (const auto& [handle, h] : g_heaps)
      if (std::find(g_keptHeaps.begin(), g_keptHeaps.end(), handle) == g_keptHeaps.end()) heaps.push_back(handle);
  }
  for (uint32_t h : heaps) HeapDestroy(h);
  std::vector<uint32_t> keep = g_keptRegions;
  {
    std::lock_guard<std::mutex> lock(g_heapsLock);
    for (const auto& [handle, h] : g_heaps) {
      keep.insert(keep.end(), h->pools.begin(), h->pools.end());
      keep.insert(keep.end(), h->large.begin(), h->large.end());
    }
  }
  std::sort(keep.begin(), keep.end());
  std::vector<uint32_t> regions;
  uint64_t bytes = 0;
  {
    std::lock_guard<std::mutex> lock(g_mem);
    for (const auto& [base, r] : g_regions) {
      if (r.image || std::binary_search(keep.begin(), keep.end(), base)) continue;
      regions.push_back(base);
      bytes += r.size;
    }
  }
  for (uint32_t base : regions) VirtualFree(base, 0, kMemRelease);
  T3R_LOG("restart: freed %zu heap(s) and %zu region(s) (%llu MB reserved)", heaps.size(), regions.size(),
          static_cast<unsigned long long>(bytes >> 20));
}

uint32_t GuestString(const std::string& s) {
  const uint32_t p = GuestAlloc(static_cast<uint32_t>(s.size() + 1));
  if (p) std::memcpy(T3R_PTR(p), s.c_str(), s.size() + 1);
  return p;
}

}  // namespace t3r::hle
