#pragma once
// Guest COM objects that wrap native (64-bit) ones, for the 64-bit host.
//
// A wrapper is 8 bytes of guest memory: the guest vtable (thunks), then an
// id that finds the native object. The same native interface always gets the
// same wrapper, so the game's pointer comparisons hold. Methods call the
// native object's vtable slot; Release frees the wrapper with the native
// object's last reference.
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "hle/hle.h"

namespace t3r::hle {

struct Method {
  int argBytes;  // including `this`
  Handler fn;
};
// A guest vtable of thunks.
uint32_t MakeVtable(const char* name, std::initializer_list<Method> methods);

// The guest wrapper of native, made on first use with vtable; 0 for null.
// `fresh` (a native object just created) drops what a wrapper left over from
// a dead object at the same address held; so does a different vtable.
uint32_t Wrap(void* native, uint32_t vtable, bool fresh = false);
// The native object of a wrapper (null if it is not one).
void* Native(uint32_t guest);
// Per-wrapper host data (a mirror for locks and the like), freed with
// `free` when the wrapper goes or is reused.
void* WrapperData(uint32_t guest);
void SetWrapperData(uint32_t guest, void* data, void (*free)(void*));
// Releases the native object; the wrapper goes when its count reaches 0.
uint32_t ReleaseWrapper(uint32_t guest);

// Between runs (a restart): the live wrappers with `vtable`, newest first,
// and a wrapper dropped without touching its native object.
std::vector<uint32_t> LiveWrappers(uint32_t vtable);
bool Wrapped(void* native);  // the guest has a live wrapper of it
void ForgetWrapper(uint32_t guest);
// Releases what the game left of a native object (to a count of 0) and drops
// its wrapper: `filter` (if any) picks which. Returns how many.
unsigned ReleaseLeftovers(uint32_t vtable, bool (*filter)(void* native) = nullptr);

// The native object's method `slot`, called with `self` first.
template <typename R, typename... A>
R CallNative(void* self, int slot, A... args) {
  using Fn = R(__stdcall*)(void*, A...);
  return reinterpret_cast<Fn>((*reinterpret_cast<void***>(self))[slot])(self, args...);
}

inline float F(uint32_t bits) {
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

}  // namespace t3r::hle
