// Guest wrappers of native COM objects (com.h).
#include "hle/com.h"

#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace t3r::hle {
namespace {

struct Wrapper {
  void* native = nullptr;
  uint32_t guest = 0;
  void* data = nullptr;
  void (*free)(void*) = nullptr;
};
// A fixed table, so Native() reads it without the lock while others wrap.
constexpr uint32_t kMaxWrappers = 1u << 18;
std::mutex g_lock;
std::unique_ptr<Wrapper[]> g_wrappers{new Wrapper[kMaxWrappers]};
uint32_t g_used = 1;  // id 0 is no object
std::vector<uint32_t> g_freeIds;
std::unordered_map<void*, uint32_t> g_byNative;
// Released wrappers' guest blocks, freed only after this many later releases.
// The game keeps comparing interface pointers it has released (its render
// state cache skips SetStreamSource/SetIndices for "the same" buffer), and the
// native device may still hold the old object through a private reference: a
// new object wrapped at a freed address would then never be bound. On 32-bit,
// where the guest pointer is the native one, that live old object keeps its
// address from being reused.
constexpr size_t kQuarantine = 1u << 16;
std::deque<uint32_t> g_released;

Wrapper* Find(uint32_t guest) {
  if (!guest) return nullptr;
  const uint32_t id = R32(guest + 4);
  if (!id || id >= kMaxWrappers || g_wrappers[id].guest != guest) return nullptr;
  return &g_wrappers[id];
}
void DropData(Wrapper& w) {
  if (w.data && w.free) w.free(w.data);
  w.data = nullptr;
  w.free = nullptr;
}

}  // namespace

uint32_t MakeVtable(const char* name, std::initializer_list<Method> methods) {
  const uint32_t vt = GuestAlloc(static_cast<uint32_t>(methods.size() * 4));
  uint32_t i = 0;
  for (const Method& m : methods) W32(vt + 4 * i++, NewThunk(name, m.argBytes, m.fn));
  return vt;
}

uint32_t Wrap(void* native, uint32_t vtable, bool fresh) {
  if (!native) return 0;
  std::lock_guard<std::mutex> lock(g_lock);
  auto it = g_byNative.find(native);
  if (it != g_byNative.end()) {
    Wrapper& w = g_wrappers[it->second];
    if (fresh || R32(w.guest) != vtable) {
      DropData(w);
      W32(w.guest, vtable);
    }
    return w.guest;
  }
  uint32_t id;
  if (!g_freeIds.empty()) {
    id = g_freeIds.back();
    g_freeIds.pop_back();
  } else {
    if (g_used == kMaxWrappers) Fatal(Current(), "more than %u live COM objects", kMaxWrappers);
    id = g_used++;
  }
  const uint32_t guest = GuestAlloc(8);
  W32(guest, vtable);
  W32(guest + 4, id);
  g_wrappers[id] = {native, guest, nullptr, nullptr};
  g_byNative[native] = id;
  return guest;
}

void* Native(uint32_t guest) {
  const Wrapper* w = Find(guest);
  return w ? w->native : nullptr;
}

void* WrapperData(uint32_t guest) {
  std::lock_guard<std::mutex> lock(g_lock);
  const Wrapper* w = Find(guest);
  return w ? w->data : nullptr;
}

void SetWrapperData(uint32_t guest, void* data, void (*free)(void*)) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (Wrapper* w = Find(guest)) {
    DropData(*w);
    w->data = data;
    w->free = free;
  } else if (data && free) {
    free(data);
  }
}

uint32_t ReleaseWrapper(uint32_t guest) {
  void* native = Native(guest);
  if (!native) return 0;
  const uint32_t n = CallNative<unsigned long>(native, 2);
  if (!n) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (Wrapper* w = Find(guest)) {
      const uint32_t id = R32(guest + 4);
      DropData(*w);
      g_byNative.erase(w->native);
      *w = {};
      g_freeIds.push_back(id);
      W32(guest + 4, 0);
      g_released.push_back(guest);
      if (g_released.size() > kQuarantine) {
        GuestFree(g_released.front());
        g_released.pop_front();
      }
    }
  }
  return n;
}

bool Wrapped(void* native) {
  std::lock_guard<std::mutex> lock(g_lock);
  return g_byNative.count(native) != 0;
}

std::vector<uint32_t> LiveWrappers(uint32_t vtable) {
  std::lock_guard<std::mutex> lock(g_lock);
  std::vector<uint32_t> out;
  for (uint32_t id = g_used; id-- > 1;)
    if (g_wrappers[id].guest && R32(g_wrappers[id].guest) == vtable) out.push_back(g_wrappers[id].guest);
  return out;
}

void ForgetWrapper(uint32_t guest) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (Wrapper* w = Find(guest)) {
    const uint32_t id = R32(guest + 4);
    DropData(*w);
    g_byNative.erase(w->native);
    *w = {};
    g_freeIds.push_back(id);
    W32(guest + 4, 0);
    GuestFree(guest);
  }
}

unsigned ReleaseLeftovers(uint32_t vtable, bool (*filter)(void*)) {
  unsigned n = 0;
  for (uint32_t guest : LiveWrappers(vtable)) {
    void* native = Native(guest);
    if (!native) continue;
    if (!filter || filter(native)) {
      for (int i = 0; i < 100000 && CallNative<unsigned long>(native, 2); ++i) {
      }
      ++n;
    }
    ForgetWrapper(guest);
  }
  return n;
}

}  // namespace t3r::hle
