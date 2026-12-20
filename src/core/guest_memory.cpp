// The guest address space (portable).

#include "common/log.h"
#include "core/guest.h"
#include "platform/memory.h"

#if UINTPTR_MAX != 0xFFFFFFFFu
// Base of the guest's 4 GB on a 64-bit host (T3R_PTR adds guest addresses to
// it). A guest access past 4 GB cannot happen: addresses are 32-bit.
extern "C" {
uint8_t* t3r_membase = nullptr;
}
#endif

namespace t3r::rt {

bool ReserveGuestSpace() {
#if UINTPTR_MAX == 0xFFFFFFFFu
  return true;  // identity-mapped
#else
  if (t3r_membase) return true;
  constexpr size_t kSpace = size_t{1} << 32;
  // The 64 KB past the end catch an unaligned access at the top of guest space.
  t3r_membase = static_cast<uint8_t*>(platform::Reserve(kSpace + 0x10000));
  if (!t3r_membase) {
    T3R_LOG("guest: could not reserve 4 GB of address space");
    return false;
  }
  T3R_LOG("guest: address space at %p", static_cast<void*>(t3r_membase));
  return true;
#endif
}

bool CommitGuest(uint32_t va, size_t size) {
  const size_t page = platform::PageSize();
  const size_t lo = va & ~(page - 1), hi = (size_t{va} + size + page - 1) & ~(page - 1);
#if UINTPTR_MAX == 0xFFFFFFFFu
  return platform::CommitAt(T3R_PTR(lo), hi - lo);  // guest address == host address
#else
  return platform::Commit(t3r_membase + lo, hi - lo);
#endif
}

}  // namespace t3r::rt
