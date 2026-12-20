// The Direct3D COM calls left in the game's render code, routed to render::
// (src/render/device.h). config/recomp.toml's [render_calls] lists the call
// instructions; the recompiler replaces each with t3r_rc_<method>(c), which
// runs where the guest's `call [vtable + slot]` would. The guest has pushed
// the object and the arguments (__stdcall); these read them, call the
// renderer, put the result in eax and pop them, as the callee would.
//
// Milestone 2 of docs/RENDERER_REWRITE.md: with these, no function in the
// renderer map calls Direct3D itself. Guest pointers become host pointers
// here; handles (objects, the window) stay guest values.
#include <cstring>

#include "render/device.h"
#include "render/flesh/guest.h"

namespace {
using namespace t3r::render;

// The pushed object and its i-th argument.
uint32_t This(Ctx* c) { return R32(c->esp); }
uint32_t A(Ctx* c, uint32_t i) { return R32(c->esp + 4u + 4u * i); }
void* P(Ctx* c, uint32_t i) {
  const uint32_t a = A(c, i);
  return a ? T3R_PTR(a) : nullptr;
}
uint32_t* Out(Ctx* c, uint32_t i) { return reinterpret_cast<uint32_t*>(P(c, i)); }
float F(Ctx* c, uint32_t i) {
  const uint32_t bits = A(c, i);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
void Done(Ctx* c, uint32_t args, uint32_t result) {
  c->eax = result;
  c->esp += 4u + 4u * args;
}

// A device call on the object the guest pushed: the engine's device unless
// the code names another (render targets keep a copy of it).
struct OnDevice {
  explicit OnDevice(Ctx* c) : other(This(c) != R32(t3r::flesh::kDeviceGlobal)) {
    if (other) UseDevice(This(c));
  }
  ~OnDevice() {
    if (other) UseDevice(0);
  }
  bool other;
};
}  // namespace

#define T3R_DEVICE_CALL(name, args, expr) \
  extern "C" void t3r_rc_##name(Ctx* c) { \
    uint32_t r; \
    { \
      OnDevice on(c); \
      r = (expr); \
    } \
    Done(c, args, r); \
  }
#define T3R_OBJECT_CALL(name, args, expr) \
  extern "C" void t3r_rc_##name(Ctx* c) { Done(c, args, (expr)); }

// IDirect3DDevice8.
T3R_DEVICE_CALL(TestCooperativeLevel, 0, TestCooperativeLevel())
T3R_DEVICE_CALL(BeginScene, 0, BeginScene())
T3R_DEVICE_CALL(EndScene, 0, EndScene())
T3R_DEVICE_CALL(Present, 4, Present(P(c, 0), P(c, 1), A(c, 2), P(c, 3)))
T3R_DEVICE_CALL(CreateVertexBuffer, 5, CreateVertexBuffer(A(c, 0), A(c, 1), A(c, 2), A(c, 3), Out(c, 4)))
T3R_DEVICE_CALL(CreateIndexBuffer, 5, CreateIndexBuffer(A(c, 0), A(c, 1), A(c, 2), A(c, 3), Out(c, 4)))
T3R_DEVICE_CALL(SetRenderTarget, 2, SetRenderTarget(A(c, 0), A(c, 1)))
T3R_DEVICE_CALL(Clear, 6, Clear(A(c, 0), P(c, 1), A(c, 2), A(c, 3), F(c, 4), A(c, 5)))
T3R_DEVICE_CALL(SetTransform, 2, SetTransform(A(c, 0), P(c, 1)))
T3R_DEVICE_CALL(GetTransform, 2, GetTransform(A(c, 0), P(c, 1)))
T3R_DEVICE_CALL(SetViewport, 1, SetViewport(P(c, 0)))
T3R_DEVICE_CALL(GetViewport, 1, GetViewport(P(c, 0)))
T3R_DEVICE_CALL(SetRenderState, 2, SetRenderState(A(c, 0), A(c, 1)))
T3R_DEVICE_CALL(SetTexture, 2, SetTexture(A(c, 0), A(c, 1)))
T3R_DEVICE_CALL(SetTextureStageState, 3, SetTextureStageState(A(c, 0), A(c, 1), A(c, 2)))
T3R_DEVICE_CALL(DrawPrimitive, 3, Draw(A(c, 0), A(c, 1), A(c, 2)))
T3R_DEVICE_CALL(DrawIndexedPrimitive, 5, DrawIndexed(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4)))
T3R_DEVICE_CALL(DrawPrimitiveUP, 4, DrawUP(A(c, 0), A(c, 1), P(c, 2), A(c, 3)))
T3R_DEVICE_CALL(SetVertexShaderConstant, 3, SetVertexShaderConstants(A(c, 0), P(c, 1), A(c, 2)))
T3R_DEVICE_CALL(SetPixelShaderConstant, 3, SetPixelShaderConstants(A(c, 0), P(c, 1), A(c, 2)))

// Resources: IUnknown, vertex and index buffers, textures, surfaces.
T3R_OBJECT_CALL(AddRef, 0, AddRef(This(c)))
T3R_OBJECT_CALL(Release, 0, Release(This(c)))
T3R_OBJECT_CALL(BufferLock, 4, LockBuffer(This(c), A(c, 0), A(c, 1), Out(c, 2), A(c, 3)))
T3R_OBJECT_CALL(BufferUnlock, 0, UnlockBuffer(This(c)))
T3R_OBJECT_CALL(TextureGetLevelDesc, 2, GetTextureLevelDesc(This(c), A(c, 0), P(c, 1)))
T3R_OBJECT_CALL(TextureGetSurfaceLevel, 2, GetTextureSurface(This(c), A(c, 0), Out(c, 1)))
T3R_OBJECT_CALL(SurfaceGetDesc, 1, GetSurfaceDesc(This(c), P(c, 0)))
