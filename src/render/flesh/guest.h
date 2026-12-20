#pragma once
// Helpers for the native replacements of the game's render functions:
// arguments, returns, and calls back into guest code (portable).
#include <cstdint>

#include "runtime/recomp.h"

namespace t3r::flesh {

// The i-th dword argument of the function being replaced (the guest stack
// holds the return address, then the arguments).
inline uint32_t Arg(Ctx* c, uint32_t i) { return R32(c->esp + 4u + 4u * i); }
// Returns from a __stdcall / __thiscall function with `args` dword arguments.
inline void Ret(Ctx* c, uint32_t args) { c->esp += 4u + 4u * args; }

// Calls guest code at `target` with up to three dword arguments (pushed
// right to left, a dummy return address on top). The callee pops what its
// convention says; returns eax.
inline uint32_t Call(Ctx* c, uint32_t target) {
  PUSH32(0u);
  t3r_call(c, target);
  return c->eax;
}
inline uint32_t Call(Ctx* c, uint32_t target, uint32_t a0) {
  PUSH32(a0);
  return Call(c, target);
}
inline uint32_t Call(Ctx* c, uint32_t target, uint32_t a0, uint32_t a1) {
  PUSH32(a1);
  return Call(c, target, a0);
}
// __thiscall virtual method at vtable offset `slot` of guest object `self`.
inline uint32_t Virtual(Ctx* c, uint32_t self, uint32_t slot) {
  c->ecx = self;
  return Call(c, R32(R32(self) + slot));
}
inline uint32_t Virtual(Ctx* c, uint32_t self, uint32_t slot, uint32_t a0) {
  c->ecx = self;
  return Call(c, R32(R32(self) + slot), a0);
}
inline uint32_t Method(Ctx* c, uint32_t self, uint32_t fn, uint32_t a0, uint32_t a1) {
  c->ecx = self;
  return Call(c, fn, a0, a1);
}

// The engine's statistics: adds `count` to counter `id` (the value of one
// of the counter-id globals) of group 3, the renderer's, as every draw does.
// The original pushes (3, id, count), calls the stats singleton getter
// 0x10D3A810 (which leaves them on the stack) and then the singleton's
// add 0x10D3A1F0 (__thiscall, pops them).
inline void AddStat(Ctx* c, uint32_t idGlobal, uint32_t count) {
  PUSH32(count);
  PUSH32(R32(idGlobal));
  PUSH32(3u);
  Call(c, 0x10D3A810u);
  c->ecx = c->eax;
  Call(c, 0x10D3A1F0u);
}

// RenderState, the engine's state cache object, and its SetIndices.
// The game's Direct3D device (the global D3DDrv sets); 0 before it exists.
constexpr uint32_t kDeviceGlobal = 0x10F2C8B8u;
inline bool HaveDevice() { return R32(kDeviceGlobal) != 0; }

constexpr uint32_t kRenderState = 0x10F31BE0u;
constexpr uint32_t kRenderStateSetIndices = 0x10936B20u;
inline void CachedSetIndices(Ctx* c, uint32_t ib, uint32_t baseVertex) {
  Method(c, R32(kRenderState), kRenderStateSetIndices, ib, baseVertex);
}

}  // namespace t3r::flesh
