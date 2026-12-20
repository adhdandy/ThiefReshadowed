#include "platform/memory.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>

// The guest's pages are 4 KB; the host's may be larger (16 KB on Apple
// silicon and newer Androids). A range is then committed in the host's pages
// around it, and only whole host pages inside a range are given back.

namespace t3r::platform {

void* Reserve(size_t size) {
  void* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}

bool Commit(void* p, size_t size) {
  const uintptr_t page = PageSize(), at = reinterpret_cast<uintptr_t>(p);
  const uintptr_t lo = at & ~(page - 1), hi = (at + size + page - 1) & ~(page - 1);
  return mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE) == 0;
}

bool Decommit(void* p, size_t size) {
  const uintptr_t page = PageSize(), at = reinterpret_cast<uintptr_t>(p), end = at + size;
  uintptr_t lo = (at + page - 1) & ~(page - 1), hi = end & ~(page - 1);
  // The ends, in host pages shared with what is around: zeroed, as a later
  // commit of them must find them.
  auto zero = [](uintptr_t from, uintptr_t to) {
    if (from >= to) return true;
    void* const q = reinterpret_cast<void*>(from);
    if (!Commit(q, to - from)) return false;
    std::memset(q, 0, to - from);
    return true;
  };
  if (lo >= hi) return zero(at, end);
  if (!zero(at, lo) || !zero(hi, end)) return false;
  // Fresh zero pages, inaccessible again.
  void* const q = reinterpret_cast<void*>(lo);
  return mmap(q, hi - lo, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == q;
}

void Release(void* p, size_t size) { munmap(p, size); }

bool CommitAt(void* p, size_t size) {
  // Without MAP_FIXED the address is a hint: anything else means it is taken.
  void* q = mmap(p, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (q == p) return true;
  if (q != MAP_FAILED) munmap(q, size);
  return Commit(p, size);  // already ours (part of a reservation)
}

size_t PageSize() { return static_cast<size_t>(sysconf(_SC_PAGESIZE)); }

}  // namespace t3r::platform
