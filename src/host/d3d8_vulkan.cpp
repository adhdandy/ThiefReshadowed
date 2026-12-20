// Direct3D 8 on the native Vulkan backend (milestone 3 of
// docs/RENDERER_REWRITE.md): vulkan\d3d8.dll, in DXVK's old place. The
// 64-bit host (src/hle/d3d8.cpp) calls these COM objects for the guest, with
// Direct3D 8's 64-bit structure layouts (a 32-bit build keeps the 32-bit
// ones, as the game would call it natively). The objects
// sit on src/render/vulkan (Tracker, TextureResource, BufferResource).
// Caps, the adapter identity and the CheckDeviceFormat answers are DXVK's
// (captured on 2026-12-10), so the game makes the choices it makes today.
//
// Not covered yet: table fog, MSAA, the formats the game
// never creates (refused and logged).
#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef T3R_WIN32_COMPAT
#include "platform/win32/platform.h"
#endif
#include "render/vulkan/resources.h"
#include "render/vulkan/tracker.h"

#ifdef __ANDROID__
#include <vulkan/vulkan_android.h>  // after vulkan.h
#elif !defined(T3R_WIN32_COMPAT)
#include <vulkan/vulkan_win32.h>  // after vulkan.h
#endif

namespace {
using namespace t3r::render::vk;

constexpr HRESULT kOk = 0;
constexpr HRESULT kInvalidCall = static_cast<HRESULT>(0x8876086Cu);
constexpr HRESULT kNotAvailable = static_cast<HRESULT>(0x8876086Au);
constexpr HRESULT kNotFound = static_cast<HRESULT>(0x88760866u);
#define API __stdcall

// --- Log ---
FILE* g_log = nullptr;
void Log(const char* fmt, ...) {
  if (!g_log) {
    char path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Log), &self);
    GetModuleFileNameA(self, path, MAX_PATH);
    char* slash = std::strrchr(path, '\\');
    if (char* s = std::strrchr(path, '/'); s && (!slash || s > slash)) slash = s;  // a host path (compat layer)
    if (slash) std::strcpy(slash + 1, "d3d8_vulkan.log");
    g_log = std::fopen(path, "w");
    if (!g_log) return;
  }
  va_list a;
  va_start(a, fmt);
  std::vfprintf(g_log, fmt, a);
  va_end(a);
  std::fputc('\n', g_log);
  std::fflush(g_log);
}

// --- D3D8 structures ---
struct SurfaceDesc {
  DWORD Format, Type, Usage, Pool;
  UINT Size;
  DWORD MultiSampleType;
  UINT Width, Height;
};
struct VertexBufferDesc {
  DWORD Format, Type, Usage, Pool;
  UINT Size;
  DWORD FVF;
};
struct IndexBufferDesc {
  DWORD Format, Type, Usage, Pool;
  UINT Size;
};
struct LockedRect {
  INT Pitch;
  void* pBits;
};
struct Viewport8 {
  DWORD X, Y, Width, Height;
  float MinZ, MaxZ;
};
struct DisplayMode {
  UINT Width, Height, RefreshRate;
  DWORD Format;
};
struct PresentParameters {
  UINT BackBufferWidth, BackBufferHeight;
  DWORD BackBufferFormat;
  UINT BackBufferCount;
  DWORD MultiSampleType, SwapEffect;
  HWND hDeviceWindow;
  BOOL Windowed, EnableAutoDepthStencil;
  DWORD AutoDepthStencilFormat, Flags;
  UINT FullScreen_RefreshRateInHz, FullScreen_PresentationInterval;
};
struct AdapterIdentifier {
  char Driver[512];
  char Description[512];
  LARGE_INTEGER DriverVersion;
  DWORD VendorId, DeviceId, SubSysId, Revision;
  GUID DeviceIdentifier;
  DWORD WHQLLevel;
};
struct CreationParameters {
  UINT AdapterOrdinal;
  DWORD DeviceType;
  HWND hFocusWindow;
  DWORD BehaviorFlags;
};
// Direct3D 8's layouts: 52 and 16 bytes on 32-bit Windows, 56 and 24 on
// 64-bit (where the 64-bit host forwards the guest's calls here).
static_assert(sizeof(PresentParameters) == (sizeof(void*) == 4 ? 52 : 56));
static_assert(sizeof(CreationParameters) == (sizeof(void*) == 4 ? 16 : 24));
enum : DWORD { kRtSurface = 1, kRtTexture = 3, kRtCube = 5, kRtVertexBuffer = 6, kRtIndexBuffer = 7 };
enum : DWORD { kUsageRenderTarget = 1, kUsageDepthStencil = 2 };
enum : DWORD { kPoolDefault = 0, kPoolManaged = 1, kPoolSystem = 2 };
constexpr DWORD kFormatVertexData = 100, kFormatD24S8 = 75;

// DXVK's D3DCAPS8 for the adapter (53 dwords).
const uint32_t kCaps[53] = {
    0x00000001, 0x00000000, 0x00020000, 0x200A0000, 0x00000020, 0x8000000F, 0x00000001, 0x001BBEF0, 0x00000FF2,
    0x00736191, 0x000000FF, 0x00001FFF, 0x00001FFF, 0x000000FF, 0x00084208, 0x0001ECC5, 0x07030700, 0x07030700,
    0x07030700, 0x0000003F, 0x0000003F, 0x0000001F, 0x00004000, 0x00004000, 0x00002000, 0x00002000, 0x00004000,
    0x00000010, 0x501502F9, 0xC7000000, 0xC7000000, 0x47000000, 0x47000000, 0x00000000, 0x000000FF, 0x00100008,
    0x03FFFFFF, 0x00000008, 0x00000008, 0x0000007B, 0x00000008, 0x00000006, 0x00000004, 0x00000000, 0x44FFFE00,
    0x00555555, 0x00FFFFFF, 0x00000010, 0x000001FC, 0xFFFE0101, 0x00000100, 0xFFFF0104, 0x7F7FFFFF};

bool ColorFormat(DWORD f) {
  switch (f) {
    case 21: case 22: case 23: case 24: case 25: case 26: case 28: case 30: case 31: case 34: case 50: case 51:
    case 52: case 60: case 61: case 62: case 63: case 64: case 65: case 67: case kFormatDXT1: case 0x32545844:
    case kFormatDXT3: case 0x34545844: case kFormatDXT5: case 0x59565955: case 0x32595559:
      return true;
    default:
      return false;
  }
}
bool DepthFormat(DWORD f) { return f == 75 || f == 77 || f == 80; }
// DXVK's CheckDeviceFormat answers (adapter format X8R8G8B8).
HRESULT CheckFormat(DWORD usage, DWORD rtype, DWORD f) {
  const bool anyType = rtype == kRtSurface || rtype == kRtTexture || rtype == kRtCube;
  if (usage & kUsageRenderTarget) return anyType && (f == 21 || f == 22 || f == 23 || f == 24) ? kOk : kNotAvailable;
  if (usage & kUsageDepthStencil)
    return (rtype == kRtSurface || rtype == kRtTexture) && DepthFormat(f) ? kOk : kNotAvailable;
  if (ColorFormat(f)) return anyType ? kOk : kNotAvailable;
  return DepthFormat(f) && rtype == kRtTexture ? kOk : kNotAvailable;
}

// --- Vtables ---
// Every slot gets a stub of the right size (stdcall pops the arguments);
// the methods we implement replace theirs.
enum Iface { kD3D8, kDevice, kTexture, kCube, kSurface, kVertexBuffer, kIndexBuffer, kIfaces };
const char* const kIfaceNames[kIfaces] = {"IDirect3D8", "IDirect3DDevice8", "IDirect3DTexture8",
                                          "IDirect3DCubeTexture8", "IDirect3DSurface8", "IDirect3DVertexBuffer8",
                                          "IDirect3DIndexBuffer8"};
template <int I>
struct Arity;
template <>
struct Arity<kD3D8> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 0, 3, 1, 3, 2, 5, 6, 5, 5, 3, 1, 6};
};
template <>
struct Arity<kDevice> {
  static constexpr uint8_t a[] = {
      2, 0, 0, 0, 0, 1, 1, 1, 1, 1, 3, 3, 1, 2, 1, 4, 3, 1, 2, 1,  // 0-19
      7, 8, 6, 5, 5, 6, 5, 4, 5, 2, 1, 2, 1, 1, 0, 0, 6, 2, 2, 2,  // 20-39
      1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1, 1, 2, 1, 1,  // 40-59
      2, 2, 3, 3, 1, 3, 2, 2, 1, 1, 3, 5, 4, 8, 5, 4, 1, 1, 1, 3,  // 60-79
      3, 3, 3, 3, 3, 2, 2, 2, 1, 1, 1, 3, 3, 3, 3, 3, 1};          // 80-96
};
// Resource (0-10), base texture (11-13), texture (14-18).
template <>
struct Arity<kTexture> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 4, 3, 1, 1, 0, 0, 0, 1, 0, 0, 2, 2, 4, 1, 1};
};
template <>
struct Arity<kCube> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 4, 3, 1, 1, 0, 0, 0, 1, 0, 0, 2, 3, 5, 2, 2};
};
template <>
struct Arity<kSurface> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 4, 3, 1, 2, 1, 3, 0};
};
template <>
struct Arity<kVertexBuffer> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 4, 3, 1, 1, 0, 0, 0, 4, 0, 1};
};
template <>
struct Arity<kIndexBuffer> {
  static constexpr uint8_t a[] = {2, 0, 0, 1, 4, 3, 1, 1, 0, 0, 0, 4, 0, 1};
};

void Unhandled(int iface, int slot) {
  static bool seen[kIfaces][97];
  if (seen[iface][slot]) return;
  seen[iface][slot] = true;
  Log("not implemented: %s slot %d", kIfaceNames[iface], slot);
}
template <int I, int S, typename... A>
HRESULT API Stub(void*, A...) {
  Unhandled(I, S);
  return kInvalidCall;
}
template <size_t>
using Dword = uint32_t;
template <int I, int S, size_t... N>
void* StubFor(std::index_sequence<N...>) {
  return reinterpret_cast<void*>(&Stub<I, S, Dword<N>...>);
}
template <int I, size_t... S>
void FillStubs(void** vt, std::index_sequence<S...>) {
  ((vt[S] = StubFor<I, static_cast<int>(S)>(std::make_index_sequence<Arity<I>::a[S]>{})), ...);
}
template <int I>
struct Vtable {
  static constexpr size_t kSlots = sizeof(Arity<I>::a);
  void* slots[kSlots];
  Vtable() { FillStubs<I>(slots, std::make_index_sequence<kSlots>{}); }
  template <typename F>
  void Set(size_t slot, F fn) {
    slots[slot] = reinterpret_cast<void*>(fn);
  }
};

// --- Objects ---
struct Device;
// `refs` is the public count (AddRef/Release). The device's bindings
// (streams, indices, textures, render targets) hold `priv` references, as
// DXVK does, so a Release returns 0 once the caller's last reference goes
// even while the object is still bound; it is deleted when both are 0. The
// 64-bit host drops its guest wrapper of an object at a Release of 0.
struct Unknown {
  void** vtbl;
  LONG refs = 1;
  LONG priv = 0;
};
ULONG API AddRefOf(Unknown* self) { return static_cast<ULONG>(++self->refs); }

// A surface: a level of a texture (its references are the texture's), or
// a standalone one (back buffer, depth, image, lockable render target).
struct Texture;
struct Surface : Unknown {
  enum Kind { kLevel, kBackBuffer, kDepth, kImage, kTarget } kind = kLevel;
  Device* device = nullptr;
  Texture* container = nullptr;
  UINT face = 0, level = 0, width = 0, height = 0;
  DWORD format = 0, usage = 0, pool = 0;
  DWORD lockFlags = 0;          // of the open lock
  std::vector<uint8_t> memory;  // kImage, kTarget (reads zero)
  std::unique_ptr<TextureResource> target;  // kTarget
  uint32_t Pitch() const {
    const bool dxt = format == kFormatDXT1 || format == kFormatDXT3 || format == kFormatDXT5;
    return dxt ? (width + 3) / 4 * (format == kFormatDXT1 ? 8 : 16) : width * 4;
  }
  uint32_t Rows() const {
    const bool dxt = format == kFormatDXT1 || format == kFormatDXT3 || format == kFormatDXT5;
    return dxt ? (height + 3) / 4 : height;
  }
};
struct Texture : Unknown {
  Device* device = nullptr;
  bool cube = false;
  DWORD format = 0, usage = 0, pool = 0;
  TextureResource res;
  std::vector<std::unique_ptr<Surface>> surfaces;  // face * levels + level
};
struct Buffer8 : Unknown {
  Device* device = nullptr;
  bool index = false;
  DWORD format = 0, usage = 0, pool = 0, fvf = 0, size = 0;
  BufferResource res;
};

struct D3D8 : Unknown {};

// HDR output as the host last set it (T3RSetHdr), for every device made
// from now on, and the device it applies to now.
struct HdrSettings {
  bool on = false;
  float whiteNits = 200.0f;
  int blackLevel = 0;
} g_hdr;
Device* g_current = nullptr;

struct Device : Unknown {
  D3D8* d3d = nullptr;
  HWND window = nullptr;
  DWORD behavior = 0, deviceType = 1;
  PresentParameters pp{};
  Context ctx;
  std::unique_ptr<Tracker> tracker;
  bool frameBegun = false, frameFailed = false;
  Viewport8 viewport{};
  uint8_t material[68] = {};
  uint16_t gamma[3 * 256] = {};
  Surface backBuffer, depth;
  Unknown* textures[4] = {};
  Buffer8* stream = nullptr;
  UINT streamStride = 0;
  Buffer8* indices = nullptr;
  UINT baseVertex = 0;
  Surface* renderTarget = nullptr;
  Surface* depthTarget = nullptr;
  DWORD vertexShader = 0, pixelShader = 0;
  std::vector<uint32_t> declOnlyShaders;  // handles created without a function
  uint32_t presents = 0;
  HCURSOR cursor = nullptr;  // the hardware cursor (SetCursorProperties)
  std::vector<uint32_t> cursorImage;  // its pixels and hot spot, to skip remaking it
  bool cursorShown = false;
#ifdef __ANDROID__
  void* nativeWindow = nullptr;  // the app window the surface is of (null: none)
#endif

  bool EnsureFrame() {
    if (frameBegun) return true;
    if (frameFailed) return false;
    if (!tracker->BeginFrame()) {
      frameFailed = true;
      return false;
    }
    frameBegun = true;
    return true;
  }
};

// Keeps a private reference in a slot (a texture level's references are its
// texture's).
void Grab(Surface* s);
void Drop(Surface* s);
void Grab(Unknown* texture);
void Drop(Unknown* texture);
void Grab(Buffer8* b);
void Drop(Buffer8* b);
template <typename T>
void Hold(T*& slot, T* value) {
  if (value) Grab(value);
  T* old = slot;
  slot = value;
  if (old) Drop(old);
}

// --- Surface ---
ULONG API SurfaceAddRef(Surface* s);
ULONG API SurfaceRelease(Surface* s);
Vtable<kSurface>& SurfaceVtbl();

Texture* TextureOf(Unknown* base);

HRESULT API SurfaceQI(Surface* s, REFIID, void** out) {
  if (!out) return kInvalidCall;
  SurfaceAddRef(s);
  *out = s;
  return kOk;
}
HRESULT API SurfaceGetDevice(Surface* s, void** out);
HRESULT API SurfaceGetContainer(Surface* s, REFIID, void** out) {
  if (!s->container) return kInvalidCall;
  ++s->container->refs;
  *out = s->container;
  return kOk;
}
HRESULT API SurfaceGetDesc(Surface* s, SurfaceDesc* d) {
  *d = {s->format, kRtSurface, s->usage, s->pool, s->Pitch() * s->Rows(), 0, s->width, s->height};
  return kOk;
}
bool ReadBack(Surface* s);
HRESULT API SurfaceLockRect(Surface* s, LockedRect* out, const RECT* r, DWORD flags) {
  if (s->kind == Surface::kLevel) {
    TextureResource::Locked l;
    TextureResource::Rect rect;
    if (r) rect = {static_cast<uint32_t>(r->left), static_cast<uint32_t>(r->top), static_cast<uint32_t>(r->right),
                   static_cast<uint32_t>(r->bottom)};
    if (!s->container->res.Lock(s->face, s->level, r ? &rect : nullptr, flags, &l)) return kInvalidCall;
    *out = {static_cast<INT>(l.pitch), l.bits};
    return kOk;
  }
  if (s->kind == Surface::kImage || s->kind == Surface::kTarget) {
    // A lockable render target: what the GPU drew, read back now (the work
    // so far is submitted and waited for). Writes stay on the CPU side.
    if (s->kind == Surface::kTarget && !ReadBack(s)) Log("LockRect: render-target readback failed");
    s->lockFlags = flags;
    const bool dxt = s->format == kFormatDXT1 || s->format == kFormatDXT3 || s->format == kFormatDXT5;
    size_t offset = 0;
    if (r) offset = dxt ? (r->top / 4) * s->Pitch() + (r->left / 4) * (s->format == kFormatDXT1 ? 8 : 16)
                        : r->top * s->Pitch() + r->left * 4;
    *out = {static_cast<INT>(s->Pitch()), s->memory.data() + offset};
    return kOk;
  }
  Log("LockRect on the back buffer or depth: refused");
  return kInvalidCall;
}
HRESULT API SurfaceUnlockRect(Surface* s) {
  if (s->kind == Surface::kTarget && !(s->lockFlags & 0x10)) {  // not D3DLOCK_READONLY
    static bool once = false;
    if (!once) Log("UnlockRect on a render target: CPU writes are not uploaded");
    once = true;
  }
  if (s->kind == Surface::kLevel) s->container->res.Unlock(s->face, s->level);
  return kOk;
}

Vtable<kSurface>& SurfaceVtbl() {
  static Vtable<kSurface> v = [] {
    Vtable<kSurface> t;
    t.Set(0, &SurfaceQI);
    t.Set(1, &SurfaceAddRef);
    t.Set(2, &SurfaceRelease);
    t.Set(3, &SurfaceGetDevice);
    t.Set(7, &SurfaceGetContainer);
    t.Set(8, &SurfaceGetDesc);
    t.Set(9, &SurfaceLockRect);
    t.Set(10, &SurfaceUnlockRect);
    return t;
  }();
  return v;
}

void InitSurface(Surface* s, Surface::Kind kind, Device* dev, UINT w, UINT h, DWORD format, DWORD usage, DWORD pool) {
  s->vtbl = SurfaceVtbl().slots;
  s->kind = kind;
  s->device = dev;
  s->width = w;
  s->height = h;
  s->format = format;
  s->usage = usage;
  s->pool = pool;
}

// --- Textures ---
ULONG API TextureRelease(Texture* t) {
  const LONG n = --t->refs;
  if (n == 0 && t->priv == 0) delete t;
  return static_cast<ULONG>(n);
}
ULONG API SurfaceAddRef(Surface* s) {
  if (s->container) return AddRefOf(s->container);
  return AddRefOf(s);
}
ULONG API SurfaceRelease(Surface* s) {
  if (s->container) return TextureRelease(s->container);
  const LONG n = --s->refs;
  if (n == 0 && s->priv == 0 && s->kind != Surface::kBackBuffer && s->kind != Surface::kDepth) delete s;
  return static_cast<ULONG>(n < 0 ? 0 : n);
}
HRESULT API TextureQI(Texture* t, REFIID, void** out) {
  ++t->refs;
  *out = t;
  return kOk;
}
HRESULT API TextureGetDevice(Texture* t, void** out);
DWORD API TextureSetPriority(Texture*, DWORD) { return 0; }
DWORD API TextureGetPriority(Texture*) { return 0; }
void API TexturePreLoad(Texture*) {}
DWORD API TextureGetType(Texture* t) { return t->cube ? kRtCube : kRtTexture; }
DWORD API TextureSetLOD(Texture*, DWORD) { return 0; }
DWORD API TextureGetLOD(Texture*) { return 0; }
DWORD API TextureGetLevelCount(Texture* t) { return t->res.levels(); }
HRESULT API TextureGetLevelDesc(Texture* t, UINT level, SurfaceDesc* d) {
  if (level >= t->res.levels()) return kInvalidCall;
  return SurfaceGetDesc(t->surfaces[level].get(), d);
}
HRESULT API TextureGetSurfaceLevel(Texture* t, UINT level, Surface** out) {
  if (level >= t->res.levels() || !out) return kInvalidCall;
  ++t->refs;
  *out = t->surfaces[level].get();
  return kOk;
}
HRESULT API TextureLockRect(Texture* t, UINT level, LockedRect* out, const RECT* r, DWORD flags) {
  if (level >= t->res.levels()) return kInvalidCall;
  return SurfaceLockRect(t->surfaces[level].get(), out, r, flags);
}
HRESULT API TextureUnlockRect(Texture* t, UINT level) {
  if (level >= t->res.levels()) return kInvalidCall;
  return SurfaceUnlockRect(t->surfaces[level].get());
}
HRESULT API TextureAddDirtyRect(Texture*, const RECT*) { return kOk; }
HRESULT API CubeGetLevelDesc(Texture* t, UINT level, SurfaceDesc* d) { return TextureGetLevelDesc(t, level, d); }
HRESULT API CubeGetSurface(Texture* t, DWORD face, UINT level, Surface** out) {
  if (face >= 6 || level >= t->res.levels() || !out) return kInvalidCall;
  ++t->refs;
  *out = t->surfaces[face * t->res.levels() + level].get();
  return kOk;
}
HRESULT API CubeLockRect(Texture* t, DWORD face, UINT level, LockedRect* out, const RECT* r, DWORD flags) {
  if (face >= 6 || level >= t->res.levels()) return kInvalidCall;
  return SurfaceLockRect(t->surfaces[face * t->res.levels() + level].get(), out, r, flags);
}
HRESULT API CubeUnlockRect(Texture* t, DWORD face, UINT level) {
  if (face >= 6 || level >= t->res.levels()) return kInvalidCall;
  return SurfaceUnlockRect(t->surfaces[face * t->res.levels() + level].get());
}
HRESULT API CubeAddDirtyRect(Texture*, DWORD, const RECT*) { return kOk; }

template <int I>
void SetResourceSlots(Vtable<I>& t) {
  t.Set(0, &TextureQI);
  t.Set(1, &AddRefOf);
  t.Set(2, &TextureRelease);
  t.Set(3, &TextureGetDevice);
  t.Set(7, &TextureSetPriority);
  t.Set(8, &TextureGetPriority);
  t.Set(9, &TexturePreLoad);
  t.Set(10, &TextureGetType);
  t.Set(11, &TextureSetLOD);
  t.Set(12, &TextureGetLOD);
  t.Set(13, &TextureGetLevelCount);
}
Vtable<kTexture>& TextureVtbl() {
  static Vtable<kTexture> v = [] {
    Vtable<kTexture> t;
    SetResourceSlots(t);
    t.Set(14, &TextureGetLevelDesc);
    t.Set(15, &TextureGetSurfaceLevel);
    t.Set(16, &TextureLockRect);
    t.Set(17, &TextureUnlockRect);
    t.Set(18, &TextureAddDirtyRect);
    return t;
  }();
  return v;
}
Vtable<kCube>& CubeVtbl() {
  static Vtable<kCube> v = [] {
    Vtable<kCube> t;
    SetResourceSlots(t);
    t.Set(14, &CubeGetLevelDesc);
    t.Set(15, &CubeGetSurface);
    t.Set(16, &CubeLockRect);
    t.Set(17, &CubeUnlockRect);
    t.Set(18, &CubeAddDirtyRect);
    return t;
  }();
  return v;
}
Texture* TextureOf(Unknown* base) {
  if (!base) return nullptr;
  if (base->vtbl == TextureVtbl().slots || base->vtbl == CubeVtbl().slots) return static_cast<Texture*>(base);
  return nullptr;
}

// --- Buffers ---
ULONG API BufferRelease(Buffer8* b) {
  const LONG n = --b->refs;
  if (n == 0 && b->priv == 0) delete b;
  return static_cast<ULONG>(n);
}

// Private references (see Unknown).
void Grab(Surface* s) {
  if (s->container)
    ++s->container->priv;
  else
    ++s->priv;
}
void Drop(Surface* s) {
  if (Texture* t = s->container) {
    if (--t->priv == 0 && t->refs <= 0) delete t;
  } else if (--s->priv == 0 && s->refs <= 0 && s->kind != Surface::kBackBuffer && s->kind != Surface::kDepth) {
    delete s;
  }
}
void Grab(Unknown* texture) { ++texture->priv; }
void Drop(Unknown* texture) {
  if (--texture->priv == 0 && texture->refs <= 0) delete TextureOf(texture);
}
void Grab(Buffer8* b) { ++b->priv; }
void Drop(Buffer8* b) {
  if (--b->priv == 0 && b->refs <= 0) delete b;
}
HRESULT API BufferQI(Buffer8* b, REFIID, void** out) {
  ++b->refs;
  *out = b;
  return kOk;
}
HRESULT API BufferGetDevice(Buffer8* b, void** out);
DWORD API BufferGetType(Buffer8* b) { return b->index ? kRtIndexBuffer : kRtVertexBuffer; }
HRESULT API BufferLock(Buffer8* b, UINT offset, UINT size, BYTE** out, DWORD flags) {
  void* p = b->res.Lock(offset, flags, size);
  if (!p || !out) return kInvalidCall;
  *out = static_cast<BYTE*>(p);
  return kOk;
}
HRESULT API BufferUnlock(Buffer8* b) {
  b->res.Unlock();
  return kOk;
}
HRESULT API VertexBufferGetDesc(Buffer8* b, VertexBufferDesc* d) {
  *d = {kFormatVertexData, kRtVertexBuffer, b->usage, b->pool, b->size, b->fvf};
  return kOk;
}
HRESULT API IndexBufferGetDesc(Buffer8* b, IndexBufferDesc* d) {
  *d = {b->format, kRtIndexBuffer, b->usage, b->pool, b->size};
  return kOk;
}
template <int I>
void SetBufferSlots(Vtable<I>& t) {
  t.Set(0, &BufferQI);
  t.Set(1, &AddRefOf);
  t.Set(2, &BufferRelease);
  t.Set(3, &BufferGetDevice);
  t.Set(7, &TextureSetPriority);
  t.Set(8, &TextureGetPriority);
  t.Set(9, &TexturePreLoad);
  t.Set(10, &BufferGetType);
  t.Set(11, &BufferLock);
  t.Set(12, &BufferUnlock);
}
Vtable<kVertexBuffer>& VertexBufferVtbl() {
  static Vtable<kVertexBuffer> v = [] {
    Vtable<kVertexBuffer> t;
    SetBufferSlots(t);
    t.Set(13, &VertexBufferGetDesc);
    return t;
  }();
  return v;
}
Vtable<kIndexBuffer>& IndexBufferVtbl() {
  static Vtable<kIndexBuffer> v = [] {
    Vtable<kIndexBuffer> t;
    SetBufferSlots(t);
    t.Set(13, &IndexBufferGetDesc);
    return t;
  }();
  return v;
}

HRESULT API SurfaceGetDevice(Surface* s, void** out) {
  ++s->device->refs;
  *out = s->device;
  return kOk;
}
HRESULT API TextureGetDevice(Texture* t, void** out) {
  ++t->device->refs;
  *out = t->device;
  return kOk;
}
HRESULT API BufferGetDevice(Buffer8* b, void** out) {
  ++b->device->refs;
  *out = b->device;
  return kOk;
}

// --- Device ---
DisplayMode DesktopMode() {
  DEVMODEW dm{};
  dm.dmSize = sizeof dm;
  EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
  return {dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency, 22};
}

HRESULT API DevQI(Device* d, REFIID, void** out) {
  static bool once = false;
  if (!once) Log("Device QueryInterface: returning the device");
  once = true;
  ++d->refs;
  *out = d;
  return kOk;
}
ULONG API DevRelease(Device* d) {
  const LONG n = --d->refs;
  if (n == 0) Log("device released (kept: resources may still refer to it)");
  return static_cast<ULONG>(n < 0 ? 0 : n);
}
HRESULT API DevTestCooperativeLevel(Device*) { return kOk; }
UINT API DevGetAvailableTextureMem(Device*) { return 512u << 20; }
HRESULT API DevGetDirect3D(Device* d, void** out) {
  ++d->d3d->refs;
  *out = d->d3d;
  return kOk;
}
HRESULT API DevGetDeviceCaps(Device*, void* caps) {
  std::memcpy(caps, kCaps, sizeof kCaps);
  return kOk;
}
HRESULT API DevGetDisplayMode(Device*, DisplayMode* m) {
  *m = DesktopMode();
  return kOk;
}
HRESULT API DevGetCreationParameters(Device* d, CreationParameters* p) {
  *p = {0, d->deviceType, d->window, d->behavior};
  return kOk;
}
// The hardware cursor, as DXVK does it: a Windows cursor made from the
// surface, shown in the client area while the game wants it. It is the
// window class's cursor too, so the WM_SETCURSOR the window gets on each
// mouse move keeps it instead of putting the class's arrow back.
void ApplyCursor(Device* d) {
  HCURSOR c = d->cursorShown ? d->cursor : nullptr;
  if (d->window) SetClassLongPtrW(d->window, GCLP_HCURSOR, reinterpret_cast<LONG_PTR>(c));
  POINT pt;
  RECT rc;
  if (d->window && GetCursorPos(&pt) && ScreenToClient(d->window, &pt) && GetClientRect(d->window, &rc) &&
      PtInRect(&rc, pt))
    SetCursor(c);
}
HRESULT API DevSetCursorProperties(Device* d, UINT hotX, UINT hotY, Surface* s) {
  if (!s || (s->format != 21 && s->format != 22)) {  // A8R8G8B8, X8R8G8B8
    Log("SetCursorProperties: format %lu not supported", s ? s->format : 0ul);
    return kInvalidCall;
  }
  LockedRect l{};
  if (SurfaceLockRect(s, &l, nullptr, 0x10) != kOk) return kInvalidCall;  // D3DLOCK_READONLY
  const int w = static_cast<int>(s->width), h = static_cast<int>(s->height);
  BITMAPV5HEADER bh{};
  bh.bV5Size = sizeof(bh);
  bh.bV5Width = w;
  bh.bV5Height = -h;
  bh.bV5Planes = 1;
  bh.bV5BitCount = 32;
  bh.bV5Compression = BI_BITFIELDS;
  bh.bV5RedMask = 0x00FF0000;
  bh.bV5GreenMask = 0x0000FF00;
  bh.bV5BlueMask = 0x000000FF;
  bh.bV5AlphaMask = 0xFF000000;
  std::vector<uint32_t> image(static_cast<size_t>(w) * h + 2);
  for (int y = 0; y < h; ++y) {
    const auto* src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(l.pBits) + y * l.Pitch);
    for (int x = 0; x < w; ++x) image[static_cast<size_t>(y) * w + x] = s->format == 22 ? (src[x] | 0xFF000000u) : src[x];
  }
  SurfaceUnlockRect(s);
  image[image.size() - 2] = hotX;
  image[image.size() - 1] = hotY;
  if (d->cursor && image == d->cursorImage) return kOk;
  void* bits = nullptr;
  HDC dc = GetDC(nullptr);
  HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bh), DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, dc);
  if (color && bits) std::memcpy(bits, image.data(), static_cast<size_t>(w) * h * 4);
  HBITMAP mask = CreateBitmap(w, h, 1, 1, nullptr);
  HCURSOR made = nullptr;
  if (color && mask) {
    ICONINFO ii{FALSE, hotX, hotY, mask, color};
    made = reinterpret_cast<HCURSOR>(CreateIconIndirect(&ii));
  }
  if (color) DeleteObject(color);
  if (mask) DeleteObject(mask);
  if (!made) {
    Log("SetCursorProperties: cursor not made (%lu)", GetLastError());
    return kInvalidCall;
  }
  HCURSOR old = d->cursor;
  d->cursor = made;
  d->cursorImage = std::move(image);
  ApplyCursor(d);
  if (old) DestroyCursor(old);
  return kOk;
}
void API DevSetCursorPosition(Device*, int x, int y, DWORD) { SetCursorPos(x, y); }
BOOL API DevShowCursor(Device* d, BOOL show) {
  const BOOL was = d->cursorShown;
  d->cursorShown = show != FALSE;
  ApplyCursor(d);
  return was;
}
void ApplyGamma(Device* d);
void ResetViewport(Device* d) {
  d->viewport = {0, 0, d->tracker->TargetWidth(), d->tracker->TargetHeight(), 0, 1};
}
// Vsync for these present parameters: interval ONE, or DEFAULT full screen.
bool VsyncOf(const PresentParameters* pp) {
  const UINT interval = pp->FullScreen_PresentationInterval;
  return interval == 1 || (interval == 0 && !pp->Windowed);
}

HRESULT API DevReset(Device* d, PresentParameters* pp) {
  const bool same = pp->BackBufferWidth == d->pp.BackBufferWidth && pp->BackBufferHeight == d->pp.BackBufferHeight &&
                    pp->BackBufferFormat == d->pp.BackBufferFormat;
  Log("Reset %ux%u (was %ux%u)", pp->BackBufferWidth, pp->BackBufferHeight, d->pp.BackBufferWidth,
      d->pp.BackBufferHeight);
  if (d->frameBegun) {  // a frame drawn since the last Present: finish it
    d->tracker->EndFrame();
    d->frameBegun = false;
  }
  d->frameFailed = false;
  if (!same) {
    const uint32_t format = pp->BackBufferFormat == 21 ? kFormatA8R8G8B8 : kFormatX8R8G8B8;
    if (!d->tracker->ResizeTargets(pp->BackBufferWidth, pp->BackBufferHeight, format)) {
      Log("Reset: %s", d->tracker->lastError().c_str());
      return kInvalidCall;
    }
    d->backBuffer.width = d->depth.width = pp->BackBufferWidth;
    d->backBuffer.height = d->depth.height = pp->BackBufferHeight;
    d->backBuffer.format = pp->BackBufferFormat;
  }
  if (VsyncOf(pp) != VsyncOf(&d->pp)) {  // the options screen's VSync: a swap chain with the other present mode
    d->ctx.RequestVsync(VsyncOf(pp));
    Log("Reset: vsync %d", VsyncOf(pp));
  }
  const DWORD depthFormat = d->depth.format;
  d->pp = *pp;
  d->depth.format = pp->AutoDepthStencilFormat ? pp->AutoDepthStencilFormat : depthFormat;
  // As Direct3D does: the back buffer and the auto depth surface bound, the
  // viewport the whole back buffer.
  Hold(d->renderTarget, &d->backBuffer);
  Hold(d->depthTarget, pp->EnableAutoDepthStencil ? &d->depth : nullptr);
  d->tracker->SetRenderTarget(nullptr, pp->EnableAutoDepthStencil != FALSE);
  ResetViewport(d);
  ApplyGamma(d);  // windowed or not may have changed
  return kOk;
}
#if defined(__ANDROID__) || defined(T3R_IOS)
// The touch controls, over the finished frame (screen pixels to the back buffer's).
void DrawOverlay(Device* d) {
  static std::vector<t3r::win32::OverlayVertex> in(24000);
  const size_t n = t3r::win32::Overlay(in.data(), in.size()) / 3 * 3;
  if (!n) return;
  int sw = 0, sh = 0;
  t3r::win32::ScreenSize(&sw, &sh);
  if (sw <= 0 || sh <= 0) return;
  const float kx = static_cast<float>(d->tracker->TargetWidth()) / static_cast<float>(sw);
  const float ky = static_cast<float>(d->tracker->TargetHeight()) / static_cast<float>(sh);
  struct V {
    float x, y, z, rhw;
    uint32_t color;
  };
  static std::vector<V> out;
  out.resize(n);
  for (size_t i = 0; i < n; ++i) out[i] = {in[i].x * kx, in[i].y * ky, 0.f, 1.f, in[i].color};
  d->tracker->DrawOverlay(out.data(), static_cast<uint32_t>(n / 3));
}
#endif

HRESULT API DevPresent(Device* d, const RECT*, const RECT*, HWND, const void*) {
  if (d->EnsureFrame()) {
#if defined(__ANDROID__) || defined(T3R_IOS)
    DrawOverlay(d);
#endif
    d->tracker->EndFrame();
    d->frameBegun = false;
  }
  d->frameFailed = false;
  RECT rc{};
  GetClientRect(d->window, &rc);
  const uint32_t w = static_cast<uint32_t>(rc.right - rc.left), h = static_cast<uint32_t>(rc.bottom - rc.top);
  if (w && h) d->tracker->Resize(w, h);
#ifdef __ANDROID__
  // The app went to the background (its window is destroyed) or came back:
  // the surface goes or is made again, between frames, before the app's
  // side carries on (SetNativeWindow waits for DrawingTo).
  if (void* now = t3r::win32::NativeWindow(); now != d->nativeWindow) {
    if (d->nativeWindow) d->tracker->SetSurface(false);
    if (now) d->tracker->SetSurface(true);
    d->tracker->Finish();
    d->nativeWindow = now;
    t3r::win32::DrawingTo(now);
  }
  if (!d->nativeWindow) Sleep(16);  // nothing shown: not faster than the screen would be
#elif defined(T3R_WIN32_COMPAT)
  if (t3r::win32::g_desktop.presented) t3r::win32::g_desktop.presented();
  if (t3r::win32::g_desktop.hidden && t3r::win32::g_desktop.hidden()) {
    d->tracker->Finish();
    t3r::win32::g_desktop.waitShown();
  }
#endif
  if (++d->presents == 1 || d->presents % 600 == 0) {
    const Tracker::Stats& s = d->tracker->stats();
    Log("present %u: draws %u, skipped %u, pipelines %u, fixed shaders %u, unsupported ops %u, table-fog draws %u",
        d->presents, s.draws, s.skipped, s.pipelines, s.fixedShaders, s.unsupportedOps, s.tableFog);
    if (!d->tracker->lastError().empty()) Log("  tracker: %s", d->tracker->lastError().c_str());
  }
  return kOk;
}
HRESULT API DevGetBackBuffer(Device* d, UINT, DWORD, Surface** out) {
  ++d->backBuffer.refs;
  *out = &d->backBuffer;
  return kOk;
}
HRESULT API DevGetRasterStatus(Device*, DWORD* s) {
  s[0] = FALSE;
  s[1] = 0;
  return kOk;
}
// The gamma ramp, as DXVK applies it: only in fullscreen (a windowed
// device keeps it but shows the identity), and a call is ignored when all
// three channels are invalid (not rising, or a step of half the range).
bool ValidRamp(const uint16_t* r) {
  if (r[0] >= r[255]) return false;
  for (int i = 1; i < 256; ++i)
    if (r[i] < r[i - 1] || r[i] - r[i - 1] >= 32767) return false;
  return true;
}
void ApplyGamma(Device* d) {
  if (!d->tracker) return;
  uint16_t identity[3 * 256];
  for (uint32_t i = 0; i < 3 * 256; ++i) identity[i] = static_cast<uint16_t>((i % 256) * 257);
  d->tracker->SetGammaRamp(d->pp.Windowed ? identity : d->gamma);
}
void API DevSetGammaRamp(Device* d, DWORD, const uint16_t* ramp) {
  if (!ValidRamp(ramp) && !ValidRamp(ramp + 256) && !ValidRamp(ramp + 512)) return;
  std::memcpy(d->gamma, ramp, sizeof d->gamma);
  ApplyGamma(d);
  static int logged = 0;
  if (logged++ < 8)
    Log("SetGammaRamp: red %u %u %u %u, green %u, blue %u (%s)", ramp[0], ramp[64], ramp[128], ramp[255], ramp[256 + 128],
        ramp[512 + 128], d->tracker && d->tracker->GammaActive() ? "applied" : "not applied");
}
void API DevGetGammaRamp(Device* d, uint16_t* ramp) { std::memcpy(ramp, d->gamma, sizeof d->gamma); }

Texture* NewTexture(Device* d, bool cube, UINT w, UINT h, UINT levels, DWORD usage, DWORD format, DWORD pool) {
  auto t = std::make_unique<Texture>();
  t->vtbl = cube ? CubeVtbl().slots : TextureVtbl().slots;
  t->device = d;
  t->cube = cube;
  t->format = format;
  t->usage = usage;
  t->pool = pool;
  const bool ok = (usage & kUsageRenderTarget) && !cube
                      ? t->res.CreateRenderTarget(&d->ctx, format, w, h)
                      : t->res.Create(&d->ctx, format, w, h, levels, cube);
  if (!ok) {
    Log("Create%sTexture %ux%u levels %u usage %lu format %lu: not supported", cube ? "Cube" : "", w, h, levels,
        usage, format);
    return nullptr;
  }
  const UINT faces = cube ? 6 : 1;
  for (UINT f = 0; f < faces; ++f)
    for (UINT l = 0; l < t->res.levels(); ++l) {
      auto s = std::make_unique<Surface>();
      InitSurface(s.get(), Surface::kLevel, d, t->res.width(l), t->res.height(l), format, usage, pool);
      s->container = t.get();
      s->face = f;
      s->level = l;
      t->surfaces.push_back(std::move(s));
    }
  return t.release();
}
HRESULT API DevCreateTexture(Device* d, UINT w, UINT h, UINT levels, DWORD usage, DWORD format, DWORD pool,
                             Texture** out) {
  Texture* t = NewTexture(d, false, w, h, levels, usage, format, pool);
  if (!t) return kInvalidCall;
  *out = t;
  return kOk;
}
HRESULT API DevCreateCubeTexture(Device* d, UINT edge, UINT levels, DWORD usage, DWORD format, DWORD pool,
                                 Texture** out) {
  Texture* t = NewTexture(d, true, edge, edge, levels, usage, format, pool);
  if (!t) return kInvalidCall;
  *out = t;
  return kOk;
}
Buffer8* NewBuffer(Device* d, bool index, UINT length, DWORD usage, DWORD format, DWORD pool, DWORD fvf) {
  auto b = std::make_unique<Buffer8>();
  b->vtbl = index ? IndexBufferVtbl().slots : VertexBufferVtbl().slots;
  b->device = d;
  b->index = index;
  b->format = format;
  b->usage = usage;
  b->pool = pool;
  b->fvf = fvf;
  b->size = length;
  if (!b->res.Create(&d->ctx, length, index ? format : 0)) return nullptr;
  return b.release();
}
HRESULT API DevCreateVertexBuffer(Device* d, UINT length, DWORD usage, DWORD fvf, DWORD pool, Buffer8** out) {
  Buffer8* b = NewBuffer(d, false, length, usage, 0, pool, fvf);
  if (!b) return kInvalidCall;
  *out = b;
  return kOk;
}
HRESULT API DevCreateIndexBuffer(Device* d, UINT length, DWORD usage, DWORD format, DWORD pool, Buffer8** out) {
  Buffer8* b = NewBuffer(d, true, length, usage, format, pool, 0);
  if (!b) return kInvalidCall;
  *out = b;
  return kOk;
}
HRESULT API DevCreateRenderTarget(Device* d, UINT w, UINT h, DWORD format, DWORD, BOOL, Surface** out) {
  auto s = std::make_unique<Surface>();
  InitSurface(s.get(), Surface::kTarget, d, w, h, format, kUsageRenderTarget, kPoolDefault);
  s->target = std::make_unique<TextureResource>();
  if (!s->target->CreateRenderTarget(&d->ctx, format, w, h)) {
    Log("CreateRenderTarget %ux%u format %lu: not supported", w, h, format);
    return kInvalidCall;
  }
  s->memory.assign(static_cast<size_t>(s->Pitch()) * s->Rows(), 0);
  *out = s.release();
  return kOk;
}
HRESULT API DevCreateImageSurface(Device* d, UINT w, UINT h, DWORD format, Surface** out) {
  auto s = std::make_unique<Surface>();
  InitSurface(s.get(), Surface::kImage, d, w, h, format, 0, kPoolSystem);
  s->memory.assign(static_cast<size_t>(s->Pitch()) * s->Rows(), 0);
  *out = s.release();
  return kOk;
}
TextureResource* TargetOf(Surface* s) {
  if (!s || s->kind == Surface::kBackBuffer) return nullptr;
  if (s->kind == Surface::kTarget) return s->target.get();
  if (s->kind == Surface::kLevel && s->container->res.renderTarget()) return &s->container->res;
  return nullptr;
}
bool GpuBacked(const Surface* s) {
  return s->kind == Surface::kBackBuffer || s->kind == Surface::kTarget ||
         (s->kind == Surface::kLevel && s->container->res.renderTarget());
}
bool ReadBack(Surface* s) {
  return s->device->tracker->ReadTarget(TargetOf(s), s->memory.data(), s->Pitch());
}
// Rectangles of texels (or 4x4 blocks) between two mapped surfaces.
void CopyTexels(const Surface* src, const uint8_t* from, uint32_t fromPitch, uint8_t* to, uint32_t toPitch,
                const RECT* rects, UINT count, const POINT* points) {
  const RECT whole{0, 0, static_cast<LONG>(src->width), static_cast<LONG>(src->height)};
  const bool dxt = src->format == kFormatDXT1 || src->format == kFormatDXT3 || src->format == kFormatDXT5;
  const uint32_t unit = dxt ? (src->format == kFormatDXT1 ? 8 : 16) : 4, block = dxt ? 4 : 1;
  for (UINT i = 0; i < (count ? count : 1); ++i) {
    const RECT r = count ? rects[i] : whole;
    const POINT p = points ? points[i] : POINT{r.left, r.top};
    const uint32_t rows = (r.bottom - r.top + block - 1) / block, bytes = (r.right - r.left + block - 1) / block * unit;
    for (uint32_t y = 0; y < rows; ++y)
      std::memcpy(to + (p.y / block + y) * toPitch + p.x / block * unit,
                  from + (r.top / block + y) * fromPitch + r.left / block * unit, bytes);
  }
}
HRESULT API DevCopyRects(Device* d, Surface* src, const RECT* rects, UINT count, Surface* dst, const POINT* points) {
  if (!src || !dst) return kInvalidCall;
  const bool srcGpu = GpuBacked(src), dstGpu = GpuBacked(dst);
  const bool depth = src->kind == Surface::kDepth || dst->kind == Surface::kDepth;
  if (src->format != dst->format || depth || (!srcGpu && dstGpu)) {
    Log("CopyRects kind %d -> %d, format %lu -> %lu: not handled", src->kind, dst->kind, src->format, dst->format);
    return kOk;
  }
  if (srcGpu && dstGpu) {  // on the GPU, in order with the drawing
    const RECT whole{0, 0, static_cast<LONG>(src->width), static_cast<LONG>(src->height)};
    for (UINT i = 0; i < (count ? count : 1); ++i) {
      const RECT r = count ? rects[i] : whole;
      const POINT p = points ? points[i] : POINT{r.left, r.top};
      const int32_t area[4] = {r.left, r.top, r.right, r.bottom};
      if (!d->tracker->CopyTarget(TargetOf(src), area, TargetOf(dst), p.x, p.y))
        Log("CopyRects: %s", d->tracker->lastError().c_str());
    }
    return kOk;
  }
  LockedRect to;
  if (srcGpu) {  // read back, then copy on the CPU
    std::vector<uint8_t> pixels(size_t{src->width} * src->height * 4);
    if (!d->tracker->ReadTarget(TargetOf(src), pixels.data(), src->width * 4)) {
      Log("CopyRects: %s", d->tracker->lastError().c_str());
      return kInvalidCall;
    }
    if (SurfaceLockRect(dst, &to, nullptr, 0) != kOk) return kInvalidCall;
    CopyTexels(src, pixels.data(), src->width * 4, static_cast<uint8_t*>(to.pBits), to.Pitch, rects, count, points);
    SurfaceUnlockRect(dst);
    return kOk;
  }
  LockedRect from;
  if (SurfaceLockRect(src, &from, nullptr, 0x10) != kOk) return kInvalidCall;
  if (SurfaceLockRect(dst, &to, nullptr, 0) != kOk) {
    SurfaceUnlockRect(src);
    return kInvalidCall;
  }
  CopyTexels(src, static_cast<const uint8_t*>(from.pBits), from.Pitch, static_cast<uint8_t*>(to.pBits), to.Pitch,
             rects, count, points);
  SurfaceUnlockRect(src);
  SurfaceUnlockRect(dst);
  return kOk;
}

HRESULT API DevSetRenderTarget(Device* d, Surface* color, Surface* depth) {
  if (color) {
    if (color->kind != Surface::kBackBuffer && !TargetOf(color)) {
      Log("SetRenderTarget: surface kind %d is not a render target", color->kind);
      return kInvalidCall;
    }
    Hold(d->renderTarget, color);
  }
  Hold(d->depthTarget, depth);
  d->tracker->SetRenderTarget(TargetOf(d->renderTarget), depth != nullptr);
  ResetViewport(d);
  return kOk;
}
HRESULT API DevGetRenderTarget(Device* d, Surface** out) {
  SurfaceAddRef(d->renderTarget);
  *out = d->renderTarget;
  return kOk;
}
HRESULT API DevGetDepthStencilSurface(Device* d, Surface** out) {
  if (!d->depthTarget) return kNotFound;
  SurfaceAddRef(d->depthTarget);
  *out = d->depthTarget;
  return kOk;
}
HRESULT API DevBeginScene(Device* d) {
  d->EnsureFrame();
  return kOk;
}
HRESULT API DevEndScene(Device*) { return kOk; }
HRESULT API DevClear(Device* d, DWORD count, const LONG* rects, DWORD flags, DWORD color, float z, DWORD stencil) {
  if (!d->EnsureFrame()) return kOk;
  if (!count || !rects) {
    d->tracker->Clear(flags, color, z, stencil);
  } else {
    for (DWORD i = 0; i < count; ++i) {
      const int32_t r[4] = {rects[i * 4], rects[i * 4 + 1], rects[i * 4 + 2], rects[i * 4 + 3]};
      d->tracker->Clear(flags, color, z, stencil, r);
    }
  }
  return kOk;
}
HRESULT API DevSetTransform(Device* d, DWORD type, const float* m) {
  d->tracker->SetTransform(type, m);
  return kOk;
}
HRESULT API DevGetTransform(Device* d, DWORD type, float* m) {
  d->tracker->GetTransform(type, m);
  return kOk;
}
HRESULT API DevSetViewport(Device* d, const Viewport8* v) {
  d->viewport = *v;
  d->tracker->SetViewport(v->X, v->Y, v->Width, v->Height, v->MinZ, v->MaxZ);
  return kOk;
}
HRESULT API DevGetViewport(Device* d, Viewport8* v) {
  *v = d->viewport;
  return kOk;
}
HRESULT API DevSetMaterial(Device* d, const void* m) {
  std::memcpy(d->material, m, sizeof d->material);
  return kOk;
}
HRESULT API DevGetMaterial(Device* d, void* m) {
  std::memcpy(m, d->material, sizeof d->material);
  return kOk;
}
HRESULT API DevAcceptTwo(Device*, DWORD, DWORD) { return kOk; }  // lights, clip planes: unused
HRESULT API DevAcceptOne(Device*, DWORD) { return kOk; }
HRESULT API DevSetRenderState(Device* d, DWORD state, DWORD value) {
  d->tracker->SetRenderState(state, value);
  return kOk;
}
HRESULT API DevGetRenderState(Device* d, DWORD state, DWORD* value) {
  *value = d->tracker->GetRenderState(state);
  return kOk;
}
HRESULT API DevGetTexture(Device* d, DWORD stage, Unknown** out) {
  if (stage >= 4) return kInvalidCall;
  *out = d->textures[stage];
  if (*out) ++(*out)->refs;
  return kOk;
}
HRESULT API DevSetTexture(Device* d, DWORD stage, Unknown* tex) {
  if (stage >= 4) return kOk;
  Texture* t = TextureOf(tex);
  if (tex && !t) return kInvalidCall;
  Hold(d->textures[stage], tex);
  d->tracker->SetTexture(stage, t ? &t->res : nullptr);
  return kOk;
}
HRESULT API DevGetTextureStageState(Device*, DWORD, DWORD, DWORD* value) {
  *value = 0;  // the tracker keeps them write-only; the game never reads them
  return kOk;
}
HRESULT API DevSetTextureStageState(Device* d, DWORD stage, DWORD type, DWORD value) {
  d->tracker->SetTextureStageState(stage, type, value);
  return kOk;
}
HRESULT API DevValidateDevice(Device*, DWORD* passes) {
  *passes = 1;
  return kOk;
}
HRESULT API DevDrawPrimitive(Device* d, DWORD type, UINT start, UINT count) {
  if (d->EnsureFrame()) d->tracker->Draw(type, start, count);
  return kOk;
}
HRESULT API DevDrawIndexedPrimitive(Device* d, DWORD type, UINT minIndex, UINT vertices, UINT start, UINT count) {
  if (d->EnsureFrame()) d->tracker->DrawIndexed(type, minIndex, vertices, start, count);
  return kOk;
}
HRESULT API DevDrawPrimitiveUP(Device* d, DWORD type, UINT count, const void* data, UINT stride) {
  if (d->EnsureFrame()) d->tracker->DrawUP(type, count, data, stride);
  Hold(d->stream, static_cast<Buffer8*>(nullptr));
  d->streamStride = 0;
  return kOk;
}
HRESULT API DevCreateVertexShader(Device* d, const uint32_t* decl, const uint32_t* function, DWORD* handle, DWORD) {
  if (!function) {
    Log("CreateVertexShader without a function (fixed function with a declaration): not handled");
    d->declOnlyShaders.push_back(0);
    *handle = (static_cast<DWORD>(0x8000 + d->declOnlyShaders.size()) << 1) | 1;
    return kOk;
  }
  size_t words = 1;
  while (function[words - 1] != 0x0000FFFFu) ++words;
  const uint32_t h = d->tracker->CreateVertexShader(decl, function, words);
  if (!h) {
    Log("CreateVertexShader: %s", d->tracker->lastError().c_str());
    return kInvalidCall;
  }
  *handle = (h << 1) | 1;  // odd: never an FVF
  return kOk;
}
HRESULT API DevSetVertexShader(Device* d, DWORD handle) {
  d->vertexShader = handle;
  if (handle & 1) d->tracker->SetVertexShader((handle >> 1) < 0x8000 ? handle >> 1 : 0);
  else d->tracker->SetFVF(handle);
  return kOk;
}
HRESULT API DevGetVertexShader(Device* d, DWORD* handle) {
  *handle = d->vertexShader;
  return kOk;
}
HRESULT API DevSetVertexShaderConstant(Device* d, DWORD reg, const void* data, DWORD count) {
  if (reg + count > 96) {
    static bool once = false;
    if (!once) Log("vertex constants past c95 (c%lu + %lu): dropped", reg, count);
    once = true;
  }
  d->tracker->SetVertexShaderConstants(reg, data, count);
  return kOk;
}
HRESULT API DevSetStreamSource(Device* d, UINT n, Buffer8* vb, UINT stride) {
  if (n != 0) {
    Log("SetStreamSource on stream %u: ignored", n);
    return kOk;
  }
  Hold(d->stream, vb);
  d->streamStride = stride;
  d->tracker->SetStreamSource(vb ? &vb->res : nullptr, stride);
  return kOk;
}
HRESULT API DevGetStreamSource(Device* d, UINT n, Buffer8** out, UINT* stride) {
  *out = n == 0 ? d->stream : nullptr;
  if (*out) ++(*out)->refs;
  *stride = n == 0 ? d->streamStride : 0;
  return kOk;
}
HRESULT API DevSetIndices(Device* d, Buffer8* ib, UINT base) {
  Hold(d->indices, ib);
  d->baseVertex = base;
  d->tracker->SetIndices(ib ? &ib->res : nullptr, base);
  return kOk;
}
HRESULT API DevGetIndices(Device* d, Buffer8** out, UINT* base) {
  *out = d->indices;
  if (*out) ++(*out)->refs;
  *base = d->baseVertex;
  return kOk;
}
HRESULT API DevCreatePixelShader(Device* d, const uint32_t* function, DWORD* handle) {
  size_t words = 1;
  while (function[words - 1] != 0x0000FFFFu) ++words;
  const uint32_t h = d->tracker->CreatePixelShader(function, words);
  if (!h) {
    Log("CreatePixelShader: %s", d->tracker->lastError().c_str());
    return kInvalidCall;
  }
  *handle = h;
  return kOk;
}
HRESULT API DevSetPixelShader(Device* d, DWORD handle) {
  d->pixelShader = handle;
  d->tracker->SetPixelShader(handle);
  return kOk;
}
HRESULT API DevGetPixelShader(Device* d, DWORD* handle) {
  *handle = d->pixelShader;
  return kOk;
}
HRESULT API DevDeleteShader(Device*, DWORD) { return kOk; }  // kept: handles stay valid
HRESULT API DevSetPixelShaderConstant(Device* d, DWORD reg, const void* data, DWORD count) {
  d->tracker->SetPixelShaderConstants(reg, data, count);
  return kOk;
}

Vtable<kDevice>& DeviceVtbl() {
  static Vtable<kDevice> v = [] {
    Vtable<kDevice> t;
    t.Set(0, &DevQI);
    t.Set(1, &AddRefOf);
    t.Set(2, &DevRelease);
    t.Set(3, &DevTestCooperativeLevel);
    t.Set(4, &DevGetAvailableTextureMem);
    t.Set(6, &DevGetDirect3D);
    t.Set(7, &DevGetDeviceCaps);
    t.Set(8, &DevGetDisplayMode);
    t.Set(9, &DevGetCreationParameters);
    t.Set(10, &DevSetCursorProperties);
    t.Set(11, &DevSetCursorPosition);
    t.Set(12, &DevShowCursor);
    t.Set(14, &DevReset);
    t.Set(15, &DevPresent);
    t.Set(16, &DevGetBackBuffer);
    t.Set(17, &DevGetRasterStatus);
    t.Set(18, &DevSetGammaRamp);
    t.Set(19, &DevGetGammaRamp);
    t.Set(20, &DevCreateTexture);
    t.Set(22, &DevCreateCubeTexture);
    t.Set(23, &DevCreateVertexBuffer);
    t.Set(24, &DevCreateIndexBuffer);
    t.Set(25, &DevCreateRenderTarget);
    t.Set(27, &DevCreateImageSurface);
    t.Set(28, &DevCopyRects);
    t.Set(31, &DevSetRenderTarget);
    t.Set(32, &DevGetRenderTarget);
    t.Set(33, &DevGetDepthStencilSurface);
    t.Set(34, &DevBeginScene);
    t.Set(35, &DevEndScene);
    t.Set(36, &DevClear);
    t.Set(37, &DevSetTransform);
    t.Set(38, &DevGetTransform);
    t.Set(40, &DevSetViewport);
    t.Set(41, &DevGetViewport);
    t.Set(42, &DevSetMaterial);
    t.Set(43, &DevGetMaterial);
    for (int s : {44, 46, 48}) t.Set(s, &DevAcceptTwo);  // SetLight, LightEnable, SetClipPlane
    t.Set(50, &DevSetRenderState);
    t.Set(51, &DevGetRenderState);
    t.Set(58, &DevAcceptOne);  // SetClipStatus
    t.Set(60, &DevGetTexture);
    t.Set(61, &DevSetTexture);
    t.Set(62, &DevGetTextureStageState);
    t.Set(63, &DevSetTextureStageState);
    t.Set(64, &DevValidateDevice);
    t.Set(70, &DevDrawPrimitive);
    t.Set(71, &DevDrawIndexedPrimitive);
    t.Set(72, &DevDrawPrimitiveUP);
    t.Set(75, &DevCreateVertexShader);
    t.Set(76, &DevSetVertexShader);
    t.Set(77, &DevGetVertexShader);
    t.Set(78, &DevDeleteShader);
    t.Set(79, &DevSetVertexShaderConstant);
    t.Set(83, &DevSetStreamSource);
    t.Set(84, &DevGetStreamSource);
    t.Set(85, &DevSetIndices);
    t.Set(86, &DevGetIndices);
    t.Set(87, &DevCreatePixelShader);
    t.Set(88, &DevSetPixelShader);
    t.Set(89, &DevGetPixelShader);
    t.Set(90, &DevDeleteShader);
    t.Set(91, &DevSetPixelShaderConstant);
    return t;
  }();
  return v;
}

// --- IDirect3D8 ---
HRESULT API D3DQI(D3D8* d, REFIID, void** out) {
  ++d->refs;
  *out = d;
  return kOk;
}
ULONG API D3DRelease(D3D8* d) {
  const LONG n = --d->refs;
  return static_cast<ULONG>(n < 0 ? 0 : n);  // kept alive: devices point to it
}
UINT API D3DGetAdapterCount(D3D8*) { return 1; }
HRESULT API D3DGetAdapterIdentifier(D3D8*, UINT adapter, DWORD, AdapterIdentifier* id) {
  if (adapter != 0) return kInvalidCall;
  std::memset(id, 0, sizeof *id);
  std::strcpy(id->Driver, "t3r_vulkan");
  std::strcpy(id->Description, "ThiefReshadowed Vulkan");
  // DXVK reports the GPU's PCI ids; the game reads them, so the RTX 3090's
  // (captured) stand in until the adapter is queried from Vulkan.
  id->DriverVersion.QuadPart = 0x7FFFFFFFFFFFFFFFll;
  id->VendorId = 0x10DE;
  id->DeviceId = 0x2204;
  id->WHQLLevel = 0;
  return kOk;
}
// The 32-bit desktop modes, listed once: EnumDisplaySettings is slow, and
// the game asks for the count and each mode in turn (N^2 otherwise: half a
// minute on a monitor with a few hundred modes).
const std::vector<DisplayMode>& Modes() {
  static const std::vector<DisplayMode> modes = [] {
    std::vector<DisplayMode> list;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
      if (dm.dmBitsPerPel == 32) list.push_back({dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency, 22});
    return list;
  }();
  return modes;
}
UINT API D3DGetAdapterModeCount(D3D8*, UINT adapter) {
  return adapter == 0 ? static_cast<UINT>(Modes().size()) : 0;
}
HRESULT API D3DEnumAdapterModes(D3D8*, UINT adapter, UINT mode, DisplayMode* out) {
  const std::vector<DisplayMode>& modes = Modes();
  if (adapter != 0 || mode >= modes.size()) return kInvalidCall;
  *out = modes[mode];
  return kOk;
}
HRESULT API D3DGetAdapterDisplayMode(D3D8*, UINT adapter, DisplayMode* out) {
  if (adapter != 0) return kInvalidCall;
  *out = DesktopMode();
  return kOk;
}
HRESULT API D3DCheckDeviceType(D3D8*, UINT adapter, DWORD, DWORD, DWORD, BOOL) {
  return adapter == 0 ? kOk : kInvalidCall;
}
HRESULT API D3DCheckDeviceFormat(D3D8*, UINT adapter, DWORD, DWORD, DWORD usage, DWORD rtype, DWORD format) {
  return adapter == 0 ? CheckFormat(usage, rtype, format) : kInvalidCall;
}
HRESULT API D3DCheckDeviceMultiSampleType(D3D8*, UINT, DWORD, DWORD, BOOL, DWORD type) {
  return type == 0 ? kOk : kNotAvailable;  // no MSAA yet
}
HRESULT API D3DCheckDepthStencilMatch(D3D8*, UINT, DWORD, DWORD, DWORD, DWORD) { return kOk; }
HRESULT API D3DGetDeviceCaps(D3D8*, UINT, DWORD, void* caps) {
  std::memcpy(caps, kCaps, sizeof kCaps);
  return kOk;
}
HMONITOR API D3DGetAdapterMonitor(D3D8*, UINT) {
  return MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
}
HRESULT API D3DCreateDevice(D3D8* d3d, UINT adapter, DWORD type, HWND focus, DWORD behavior, PresentParameters* pp,
                            Device** out) {
  if (adapter != 0 || !pp || !out) return kInvalidCall;
  HWND wnd = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
  RECT rc{};
  GetClientRect(wnd, &rc);
  UINT cw = static_cast<UINT>(rc.right - rc.left), ch = static_cast<UINT>(rc.bottom - rc.top);
  if (!pp->BackBufferWidth) pp->BackBufferWidth = cw ? cw : 640;
  if (!pp->BackBufferHeight) pp->BackBufferHeight = ch ? ch : 480;
  if (!pp->BackBufferFormat) pp->BackBufferFormat = 22;
  Log("CreateDevice %ux%u format %lu windowed %d depth %d/%lu interval %08X window %ux%u", pp->BackBufferWidth,
      pp->BackBufferHeight, pp->BackBufferFormat, pp->Windowed, pp->EnableAutoDepthStencil,
      pp->AutoDepthStencilFormat, pp->FullScreen_PresentationInterval, cw, ch);

  auto d = std::make_unique<Device>();
  d->vtbl = DeviceVtbl().slots;
  d->d3d = d3d;
  ++d3d->refs;
  d->window = wnd;
  d->behavior = behavior;
  d->deviceType = type;
  d->pp = *pp;
  Config config;
#ifdef __ANDROID__
  // Every window is drawn to the app's one native window (compat layer).
  config.surfaceExtensions = {VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
  config.createSurface = [](VkInstance instance, VkSurfaceKHR* surface) {
    auto create =
        reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(InstanceProc(instance, "vkCreateAndroidSurfaceKHR"));
    auto* window = static_cast<ANativeWindow*>(t3r::win32::WaitNativeWindow());
    if (!create || !window) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    ci.window = window;
    return create(instance, &ci, nullptr, surface);
  };
#elif defined(T3R_WIN32_COMPAT)
  // The desktop app's window (src/desktop/game.cpp).
  uint32_t extensions = 0;
  if (const char* const* names = t3r::win32::g_desktop.surfaceExtensions(&extensions))
    config.surfaceExtensions.assign(names, names + extensions);
  config.createSurface = [](VkInstance instance, VkSurfaceKHR* surface) {
    return static_cast<VkResult>(t3r::win32::g_desktop.createSurface(instance, surface));
  };
#else
  config.surfaceExtensions = {VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
  config.createSurface = [wnd](VkInstance instance, VkSurfaceKHR* surface) {
    auto create =
        reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(InstanceProc(instance, "vkCreateWin32SurfaceKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = wnd;
    return create(instance, &ci, nullptr, surface);
  };
#endif
  config.width = cw ? cw : pp->BackBufferWidth;
  config.height = ch ? ch : pp->BackBufferHeight;
  config.vsync = VsyncOf(pp);
  std::string error;
  d->ctx.RequestHdr(g_hdr.on);  // the first swap chain is already of the right kind
  if (!d->ctx.Init(config, &error)) {
    Log("CreateDevice: Vulkan: %s", error.c_str());
    return kNotAvailable;
  }
  Log("Vulkan device: %s, swap chain %ux%u, present pacing %d, vsync %d", d->ctx.properties().deviceName, d->ctx.extent().width,
      d->ctx.extent().height, d->ctx.presentPacing(), config.vsync);
  for (uint32_t i = 0; i < 3 * 256; ++i) d->gamma[i] = static_cast<uint16_t>((i % 256) * 257);  // identity
  d->tracker = std::make_unique<Tracker>(&d->ctx);
#ifdef __ANDROID__
  d->nativeWindow = t3r::win32::NativeWindow();
  t3r::win32::DrawingTo(d->nativeWindow);
#endif
  const uint32_t format = pp->BackBufferFormat == 21 ? kFormatA8R8G8B8 : kFormatX8R8G8B8;
  if (!d->tracker->Init(&error, pp->BackBufferWidth, pp->BackBufferHeight, format)) {
    Log("CreateDevice: tracker: %s", error.c_str());
    return kNotAvailable;
  }
  d->tracker->SetHdr(g_hdr.whiteNits, g_hdr.blackLevel);
  g_current = d.get();
  Log("HDR: %s, display %s", g_hdr.on ? "on" : "off", d->ctx.hdrAvailable() ? "has HDR10" : "without HDR10");
  InitSurface(&d->backBuffer, Surface::kBackBuffer, d.get(), pp->BackBufferWidth, pp->BackBufferHeight,
              pp->BackBufferFormat, kUsageRenderTarget, kPoolDefault);
  InitSurface(&d->depth, Surface::kDepth, d.get(), pp->BackBufferWidth, pp->BackBufferHeight,
              pp->AutoDepthStencilFormat ? pp->AutoDepthStencilFormat : kFormatD24S8, kUsageDepthStencil,
              kPoolDefault);
  d->backBuffer.refs = d->depth.refs = 1;  // the device's own
  Hold(d->renderTarget, &d->backBuffer);
  if (pp->EnableAutoDepthStencil) Hold(d->depthTarget, &d->depth);
  d->tracker->SetRenderTarget(nullptr, pp->EnableAutoDepthStencil != FALSE);
  ResetViewport(d.get());
  *out = d.release();
  return kOk;
}

Vtable<kD3D8>& D3D8Vtbl() {
  static Vtable<kD3D8> v = [] {
    Vtable<kD3D8> t;
    t.Set(0, &D3DQI);
    t.Set(1, &AddRefOf);
    t.Set(2, &D3DRelease);
    t.Set(4, &D3DGetAdapterCount);
    t.Set(5, &D3DGetAdapterIdentifier);
    t.Set(6, &D3DGetAdapterModeCount);
    t.Set(7, &D3DEnumAdapterModes);
    t.Set(8, &D3DGetAdapterDisplayMode);
    t.Set(9, &D3DCheckDeviceType);
    t.Set(10, &D3DCheckDeviceFormat);
    t.Set(11, &D3DCheckDeviceMultiSampleType);
    t.Set(12, &D3DCheckDepthStencilMatch);
    t.Set(13, &D3DGetDeviceCaps);
    t.Set(14, &D3DGetAdapterMonitor);
    t.Set(15, &D3DCreateDevice);
    return t;
  }();
  return v;
}

}  // namespace

// HDR output, for the host's options screen (exported, src/host/d3d8_vulkan.def).
// 1 when the current device's display takes HDR10, 0 when not, -1 with no
// device yet.
extern "C" int WINAPI T3RHdrSupported() { return g_current ? (g_current->ctx.hdrAvailable() ? 1 : 0) : -1; }

// On or off (the swap chain is rebuilt at the next frame), full white's
// luminance in nits, and the black level (steps of 1/255; + lifts).
extern "C" void WINAPI T3RSetHdr(int on, float whiteNits, int blackLevel) {
  const bool changed = g_hdr.on != (on != 0);
  g_hdr = {on != 0, whiteNits, blackLevel};
  if (!g_current) return;
  g_current->ctx.RequestHdr(g_hdr.on);
  if (g_current->tracker) g_current->tracker->SetHdr(whiteNits, blackLevel);
  if (changed) Log("HDR: %s (white %.0f nits, black %d)", g_hdr.on ? "on" : "off", whiteNits, blackLevel);
}

// The 3D scene's parts, for temporal anti-aliasing (Tracker::BeginScenePart
// and EndScenePart). on: the setting, for the frame.
extern "C" void WINAPI T3RBeginScenePart(int on, int camera, const float* view, const float* projection, float minZ,
                                         float maxZ) {
  if (!g_current || !g_current->tracker) return;
  g_current->tracker->SetTaa(on != 0);
  if (on && g_current->EnsureFrame())
    g_current->tracker->BeginScenePart(static_cast<TaaPass::Camera>(camera), view, projection, minZ, maxZ);
}
extern "C" void WINAPI T3REndScenePart(int resolve) {
  if (g_current && g_current->tracker) g_current->tracker->EndScenePart(resolve != 0);
}

// One light's shadow volumes and lit geometry (Tracker::BeginShadowLight).
extern "C" void WINAPI T3RBeginShadowLight(const float* min, const float* max, const float* viewProjection) {
  if (g_current && g_current->tracker) g_current->tracker->BeginShadowLight(min, max, viewProjection);
}
extern "C" void WINAPI T3REndShadowLight() {
  if (g_current && g_current->tracker) g_current->tracker->EndShadowLight();
}

extern "C" void* WINAPI Direct3DCreate8(UINT sdk) {
  const char* error = nullptr;
  if (!Load(&error)) {
    Log("Direct3DCreate8: no Vulkan loader (%s)", error ? error : "?");
    return nullptr;
  }
  auto* d3d = new D3D8;
  d3d->vtbl = D3D8Vtbl().slots;
  Log("Direct3DCreate8(%u): ThiefReshadowed's Vulkan backend", sdk);
  return d3d;
}

#ifdef T3R_WIN32_COMPAT
// Built in, not a DLL: d3d8.dll for the compat layer's LoadLibrary.
void t3r::win32::RegisterDirect3D8() {
  RegisterProc("d3d8.dll", "Direct3DCreate8", reinterpret_cast<void*>(&Direct3DCreate8));
  RegisterProc("d3d8.dll", "T3RHdrSupported", reinterpret_cast<void*>(&T3RHdrSupported));
  RegisterProc("d3d8.dll", "T3RSetHdr", reinterpret_cast<void*>(&T3RSetHdr));
  RegisterProc("d3d8.dll", "T3RBeginScenePart", reinterpret_cast<void*>(&T3RBeginScenePart));
  RegisterProc("d3d8.dll", "T3REndScenePart", reinterpret_cast<void*>(&T3REndScenePart));
  RegisterProc("d3d8.dll", "T3RBeginShadowLight", reinterpret_cast<void*>(&T3RBeginShadowLight));
  RegisterProc("d3d8.dll", "T3REndShadowLight", reinterpret_cast<void*>(&T3REndShadowLight));
}
#endif
