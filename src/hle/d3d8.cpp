// Direct3D 8 for the 64-bit host: guest wrappers (com.h) of a native 64-bit
// Direct3D 8, <ThiefReshadowed folder>\vulkan\d3d8.dll (DXVK's, or the native Vulkan
// backend's), else the system's.
//
// Most methods take values and pointers to structures without pointers in
// them, so they are forwarded from a table of each slot's arguments:
//   d  a value             p  a guest pointer (passed on as a host pointer)
//   o  an interface        h  a window handle
//   M  written out below (a slot with an M and no handler stops the game)
// Locks hand the guest a mirror in guest memory: a vertex or index buffer
// keeps one for its life and Unlock copies the locked ranges to the native
// buffer; a surface or texture level keeps one of the whole level for its
// life, read from the native surface on Lock and the locked part written back
// on Unlock.
//
// t3r::render (render/device.h), the native renderer code's device calls,
// is at the end: it calls the native objects directly.
#include <windows.h>
#include <cstring>

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "common/log.h"
#include "hle/com.h"
#include "render/device.h"
#include "render/overlay.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kInvalidCall = 0x8876086Cu, kPointer = 0x80004003u, kNoInterface = 0x80004002u;
constexpr uint32_t kLockReadOnly = 0x10, kLockDiscard = 0x2000;

enum Iface { kD3D8, kDevice, kTexture, kVolumeTexture, kCube, kSurface, kVertexBuffer, kIndexBuffer, kIfaces };

#define RESOURCE "MM", "", "", "M", "ppdd", "ppp", "p", "d", "", "", ""
#define BASETEX "d", "", ""
const char* const kSpecD3D8[] = {"MM",    "",      "",    "p",   "",      "ddp", "d", "ddp",
                                 "dp",    "ddddd", "dddddd", "ddddd", "ddddd", "ddp", "d", "ddhdMM"};
const char* const kSpecDevice[] = {
    "MM", "", "", "", "", "d", "M", "p", "p", "M",                                           // 0-9
    "ddo", "ddd", "d", "MM", "M", "pphp", "ddM", "p", "dp", "p",                             // 10-19
    "ddddddM", "dddddddM", "dddddM", "ddddM", "ddddM", "dddddM", "ddddM", "dddM", "opdop", "oo",  // 20-29
    "o", "oo", "M", "M", "", "", "dpdddd", "dp", "dp", "dp",                                 // 30-39
    "p", "p", "p", "p", "dp", "dp", "dd", "dp", "dp", "dp",                                  // 40-49
    "dd", "dp", "", "p", "d", "d", "d", "dp", "p", "p",                                      // 50-59
    "dM", "do", "ddp", "ddd", "p", "dpd", "dp", "dp", "d", "p",                              // 60-69
    "ddd", "ddddd", "ddpd", "ddddpdpd", "dddod", "pppd", "d", "p", "d", "dpd",               // 70-79
    "dpd", "dpp", "dpp", "dod", "dMp", "od", "Mp", "pp", "d", "p",                           // 80-89
    "d", "dpd", "dpd", "dpp", "dpp", "dpp", "d"};                                            // 90-96
const char* const kSpecTexture[] = {RESOURCE, BASETEX, "dp", "dM", "dMpd", "d", "p"};
const char* const kSpecVolumeTexture[] = {RESOURCE, BASETEX, "dp", "dM", "dMpd", "dM", "p"};
const char* const kSpecCube[] = {RESOURCE, BASETEX, "dp", "ddM", "ddMpd", "dd", "dp"};
const char* const kSpecSurface[] = {"MM", "", "", "M", "ppdd", "ppp", "p", "pM", "p", "Mpd", ""};
const char* const kSpecBuffer[] = {RESOURCE, "ddMd", "", "p"};

struct Spec {
  const char* name;
  const char* const* slots;
  size_t count;
};
const Spec kSpecs[kIfaces] = {
    {"IDirect3D8", kSpecD3D8, std::size(kSpecD3D8)},
    {"IDirect3DDevice8", kSpecDevice, std::size(kSpecDevice)},
    {"IDirect3DTexture8", kSpecTexture, std::size(kSpecTexture)},
    {"IDirect3DVolumeTexture8", kSpecVolumeTexture, std::size(kSpecVolumeTexture)},
    {"IDirect3DCubeTexture8", kSpecCube, std::size(kSpecCube)},
    {"IDirect3DSurface8", kSpecSurface, std::size(kSpecSurface)},
    {"IDirect3DVertexBuffer8", kSpecBuffer, std::size(kSpecBuffer)},
    {"IDirect3DIndexBuffer8", kSpecBuffer, std::size(kSpecBuffer)},
};

uint32_t Vtable(Iface i);

// --- calling native methods ------------------------------------------------------
template <typename... A>
uint32_t Invoke(void* self, unsigned slot, A... args) {
  using Fn = uint64_t(__stdcall*)(void*, A...);
  return static_cast<uint32_t>(reinterpret_cast<Fn>((*reinterpret_cast<void***>(self))[slot])(self, args...));
}
uint32_t InvokeN(void* self, unsigned slot, const uint64_t* v, size_t n) {
  switch (n) {
    case 0: return Invoke(self, slot);
    case 1: return Invoke(self, slot, v[0]);
    case 2: return Invoke(self, slot, v[0], v[1]);
    case 3: return Invoke(self, slot, v[0], v[1], v[2]);
    case 4: return Invoke(self, slot, v[0], v[1], v[2], v[3]);
    case 5: return Invoke(self, slot, v[0], v[1], v[2], v[3], v[4]);
    case 6: return Invoke(self, slot, v[0], v[1], v[2], v[3], v[4], v[5]);
    case 7: return Invoke(self, slot, v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
    default: return Invoke(self, slot, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
  }
}
HWND Window(uint32_t h) { return reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(h))); }
void* Host(uint32_t a) { return a ? T3R_PTR(a) : nullptr; }
uint64_t Convert(char kind, uint32_t v) {
  switch (kind) {
    case 'p': return reinterpret_cast<uint64_t>(Host(v));
    case 'o': return reinterpret_cast<uint64_t>(Native(v));
    case 'h': return reinterpret_cast<uint64_t>(Window(v));
    default: return v;
  }
}
// The native arguments of slot `spec` from the guest's, with `out` (the
// address of a native interface pointer) in place of the M.
size_t NativeArgs(const char* spec, Args a, uint64_t* v, void** out) {
  size_t n = 0;
  for (; spec[n]; ++n) v[n] = spec[n] == 'M' ? reinterpret_cast<uint64_t>(out) : Convert(spec[n], a[static_cast<unsigned>(n + 1)]);
  return n;
}

template <int I, int S>
uint32_t Forward(Ctx*, Args a) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  uint64_t v[8];
  return InvokeN(self, S, v, NativeArgs(kSpecs[I].slots[S], a, v, nullptr));
}
template <int I, int S>
uint32_t Missing(Ctx* c, Args) {
  Fatal(c, "the game called %s method %d, which the 64-bit host does not implement yet", kSpecs[I].name, S);
}
template <int I, size_t... S>
std::array<Handler, sizeof...(S)> Table(std::index_sequence<S...>, bool forward) {
  if (forward) return {&Forward<I, static_cast<int>(S)>...};
  return {&Missing<I, static_cast<int>(S)>...};
}
template <int I>
Handler Generic(int slot, bool forward) {
  static const auto f = Table<I>(std::make_index_sequence<97>{}, true);
  static const auto m = Table<I>(std::make_index_sequence<97>{}, false);
  return forward ? f[slot] : m[slot];
}
Handler Generic(Iface i, int slot, bool forward) {
  switch (i) {
    case kD3D8: return Generic<kD3D8>(slot, forward);
    case kDevice: return Generic<kDevice>(slot, forward);
    case kTexture: return Generic<kTexture>(slot, forward);
    case kVolumeTexture: return Generic<kVolumeTexture>(slot, forward);
    case kCube: return Generic<kCube>(slot, forward);
    case kSurface: return Generic<kSurface>(slot, forward);
    case kVertexBuffer: return Generic<kVertexBuffer>(slot, forward);
    default: return Generic<kIndexBuffer>(slot, forward);
  }
}

// --- wrappers ----------------------------------------------------------------
Iface IfaceOf(uint32_t guest) {
  const uint32_t vt = R32(guest);
  for (int i = 0; i < kIfaces; ++i)
    if (Vtable(static_cast<Iface>(i)) == vt) return static_cast<Iface>(i);
  return kIfaces;
}
// A texture or buffer (IDirect3DResource8::GetType, slot 10).
Iface ResourceIface(void* native) {
  switch (Invoke(native, 10)) {
    case 4: return kVolumeTexture;
    case 5: return kCube;
    case 6: return kVertexBuffer;
    case 7: return kIndexBuffer;
    default: return kTexture;
  }
}
uint32_t WrapResource(void* native, bool fresh = false) {
  return native ? Wrap(native, Vtable(ResourceIface(native)), fresh) : 0;
}
// Writes the wrapper of the native interface a call returned to guest `out`.
uint32_t Out(uint32_t hr, void* native, uint32_t out, Iface i, bool fresh = false) {
  const uint32_t g = hr < 0x80000000u && native ? Wrap(native, Vtable(i), fresh) : 0;
  if (out) W32(out, g);
  return hr;
}
// A method whose last (M) argument returns an interface of type i.
template <Iface I>
uint32_t Returning(Ctx*, Args a, unsigned slot, bool fresh) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  const char* spec = kSpecs[IfaceOf(a[0])].slots[slot];
  void* out = nullptr;
  uint64_t v[8];
  const size_t n = NativeArgs(spec, a, v, &out);
  const uint32_t hr = InvokeN(self, slot, v, n);
  const uint32_t guestOut = a[static_cast<unsigned>(std::strchr(spec, 'M') - spec + 1)];
  return Out(hr, out, guestOut, I, fresh);
}
#define RETURNS(iface, slot, fresh) [](Ctx* c, Args a) -> uint32_t { return Returning<iface>(c, a, slot, fresh); }
// The device's own surfaces (back buffers, render targets, depth buffers,
// image surfaces), for releasing what the game left at a restart: they live
// as long as the device, where a texture level can outlive its wrapper's use.
std::mutex g_deviceSurfacesLock;
std::unordered_set<void*> g_deviceSurfaces;
template <int S>
uint32_t DeviceSurface(Ctx* c, Args a) {
  const uint32_t hr = Returning<kSurface>(c, a, S, S >= 25 && S <= 27);
  const char* spec = kSpecDevice[S];
  const uint32_t out = a[static_cast<unsigned>(std::strchr(spec, 'M') - spec + 1)];
  if (hr < 0x80000000u && out) {
    if (void* n = Native(R32(out))) {
      std::lock_guard<std::mutex> lock(g_deviceSurfacesLock);
      g_deviceSurfaces.insert(n);
    }
  }
  return hr;
}

uint32_t QueryInterface(Ctx*, Args a) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  void* out = nullptr;
  const uint32_t hr = Invoke(self, 0, Host(a[1]), &out);
  if (hr >= 0x80000000u || !out) {
    if (a[2]) W32(a[2], 0);
    return hr ? hr : kNoInterface;
  }
  const Iface i = IfaceOf(a[0]);
  const uint32_t g = out == self || i == kD3D8 || i == kDevice || i == kSurface ? Wrap(out, R32(a[0])) : WrapResource(out);
  W32(a[2], g);
  return hr;
}
uint32_t Release(Ctx*, Args a) { return ReleaseWrapper(a[0]); }

// --- present parameters --------------------------------------------------------
struct PresentParameters {
  UINT width, height;
  DWORD format;
  UINT count;
  DWORD multiSample, swapEffect;
  HWND window;
  BOOL windowed, autoDepthStencil;
  DWORD depthStencilFormat, flags;
  UINT refreshRate, interval;
};
PresentParameters ReadPresent(uint32_t g) {
  PresentParameters p{};
  p.width = R32(g), p.height = R32(g + 4), p.format = R32(g + 8), p.count = R32(g + 12);
  p.multiSample = R32(g + 16), p.swapEffect = R32(g + 20), p.window = Window(R32(g + 24));
  p.windowed = static_cast<BOOL>(R32(g + 28)), p.autoDepthStencil = static_cast<BOOL>(R32(g + 32));
  p.depthStencilFormat = R32(g + 36), p.flags = R32(g + 40), p.refreshRate = R32(g + 44), p.interval = R32(g + 48);
  return p;
}
void WritePresent(uint32_t g, const PresentParameters& p) {
  W32(g, p.width), W32(g + 4, p.height), W32(g + 8, p.format), W32(g + 12, p.count);
  W32(g + 16, p.multiSample), W32(g + 20, p.swapEffect);
  W32(g + 24, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p.window)));
  W32(g + 28, static_cast<uint32_t>(p.windowed)), W32(g + 32, static_cast<uint32_t>(p.autoDepthStencil));
  W32(g + 36, p.depthStencilFormat), W32(g + 40, p.flags), W32(g + 44, p.refreshRate), W32(g + 48, p.interval);
}

// --- display mode policy ([Graphics]) -------------------------------------------
struct DisplayMode {
  UINT width, height, refreshRate;
  DWORD format;
};
void* g_d3d = nullptr;  // the native interface the last device was made from
UINT g_adapter = 0;
constexpr DWORD kX8R8G8B8 = 22;

DisplayMode DesktopMode(void* d3d, UINT adapter) {
  DisplayMode m{};
  Invoke(d3d, 8, adapter, &m);  // GetAdapterDisplayMode
  if (!m.format) m.format = kX8R8G8B8;
  return m;
}

// The one resolution the game runs at: CustomWidth x CustomHeight when both
// are set, else the desktop's (three quarters of it for a window, which would
// not fit with its frame). The options file holds an index into the mode
// list, and every entry of the list is this mode.
DisplayMode TargetMode(void* d3d, UINT adapter) {
  DisplayMode m = DesktopMode(d3d, adapter);
  const DisplaySettings& s = Display();
  if (s.customWidth > 0 && s.customHeight > 0) {
    m.width = static_cast<UINT>(s.customWidth);
    m.height = static_cast<UINT>(s.customHeight);
  } else if (s.windowed) {
    m.width = m.width * 3 / 4 & ~1u;
    m.height = m.height * 3 / 4 & ~1u;
  }
  return m;
}

HMONITOR AdapterMonitor(void* d3d, UINT adapter) {
  using Fn = HMONITOR(__stdcall*)(void*, UINT);
  return reinterpret_cast<Fn>((*reinterpret_cast<void***>(d3d))[14])(d3d, adapter);  // GetAdapterMonitor
}

// The game's present parameters with the settings applied; for CreateDevice
// and Reset alike, so a Reset keeps them.
void AdjustPresent(void* d3d, UINT adapter, DWORD type, PresentParameters* p) {
  constexpr UINT kIntervalOne = 1, kIntervalImmediate = 0x80000000u;
  constexpr DWORD kDiscard = 1, kLockable = 1;
  const DisplaySettings& s = Display();
  const DisplayMode target = TargetMode(d3d, adapter);
  p->width = target.width;
  p->height = target.height;
  if (OwnWindow()) {
    p->windowed = TRUE;
    p->format = DesktopMode(d3d, adapter).format;  // a windowed device's must be the desktop's
    p->refreshRate = 0;
    // t3r.ini's VSync in every mode (the Vulkan backend honours it in a
    // window too, where D3D8's own interval would be DEFAULT, no vsync).
    p->interval = s.vsync ? kIntervalOne : kIntervalImmediate;
  } else {
    if (!p->windowed) p->refreshRate = 0;  // the adapter's default
    p->interval = s.vsync ? kIntervalOne : kIntervalImmediate;  // t3r.ini's, whatever the game asks
  }
  // A multisample level the device rejects for these formats made CreateDevice
  // (and the game) fail: none instead. Multisampling also needs DISCARD and a
  // back buffer that cannot be locked.
  if (p->multiSample) {
    const DWORD color = p->format ? p->format : kX8R8G8B8;
    const bool ok = Invoke(d3d, 11, adapter, type, color, p->windowed, p->multiSample) < 0x80000000u &&
                    (!p->autoDepthStencil ||
                     Invoke(d3d, 11, adapter, type, p->depthStencilFormat, p->windowed, p->multiSample) < 0x80000000u);
    if (!ok) {
      T3R_LOG("d3d8: multisample type %u not supported for these formats; none", p->multiSample);
      p->multiSample = 0;
    } else {
      p->swapEffect = kDiscard;
      p->flags &= ~kLockable;
    }
  }
}

bool SameParams(const PresentParameters& a, const PresentParameters& b) {
  return a.width == b.width && a.height == b.height && a.format == b.format && a.count == b.count &&
         a.multiSample == b.multiSample && a.swapEffect == b.swapEffect && a.windowed == b.windowed &&
         a.autoDepthStencil == b.autoDepthStencil && a.depthStencilFormat == b.depthStencilFormat &&
         a.flags == b.flags && a.interval == b.interval;
}

// --- locks -------------------------------------------------------------------
// A surface or texture level's mirror: the whole level, kept for the
// object's life (the game reads through a lock's pointer after UnlockRect,
// which Direct3D 8's managed textures allow), and the lock that is open.
struct SurfaceLock {
  uint32_t mirror = 0, size = 0, pitch = 0;
  uint32_t offset = 0, bytes = 0;  // the open lock's part of the mirror
  uint8_t* native = nullptr;       // null: no lock open
  bool readOnly = false;
};
struct BufferRange {
  uint32_t offset, bytes;
  uint8_t* native;
};
struct Locks {
  std::map<uint32_t, SurfaceLock> surfaces;  // by level, or face << 16 | level
  uint32_t mirror = 0, size = 0;             // a buffer's
  std::vector<BufferRange> ranges;
};
std::mutex g_locks;
Locks& LocksOf(uint32_t guest) {
  if (void* d = WrapperData(guest)) return *static_cast<Locks*>(d);
  auto* l = new Locks;
  SetWrapperData(guest, l, [](void* p) {
    auto* l = static_cast<Locks*>(p);
    if (l->mirror) GuestFree(l->mirror);
    for (auto& [key, s] : l->surfaces) GuestFree(s.mirror);
    delete l;
  });
  return *l;
}

uint32_t BlockBytes(uint32_t format) {  // DXTn: bytes per 4x4 block, else 0
  switch (format) {
    case 0x31545844: return 8;
    case 0x32545844: case 0x33545844: case 0x34545844: case 0x35545844: return 16;
    default: return 0;
  }
}
uint32_t PixelBytes(uint32_t format) {
  switch (format) {
    case 20: return 3;
    case 27: case 28: case 41: case 50: case 52: return 1;
    case 23: case 24: case 25: case 26: case 29: case 30: case 40: case 51: case 60: case 61: case 70: case 73: case 80:
    case 0x59565955: case 0x32595559: return 2;
    default: return 4;
  }
}

// IDirect3DSurface8 / texture level LockRect. desc: the D3DSURFACE_DESC.
uint32_t LockRect(uint32_t self, uint32_t key, uint32_t outLocked, uint32_t rect, uint32_t flags, const uint32_t desc[8],
                  uint32_t hr, int pitch, void* bits) {
  if (hr >= 0x80000000u) return hr;
  const uint32_t format = desc[0], block = BlockBytes(format);
  const uint32_t p = static_cast<uint32_t>(pitch);
  auto rowsOf = [&](uint32_t h) { return block ? (h + 3) / 4 : h; };
  auto bytesOf = [&](uint32_t w) { return block ? (w + 3) / 4 * block : w * PixelBytes(format); };
  uint32_t x = 0, y = 0, width = desc[6], height = desc[7];
  if (rect) {
    x = R32(rect), y = R32(rect + 4);
    width = R32(rect + 8) - x;
    height = R32(rect + 12) - y;
  }
  const uint32_t rows = rowsOf(height), rowBytes = std::min(bytesOf(width), p);
  const uint32_t offset = rowsOf(y) * p + bytesOf(x);
  std::lock_guard<std::mutex> g(g_locks);
  SurfaceLock& l = LocksOf(self).surfaces[key];
  const uint32_t size = std::max(rowsOf(desc[7]) * p, 16u);
  if (!l.mirror || l.pitch != p || l.size < size) {
    if (l.mirror) GuestFree(l.mirror);
    l.mirror = GuestAlloc(size);
    l.size = size;
    l.pitch = p;
  }
  l.offset = offset;
  l.bytes = rows ? (rows - 1) * p + rowBytes : 0;
  if (offset + l.bytes > l.size) l.bytes = offset < l.size ? l.size - offset : 0;
  l.native = static_cast<uint8_t*>(bits);
  l.readOnly = (flags & kLockReadOnly) != 0;
  if (!(flags & kLockDiscard)) std::memcpy(T3R_PTR(l.mirror + offset), l.native, l.bytes);
  W32(outLocked, p);
  W32(outLocked + 4, l.mirror + offset);
  return hr;
}
// Writes the locked part of the mirror back; then the caller unlocks the
// native surface.
void UnlockRect(uint32_t self, uint32_t key) {
  std::lock_guard<std::mutex> g(g_locks);
  Locks& locks = LocksOf(self);
  auto it = locks.surfaces.find(key);
  if (it == locks.surfaces.end() || !it->second.native) return;
  SurfaceLock& l = it->second;
  if (!l.readOnly) std::memcpy(l.native, T3R_PTR(l.mirror + l.offset), l.bytes);
  l.native = nullptr;
}

struct LockedRect {
  INT pitch;
  void* bits;
};

uint32_t TextureLockRect(Ctx*, Args a) {  // (level, locked, rect, flags)
  void* self = Native(a[0]);
  if (!self) return kPointer;
  uint32_t desc[8] = {};
  Invoke(self, 14, a[1], desc);
  LockedRect lr{};
  const uint32_t hr = Invoke(self, 16, a[1], &lr, Host(a[3]), a[4]);
  return LockRect(a[0], a[1], a[2], a[3], a[4], desc, hr, lr.pitch, lr.bits);
}
uint32_t TextureUnlockRect(Ctx*, Args a) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  UnlockRect(a[0], a[1]);
  return Invoke(self, 17, a[1]);
}
uint32_t CubeLockRect(Ctx*, Args a) {  // (face, level, locked, rect, flags)
  void* self = Native(a[0]);
  if (!self) return kPointer;
  uint32_t desc[8] = {};
  Invoke(self, 14, a[2], desc);
  LockedRect lr{};
  const uint32_t hr = Invoke(self, 16, a[1], a[2], &lr, Host(a[4]), a[5]);
  return LockRect(a[0], a[1] << 16 | a[2], a[3], a[4], a[5], desc, hr, lr.pitch, lr.bits);
}
uint32_t CubeUnlockRect(Ctx*, Args a) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  UnlockRect(a[0], a[1] << 16 | a[2]);
  return Invoke(self, 17, a[1], a[2]);
}
uint32_t SurfaceLockRect(Ctx*, Args a) {  // (locked, rect, flags)
  void* self = Native(a[0]);
  if (!self) return kPointer;
  uint32_t desc[8] = {};
  Invoke(self, 8, desc);
  LockedRect lr{};
  const uint32_t hr = Invoke(self, 9, &lr, Host(a[2]), a[3]);
  return LockRect(a[0], 0, a[1], a[2], a[3], desc, hr, lr.pitch, lr.bits);
}
uint32_t SurfaceUnlockRect(Ctx*, Args a) {
  void* self = Native(a[0]);
  if (!self) return kPointer;
  UnlockRect(a[0], 0);
  return Invoke(self, 10);
}

uint32_t BufferLock(uint32_t buffer, uint32_t offset, uint32_t size, uint32_t* data, uint32_t flags) {
  void* self = Native(buffer);
  if (!self) return kPointer;
  std::lock_guard<std::mutex> g(g_locks);
  Locks& locks = LocksOf(buffer);
  if (!locks.mirror) {
    uint32_t desc[6] = {};  // Format, Type, Usage, Pool, Size, FVF
    Invoke(self, 13, desc);
    locks.size = desc[4];
    locks.mirror = GuestAlloc(locks.size ? locks.size : 16);
  }
  uint8_t* p = nullptr;
  const uint32_t hr = Invoke(self, 11, offset, size, &p, flags);
  if (hr >= 0x80000000u) return hr;
  if (offset > locks.size) offset = locks.size;
  const uint32_t bytes = size && offset + size <= locks.size ? size : locks.size - offset;
  if (!(flags & kLockReadOnly)) locks.ranges.push_back({offset, bytes, p});
  *data = locks.mirror + offset;
  return hr;
}

uint32_t BufferUnlock(uint32_t buffer) {
  void* self = Native(buffer);
  if (!self) return kPointer;
  {
    std::lock_guard<std::mutex> g(g_locks);
    Locks& locks = LocksOf(buffer);
    for (const BufferRange& r : locks.ranges) std::memcpy(r.native, T3R_PTR(locks.mirror + r.offset), r.bytes);
    locks.ranges.clear();
  }
  return Invoke(self, 12);
}

// --- methods written out ----------------------------------------------------------
// Scenes. The game draws movie frames (0x109510C0) without BeginScene, which
// Windows' Direct3D 8 drew and DXVK drops (the startup logos and cutscenes
// stayed black): a draw outside a scene gets a scene of its own.
bool g_inScene = false;

// Level travel restarts the game in the process. Its shutdown would leave
// fullscreen (a Reset to 640x480 windowed, then a new device) and the next
// run enter it again, with the desktop showing in between; instead the last
// device is kept through the restart (one reference, held here) and handed
// to the next run's CreateDevice, Reset to its parameters.
void* g_lastDevice = nullptr;  // the last device made
void* g_heldDevice = nullptr;  // kept through a restart
PresentParameters g_lastParams{};
bool g_loadingFrame = false;  // the loading screen is presenting
bool g_haveLastParams = false;
// The window mode the game's window was last placed for (borderless, framed).
int g_placedMode = -1;
int WindowMode() { return Display().borderless ? 1 : Display().windowed ? 2 : 0; }
void PlaceWindowForMode() {
  g_placedMode = WindowMode();
  PlaceGameWindow(nullptr);
}
uint32_t SceneBegin(void* device) {
  const uint32_t hr = Invoke(device, 34);
  if (hr < 0x80000000u) g_inScene = true;
  return hr;
}
uint32_t SceneEnd(void* device) {
  const uint32_t hr = Invoke(device, 35);
  if (hr < 0x80000000u) g_inScene = false;
  return hr;
}
template <int S>
uint32_t DrawCall(Ctx*, Args a) {  // DrawPrimitive, DrawIndexedPrimitive and their UP forms
  void* self = Native(a[0]);
  if (!self) return kPointer;
  uint64_t v[8];
  const size_t n = NativeArgs(kSpecDevice[S], a, v, nullptr);
  if (g_inScene) return InvokeN(self, S, v, n);
  const bool opened = SceneBegin(self) < 0x80000000u;
  const uint32_t hr = InvokeN(self, S, v, n);
  if (opened) SceneEnd(self);
  return hr;
}

Handler Custom(Iface i, int slot) {
  if (slot == 0) return &QueryInterface;
  if (slot == 2) return &Release;
  const bool resource = i == kTexture || i == kVolumeTexture || i == kCube || i == kVertexBuffer || i == kIndexBuffer;
  if ((resource || i == kSurface) && slot == 3) return RETURNS(kDevice, 3, false);  // GetDevice
  switch (i) {
    case kD3D8:
      if (slot == 7)  // EnumAdapterModes(adapter, mode, out): every mode is the target mode
        return [](Ctx*, Args a) -> uint32_t {
          void* self = Native(a[0]);
          if (!self) return kPointer;
          if (!a[3] || a[2] >= Invoke(self, 6, a[1])) return 0x8876086Cu;  // D3DERR_INVALIDCALL
          const DisplayMode m = TargetMode(self, a[1]);
          W32(a[3], m.width), W32(a[3] + 4, m.height), W32(a[3] + 8, m.refreshRate), W32(a[3] + 12, m.format);
          return 0u;
        };
      if (slot == 15)  // CreateDevice(adapter, type, window, flags, params, device)
        return [](Ctx*, Args a) -> uint32_t {
          void* self = Native(a[0]);
          if (!self) return kPointer;
          PresentParameters p = ReadPresent(a[5]);
          // A device made on the way out of a restarting run keeps the last
          // one's settings (the display mode and window stay as they are).
          const bool keep = g_haveLastParams && t3r_restart_pending();
          if (!keep) {
            g_d3d = self;
            g_adapter = a[1];
            AdjustPresent(self, a[1], a[2], &p);
            SetBackBufferSize(p.width, p.height);
            g_placedMode = WindowMode();
            PlaceGameWindow(AdapterMonitor(self, a[1]));
          }
          PresentParameters use = keep ? g_lastParams : p;
          void* device = nullptr;
          uint32_t hr = 0x8876086Cu;  // D3DERR_INVALIDCALL
          if (g_heldDevice && !keep) {
            // The device kept through the restart, for the new run.
            hr = Invoke(g_heldDevice, 14, &use);
            T3R_LOG("d3d8: kept device %p Reset %ux%u -> %08X", g_heldDevice, use.width, use.height, hr);
            if (hr < 0x80000000u) {
              device = g_heldDevice;
            } else {
              while (Invoke(g_heldDevice, 2)) {
              }
            }
            g_heldDevice = nullptr;
          }
          if (keep && Wrapped(g_lastDevice)) {
            // Its own (fullscreen) device is still there: no second one, whose
            // making and the first's release would each change the mode.
            Invoke(g_lastDevice, 1);
            T3R_LOG("d3d8: CreateDevice %ux%u: the current device %p, for the restart", p.width, p.height, g_lastDevice);
            WritePresent(a[5], p);
            return Out(0, g_lastDevice, a[6], kDevice, false);
          }
          if (!device) hr = Invoke(self, 15, a[1], a[2], Window(a[3]), a[4], &use, &device);
          T3R_LOG("d3d8: CreateDevice %ux%u %s%s -> %08X", use.width, use.height, use.windowed ? "windowed" : "fullscreen",
                  keep ? " (kept for the restart)" : "", hr);
          if (!keep) {
            p = use;
            if (hr < 0x80000000u) {
              g_lastParams = use;
              g_haveLastParams = true;
              SetBackBufferSize(use.width, use.height);
              PlaceWindowForMode();
            }
          }
          WritePresent(a[5], p);
          if (hr < 0x80000000u && device) g_lastDevice = device;
          return Out(hr, device, a[6], kDevice, true);
        };
      break;
    case kDevice:
      switch (slot) {
        case 6: return RETURNS(kD3D8, 6, false);
        case 9: return [](Ctx*, Args a) -> uint32_t {  // GetCreationParameters
            void* self = Native(a[0]);
            if (!self) return kPointer;
            struct {
              UINT adapter;
              DWORD type;
              HWND focus;
              DWORD behavior;
            } p{};
            const uint32_t hr = Invoke(self, 9, &p);
            W32(a[1], p.adapter), W32(a[1] + 4, p.type);
            W32(a[1] + 8, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p.focus))), W32(a[1] + 12, p.behavior);
            return hr;
          };
        // The game passes back-buffer pixels (as exclusive fullscreen
        // expects); DXVK takes them as screen coordinates. Map them onto the
        // window, and when re-centring (every new menu screen) leave the
        // pointer where it is and move the game's cursor to it instead.
        case 11: return [](Ctx*, Args a) -> uint32_t {  // SetCursorPosition
            void* self = Native(a[0]);
            if (!self) return kPointer;
            if (KeepPointerOnRecentre()) return 0;
            int32_t sx = static_cast<int32_t>(a[1]), sy = static_cast<int32_t>(a[2]);
            BackBufferToScreen(static_cast<int32_t>(a[1]), static_cast<int32_t>(a[2]), &sx, &sy);
            Invoke(self, 11, sx, sy, a[3]);
            return 0;
          };
        case 12: return [](Ctx*, Args a) -> uint32_t {  // ShowCursor
            void* self = Native(a[0]);
            if (!self) return kPointer;
            const uint32_t r = Invoke(self, 12, a[1]);
            SetMenuCursorVisible(a[1] != 0);
            return r;
          };
        case 14: return [](Ctx*, Args a) -> uint32_t {  // Reset
            void* self = Native(a[0]);
            if (!self) return kPointer;
            PresentParameters p = ReadPresent(a[1]);
            // Leaving fullscreen on the way out of a restarting run: not
            // done. It fails as it did (the game still holds resources),
            // without DXVK purging the device first; the game then asks for a
            // new device and gets this one back (see g_heldDevice).
            const bool keep = g_haveLastParams && t3r_restart_pending();
            if (!keep && g_d3d) {
              // The game also resets with a blank block (no format, no swap
              // effect), which Direct3D refuses: the device as it is.
              const bool blank = !p.format && !p.swapEffect;
              AdjustPresent(g_d3d, g_adapter, 1, &p);
              // It resets when its window loses or gets the focus, as
              // exclusive fullscreen needs; a window's device is never lost,
              // and with nothing changed there is nothing to reset.
              if (OwnWindow() && g_haveLastParams && (blank || SameParams(p, g_lastParams))) {
                if (blank) p = g_lastParams;
                // Borderless and a framed window of one size have the same
                // device: only the window changes.
                if (WindowMode() != g_placedMode) PlaceWindowForMode();
                WritePresent(a[1], p);
                return 0u;
              }
            }
            const uint32_t hr = keep ? 0x88760868u : Invoke(self, 14, &p);  // D3DERR_DEVICELOST
            if (keep) {
              T3R_LOG("d3d8: Reset %ux%u refused for the restart", p.width, p.height);
            } else {
              T3R_LOG("d3d8: Reset %ux%u -> %08X", p.width, p.height, hr);
              if (hr < 0x80000000u) {
                g_lastParams = p;
                g_haveLastParams = true;
                SetBackBufferSize(p.width, p.height);
                PlaceWindowForMode();
              }
            }
            WritePresent(a[1], p);
            return hr;
          };
        case 15: return [](Ctx*, Args a) -> uint32_t {  // Present(source, dest, window, dirty)
            void* self = Native(a[0]);
            if (!self) return kPointer;
            // The loading screen's own Present calls (0x109E1F84, 0x109E280B).
            LimitFrame();
            g_loadingFrame = a.esp && R32(a.esp) >= 0x109E1E80u && R32(a.esp) < 0x109E2840u;
            const uint32_t hr = Invoke(self, 15, a[1] ? T3R_PTR(a[1]) : nullptr, a[2] ? T3R_PTR(a[2]) : nullptr,
                                       Window(a[3]), a[4] ? T3R_PTR(a[4]) : nullptr);
            g_loadingFrame = false;
            overlay::FramePresented();
            PadTick();
            return hr;
          };
        case 16: return &DeviceSurface<16>;       // GetBackBuffer
        case 20: return RETURNS(kTexture, 20, true);        // CreateTexture
        case 21: return RETURNS(kVolumeTexture, 21, true);  // CreateVolumeTexture
        case 22: return RETURNS(kCube, 22, true);           // CreateCubeTexture
        case 23: return RETURNS(kVertexBuffer, 23, true);
        case 24: return RETURNS(kIndexBuffer, 24, true);
        case 25: return &DeviceSurface<25>;  // CreateRenderTarget
        // Its depth is a float, which Forward would hand over as an integer:
        // 64-bit Windows still reads it right (the sixth and later arguments
        // are on the stack), ARM64 takes floats from registers of their own.
        case 36: return [](Ctx*, Args a) -> uint32_t {  // Clear(count, rects, flags, color, z, stencil)
            void* self = Native(a[0]);
            if (!self) return kPointer;
            return Invoke(self, 36, a[1], Host(a[2]), a[3], a[4], F(a[5]), a[6]);
          };
        case 26: return &DeviceSurface<26>;  // CreateDepthStencilSurface
        case 27: return &DeviceSurface<27>;  // CreateImageSurface
        case 32: return &DeviceSurface<32>;  // GetRenderTarget
        case 33: return &DeviceSurface<33>;  // GetDepthStencilSurface
        case 60: return [](Ctx*, Args a) -> uint32_t {  // GetTexture(stage, texture)
            void* self = Native(a[0]);
            if (!self) return kPointer;
            void* t = nullptr;
            const uint32_t hr = Invoke(self, 60, a[1], &t);
            W32(a[2], hr < 0x80000000u ? WrapResource(t) : 0);
            return hr;
          };
        case 34: return [](Ctx*, Args a) -> uint32_t {
            void* self = Native(a[0]);
            return self ? SceneBegin(self) : kPointer;
          };
        case 35: return [](Ctx*, Args a) -> uint32_t {
            void* self = Native(a[0]);
            return self ? SceneEnd(self) : kPointer;
          };
        case 70: return &DrawCall<70>;
        case 71: return &DrawCall<71>;
        case 72: return &DrawCall<72>;
        case 73: return &DrawCall<73>;
        case 84: return RETURNS(kVertexBuffer, 84, false);  // GetStreamSource
        case 86: return RETURNS(kIndexBuffer, 86, false);   // GetIndices
      }
      break;
    case kTexture:
      if (slot == 15) return RETURNS(kSurface, 15, false);  // GetSurfaceLevel
      if (slot == 16) return &TextureLockRect;
      if (slot == 17) return &TextureUnlockRect;
      break;
    case kCube:
      if (slot == 15) return RETURNS(kSurface, 15, false);  // GetCubeMapSurface
      if (slot == 16) return &CubeLockRect;
      if (slot == 17) return &CubeUnlockRect;
      break;
    case kSurface:
      if (slot == 7)  // GetContainer(iid, container)
        return [](Ctx*, Args a) -> uint32_t {
          void* self = Native(a[0]);
          if (!self) return kPointer;
          static const GUID kDeviceIid = {0x7385E5DF, 0x8FE8, 0x41D5, {0x86, 0xB6, 0xD7, 0xB4, 0x85, 0x47, 0xB6, 0xCF}};
          void* c = nullptr;
          const uint32_t hr = Invoke(self, 7, Host(a[1]), &c);
          const bool device = a[1] && std::memcmp(T3R_PTR(a[1]), &kDeviceIid, 16) == 0;
          W32(a[2], hr >= 0x80000000u ? 0 : device ? Wrap(c, Vtable(kDevice)) : WrapResource(c));
          return hr;
        };
      if (slot == 9) return &SurfaceLockRect;
      if (slot == 10) return &SurfaceUnlockRect;
      break;
    case kVertexBuffer:
    case kIndexBuffer:
      if (slot == 11)
        return [](Ctx*, Args a) -> uint32_t {
          uint32_t data = 0;
          const uint32_t hr = BufferLock(a[0], a[1], a[2], &data, a[4]);
          if (a[3]) W32(a[3], hr < 0x80000000u ? data : 0);
          return hr;
        };
      if (slot == 12) return [](Ctx*, Args a) -> uint32_t { return BufferUnlock(a[0]); };
      break;
    default:
      break;
  }
  return nullptr;
}

uint32_t Vtable(Iface i) {
  static const std::array<uint32_t, kIfaces> vts = [] {
    std::array<uint32_t, kIfaces> v{};
    for (int k = 0; k < kIfaces; ++k) {
      const Spec& s = kSpecs[k];
      v[k] = GuestAlloc(static_cast<uint32_t>(s.count * 4));
      for (size_t slot = 0; slot < s.count; ++slot) {
        const int n = static_cast<int>(slot);
        Handler h = Custom(static_cast<Iface>(k), n);
        if (!h) h = Generic(static_cast<Iface>(k), n, std::strchr(s.slots[slot], 'M') == nullptr);
        W32(v[k] + 4 * static_cast<uint32_t>(slot),
            NewThunk(s.name, static_cast<int>(4 * (1 + std::strlen(s.slots[slot]))), h));
      }
    }
    return v;
  }();
  return vts[i];
}

HMODULE g_d3d8 = nullptr;

}  // namespace

bool LoadingScreenFrame() { return g_loadingFrame; }

HLE_IMPORT(d3d8, Direct3DCreate8, 1) {
  if (!g_d3d8) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    dir.resize(dir.find_last_of(L'\\') + 1);
    dir += L"vulkan";
    SetDllDirectoryW(dir.c_str());  // DXVK's d3d8 loads d3d9.dll by name
    g_d3d8 = LoadLibraryExW((dir + L"\\d3d8.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SetDllDirectoryW(nullptr);
    T3R_LOG("d3d8: %s", g_d3d8 ? "vulkan\\d3d8.dll (64-bit)" : "vulkan\\d3d8.dll not loadable; system Direct3D 8");
    if (!g_d3d8) g_d3d8 = LoadLibraryW(L"d3d8.dll");
    if (!g_d3d8) return 0;
    const DisplaySettings& s = Display();
    ApplyHdr(s.hdr, s.hdrWhite, s.hdrBlack);
  }
  using Create = void*(WINAPI*)(UINT);
  auto create = reinterpret_cast<Create>(GetProcAddress(g_d3d8, "Direct3DCreate8"));
  void* d3d = create ? create(a[0]) : nullptr;
  return d3d ? Wrap(d3d, Vtable(kD3D8), true) : 0;
}

// HDR output: the Vulkan backend's exports (none in a system d3d8.dll).
int HdrSupported() {
  using Fn = int(WINAPI*)();
  auto fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3RHdrSupported")) : nullptr;
  return fn ? fn() : -1;
}
void ApplyHdr(bool on, int whiteNits, int blackLevel) {
  using Fn = void(WINAPI*)(int, float, int);
  if (auto fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3RSetHdr")) : nullptr)
    fn(on, static_cast<float>(whiteNits), blackLevel);
}

// The 3D scene, for temporal anti-aliasing: the game's view render
// (0x109FCF10) renders three scenes into one target, each with its options
// block: the world, the sky (with its own camera, in the far half of the
// depth range), and the world's translucent parts with bloom after them.
// The HUD comes later.
namespace {
enum : uint32_t { kWorldScene = 0x10EFFD30, kSkyScene = 0x10EFFDA8, kLastScene = 0x10EFFE20 };
}  // namespace
void BeginScenePart(uint32_t scene, uint32_t options) {
  if (options != kWorldScene && options != kSkyScene && options != kLastScene) return;
  using Fn = void(WINAPI*)(int, int, const float*, const float*, float, float);
  static const Fn fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3RBeginScenePart")) : nullptr;
  if (!fn) return;
  const uint32_t camera = R32(scene + 8);
  const auto floats = [](uint32_t at) { return reinterpret_cast<const float*>(T3R_PTR(at)); };
  const float* depth = floats(options + 0x10);
  fn(R32(kAntiAliasingOption) != 0, options == kSkyScene, options == kLastScene ? nullptr : floats(camera + 0xE4),
     floats(camera + 0x64), depth[0], depth[1]);
}
void EndScenePart(uint32_t options) {
  if (options != kWorldScene && options != kSkyScene && options != kLastScene) return;
  using Fn = void(WINAPI*)(int);
  static const Fn fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3REndScenePart")) : nullptr;
  if (fn) fn(options == kLastScene);
}

// A light of the light pass: its volumes, then what it lights. The box it
// reaches is at +0xF0 (min) and +0xFC (max), the one the engine tests against
// the view; the camera's view-projection matrix at +0x124.
static bool g_shadowLight = false;
void BeginShadowLight(uint32_t light) {
  using Fn = void(WINAPI*)(const float*, const float*, const float*);
  static const Fn fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3RBeginShadowLight")) : nullptr;
  constexpr uint32_t kCamera = 0x10F2C8C0u;
  // The engine's two debug views that show the volumes draw them differently.
  constexpr uint32_t kShowVolumes = 0x10F34128u, kShowVolumes2 = 0x10F2C72Du;
  if (!fn || !R32(kCamera) || R8(kShowVolumes) || R8(kShowVolumes2)) return;
  const auto floats = [](uint32_t at) { return reinterpret_cast<const float*>(T3R_PTR(at)); };
  fn(floats(light + 0xF0), floats(light + 0xFC), floats(R32(kCamera) + 0x124));
  g_shadowLight = true;
}
void EndShadowLight() {
  if (!g_shadowLight) return;
  g_shadowLight = false;
  using Fn = void(WINAPI*)();
  static const Fn fn = g_d3d8 ? reinterpret_cast<Fn>(GetProcAddress(g_d3d8, "T3REndShadowLight")) : nullptr;
  if (fn) fn();
}

// Between runs: what the game left in the device, children first. Surfaces
// are only forgotten: a level's Release can be its texture's, so a level's
// wrapper may outlive it, and the device's own surfaces go with the device.
void ReleaseGfxLeftovers() {
  g_inScene = false;
  // Surfaces of the device's own (render targets, depth buffers, back buffer
  // references) go: the kept device resets only with none left. Texture
  // levels are only forgotten: they go with their texture.
  const unsigned surfaces = ReleaseLeftovers(Vtable(kSurface), [](void* surface) {
    std::lock_guard<std::mutex> lock(g_deviceSurfacesLock);
    return g_deviceSurfaces.count(surface) != 0;
  });
  {
    std::lock_guard<std::mutex> lock(g_deviceSurfacesLock);
    g_deviceSurfaces.clear();
  }
  unsigned resources = 0;
  for (Iface i : {kTexture, kVolumeTexture, kCube, kVertexBuffer, kIndexBuffer}) resources += ReleaseLeftovers(Vtable(i));
  // The last device is kept (one reference) for the next run; the others go.
  void* const keep = Wrapped(g_lastDevice) ? g_lastDevice : nullptr;
  const unsigned devices = ReleaseLeftovers(Vtable(kDevice), [](void* d) { return d != g_lastDevice; });
  if (keep) {
    uint32_t n = 0;
    for (int i = 0; i < 100000 && (n = Invoke(keep, 2)) > 1; ++i) {
    }
    g_heldDevice = n ? keep : nullptr;
    T3R_LOG("restart: device %p kept for the next run (%u reference(s))", keep, n);
  }
  // The kept device holds its Direct3D: keep the one reference that is its.
  unsigned interfaces = 0;
  for (uint32_t g : LiveWrappers(Vtable(kD3D8))) {
    void* d3d = Native(g);
    const uint32_t floor = g_heldDevice ? 1u : 0u;
    for (int i = 0; i < 100000 && Invoke(d3d, 2) > floor; ++i) {
    }
    ForgetWrapper(g);
    ++interfaces;
  }
  g_lastDevice = nullptr;
  render::UseDevice(0);
  T3R_LOG("restart: released what the game left: %u device surface(s), %u Direct3D resource(s), %u device(s), "
          "%u interface(s)", surfaces, resources, devices, interfaces);
}

// The monitor's refresh rate in Hz, 0 if unknown. Asked again when the game
// changes monitor or a display mode changes: asking is slow.
namespace {
std::atomic<bool> g_refreshStale{true};
int RefreshRate() {
#ifdef _WIN32
  static HMONITOR of = nullptr;
  static int hz = 0;
  const HMONITOR m = static_cast<HMONITOR>(GameMonitor());
  if (g_refreshStale.exchange(false) || m != of) {
    of = m;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    const bool known = GetMonitorInfoW(m, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    hz = known && dm.dmDisplayFrequency > 1 ? static_cast<int>(dm.dmDisplayFrequency) : 0;
  }
  return hz;
#else
  return 0;  // the compat layer's modes do not say
#endif
}
}  // namespace
void DisplayChanged() { g_refreshStale = true; }

// The frame cap ([Graphics] MaxFPS, none by default): waits just before the
// Present, so that frames are shown evenly however long each took to make,
// with a high-resolution waitable timer and a spin for the last half
// millisecond.
void LimitFrame() {
  const int fps = Display().maxFps;
  if (fps <= 0) return;
  static LARGE_INTEGER freq{};
  static LONGLONG next = 0;
  static HANDLE timer = nullptr;
  if (!freq.QuadPart) {
    QueryPerformanceFrequency(&freq);
    timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
  }
  LONGLONG period = freq.QuadPart / fps;
  // With vsync at a refresh rate the cap allows, the display sets the pace:
  // a second clock at nearly its rate would drift against it and miss a
  // refresh now and then. The cap is loosened, not dropped, for when the
  // display paces nothing (a minimised window).
  if (Display().vsync) {
    const int hz = RefreshRate();
    if (hz && hz <= fps) period -= period / 10;
  }
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  // First frame, or a late one: the pace starts again from it, instead of
  // hurrying the next frames to catch up.
  if (next == 0 || now.QuadPart - next > period / 4) {
    next = now.QuadPart + period;
    return;
  }
  const LONGLONG spin = freq.QuadPart / 2000;
  const LONGLONG remaining = next - now.QuadPart;
  if (remaining > spin && timer) {
    LARGE_INTEGER due;
    due.QuadPart = -((remaining - spin) * 10000000LL / freq.QuadPart);  // relative, 100 ns
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
  }
  while (now.QuadPart < next) {
    YieldProcessor();
    QueryPerformanceCounter(&now);
  }
  next += period;
}

}  // namespace t3r::hle

// --- t3r::render over the native device ----------------------------------------
namespace t3r::render {
namespace {
using hle::Invoke;
using hle::Native;
constexpr uint32_t kDeviceGlobal = 0x10F2C8B8u;  // the game's device pointer (D3DDrv's global)
uint32_t g_device = 0;
void* Dev() { return Native(g_device ? g_device : R32(kDeviceGlobal)); }
DWORD D(uint32_t v) { return v; }
}  // namespace

void UseDevice(uint32_t device) { g_device = device; }
uint32_t TestCooperativeLevel() { return Invoke(Dev(), 3); }
uint32_t BeginScene() { return hle::SceneBegin(Dev()); }
uint32_t EndScene() { return hle::SceneEnd(Dev()); }
// The renderer's Present (recomp.toml render_calls) does not pass through
// the device wrapper's: the controller poll and the frame cap here as there.
uint32_t Present(const void* source, const void* dest, uint32_t window, const void* dirty) {
  hle::LimitFrame();
  const uint32_t hr = Invoke(Dev(), 15, source, dest, hle::Window(window), dirty);
  overlay::FramePresented();
  hle::PadTick();
  return hr;
}
uint32_t SetVertexShader(uint32_t handle) { return Invoke(Dev(), 76, D(handle)); }
uint32_t SetPixelShader(uint32_t handle) { return Invoke(Dev(), 88, D(handle)); }
uint32_t SetIndices(uint32_t indexBuffer, uint32_t baseVertex) {
  return Invoke(Dev(), 85, Native(indexBuffer), D(baseVertex));
}
uint32_t SetStreamSource(uint32_t stream, uint32_t vertexBuffer, uint32_t stride) {
  return Invoke(Dev(), 83, D(stream), Native(vertexBuffer), D(stride));
}
uint32_t SetVertexShaderConstants(uint32_t reg, const void* data, uint32_t count) {
  return Invoke(Dev(), 79, D(reg), data, D(count));
}
uint32_t SetPixelShaderConstants(uint32_t reg, const void* data, uint32_t count) {
  return Invoke(Dev(), 91, D(reg), data, D(count));
}
uint32_t SetRenderState(uint32_t state, uint32_t value) { return Invoke(Dev(), 50, D(state), D(value)); }
uint32_t GetRenderState(uint32_t state) {
  DWORD value = 0;
  Invoke(Dev(), 51, D(state), &value);
  return value;
}
uint32_t SetTexture(uint32_t stage, uint32_t texture) { return Invoke(Dev(), 61, D(stage), Native(texture)); }
uint32_t SetTextureStageState(uint32_t stage, uint32_t type, uint32_t value) {
  return Invoke(Dev(), 63, D(stage), D(type), D(value));
}
uint32_t SetTransform(uint32_t type, const void* matrix) { return Invoke(Dev(), 37, D(type), matrix); }
uint32_t GetTransform(uint32_t type, void* matrix) { return Invoke(Dev(), 38, D(type), matrix); }
uint32_t SetMaterial(const void* material) { return Invoke(Dev(), 42, material); }
uint32_t SetRenderTarget(uint32_t surface, uint32_t depth) {
  return Invoke(Dev(), 31, Native(surface), Native(depth));
}
uint32_t SetViewport(const void* viewport) { return Invoke(Dev(), 40, viewport); }
uint32_t GetViewport(void* viewport) { return Invoke(Dev(), 41, viewport); }
void GetViewport(uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height) {
  struct {
    DWORD x, y, width, height;
    float minZ, maxZ;
  } vp{};
  Invoke(Dev(), 41, &vp);
  *x = vp.x, *y = vp.y, *width = vp.width, *height = vp.height;
}
uint32_t DrawIndexed(uint32_t type, uint32_t minIndex, uint32_t numVertices, uint32_t startIndex, uint32_t primCount) {
  return Invoke(Dev(), 71, D(type), D(minIndex), D(numVertices), D(startIndex), D(primCount));
}
uint32_t Draw(uint32_t type, uint32_t startVertex, uint32_t primCount) {
  return Invoke(Dev(), 70, D(type), D(startVertex), D(primCount));
}
uint32_t DrawUP(uint32_t type, uint32_t primCount, const void* vertices, uint32_t stride) {
  return Invoke(Dev(), 72, D(type), D(primCount), vertices, D(stride));
}
uint32_t Clear(uint32_t flags, uint32_t color, float z, uint32_t stencil) {
  return Clear(0, nullptr, flags, color, z, stencil);
}
uint32_t Clear(uint32_t count, const void* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) {
  return Invoke(Dev(), 36, D(count), rects, D(flags), D(color), z, D(stencil));
}
uint32_t AddRef(uint32_t object) {
  void* n = Native(object);
  return n ? Invoke(n, 1) : 0;
}
uint32_t Release(uint32_t object) { return hle::ReleaseWrapper(object); }
uint32_t CreateVertexBuffer(uint32_t length, uint32_t usage, uint32_t fvf, uint32_t pool, uint32_t* buffer) {
  void* b = nullptr;
  const uint32_t hr = Invoke(Dev(), 23, D(length), D(usage), D(fvf), D(pool), &b);
  *buffer = hr < 0x80000000u ? hle::Wrap(b, hle::Vtable(hle::kVertexBuffer), true) : 0;
  return hr;
}
uint32_t CreateIndexBuffer(uint32_t length, uint32_t usage, uint32_t format, uint32_t pool, uint32_t* buffer) {
  void* b = nullptr;
  const uint32_t hr = Invoke(Dev(), 24, D(length), D(usage), D(format), D(pool), &b);
  *buffer = hr < 0x80000000u ? hle::Wrap(b, hle::Vtable(hle::kIndexBuffer), true) : 0;
  return hr;
}
uint32_t LockBuffer(uint32_t buffer, uint32_t offset, uint32_t size, uint32_t* data, uint32_t flags) {
  return hle::BufferLock(buffer, offset, size, data, flags);
}
uint32_t UnlockBuffer(uint32_t buffer) { return hle::BufferUnlock(buffer); }
uint32_t GetTextureLevelDesc(uint32_t texture, uint32_t level, void* desc) {
  return Invoke(Native(texture), 14, D(level), desc);
}
uint32_t GetTextureSurface(uint32_t texture, uint32_t level, uint32_t* surface) {
  void* s = nullptr;
  const uint32_t hr = Invoke(Native(texture), 15, D(level), &s);
  *surface = hr < 0x80000000u ? hle::Wrap(s, hle::Vtable(hle::kSurface)) : 0;
  return hr;
}
uint32_t GetSurfaceDesc(uint32_t surface, void* desc) { return Invoke(Native(surface), 8, desc); }

}  // namespace t3r::render

extern "C" void t3r_scene_begin(uint32_t scene, uint32_t options) { t3r::hle::BeginScenePart(scene, options); }
extern "C" void t3r_scene_end(uint32_t options) { t3r::hle::EndScenePart(options); }
extern "C" void t3r_shadow_light_begin(uint32_t light) { t3r::hle::BeginShadowLight(light); }
extern "C" void t3r_shadow_light_end(void) { t3r::hle::EndShadowLight(); }
