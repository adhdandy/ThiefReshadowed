// Guest address -> recompiled function (portable).

#include <algorithm>
#include <utility>
#include <vector>

#include "common/log.h"
#include "core/guest.h"

namespace t3r::rt {
namespace {
std::vector<T3RFn> g_table;  // indexed by va - textLo
// Host code address -> guest function, for the profiler (sorted by host address).
std::vector<std::pair<uintptr_t, uint32_t>> g_hostToGuest;
}  // namespace

GuestImage& Image() {
  static GuestImage image;
  return image;
}

void InitDispatch() {
  const GuestImage& im = Image();
  g_table.assign(im.textHi - im.textLo, nullptr);
  g_hostToGuest.clear();
  for (unsigned i = 0; i < t3r_function_count; ++i) {
    uint32_t va = t3r_functions[i].va;
    if (va >= im.textLo && va < im.textHi) g_table[va - im.textLo] = t3r_functions[i].fn;
    g_hostToGuest.emplace_back(reinterpret_cast<uintptr_t>(t3r_functions[i].fn), va);
  }
  std::sort(g_hostToGuest.begin(), g_hostToGuest.end());
  T3R_LOG("dispatch: %u recompiled functions", t3r_function_count);
}

T3RFn Lookup(uint32_t va) {
  uint32_t off = va - Image().textLo;
  return off < g_table.size() ? g_table[off] : nullptr;
}

uint32_t GuestFunctionForHost(uintptr_t pc) {
  auto it = std::upper_bound(g_hostToGuest.begin(), g_hostToGuest.end(), std::make_pair(pc, UINT32_MAX));
  return it == g_hostToGuest.begin() ? 0 : std::prev(it)->second;
}

}  // namespace t3r::rt

extern "C" void t3r_call(Ctx* c, uint32_t target) {
  if (T3RFn fn = t3r::rt::Lookup(target)) {
    fn(c);
    return;
  }
  const auto& im = t3r::rt::Image();
  if (target >= im.base && target < im.base + im.size)
    t3r_fatal(c, target, "call into guest image at an address that was not recompiled", nullptr);
  if (target < 0x10000) t3r_fatal(c, target, "call through null/invalid function pointer", nullptr);
  t3r::rt::NativeCall(c, target);
}
