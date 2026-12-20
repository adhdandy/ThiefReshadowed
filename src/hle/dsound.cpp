// DirectSound 8 and EAX for the 64-bit host: guest wrappers (com.h) of the
// 64-bit DSOAL's objects (dist\openal\dsound.dll: DirectSound and the EAX
// property sets over OpenAL Soft), else the system's DirectSound (no EAX).
//
// The game gets the device from EAX.DLL's EAXDirectSoundCreate8 (ordinal 6)
// and enumerates with DSOUND's DirectSoundEnumerateA (ordinal 2). A buffer's
// Lock hands the guest a mirror of the buffer in guest memory; Unlock copies
// the locked ranges into the native buffer.
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <dsound.h>

#include <string>
#include <vector>

#include "common/log.h"
#include "hle/com.h"

namespace t3r::hle {
namespace {

// The IKsPropertySet IID (dsound.h declares it only for C++ with INITGUID).
const GUID kIidKsPropertySet = {0x31EFAC30, 0x515C, 0x11D0, {0xA9, 0xAA, 0x00, 0xAA, 0x00, 0x61, 0xBE, 0x93}};
const GUID kIidDirectSound3DBuffer = {0x279AFA86, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};
const GUID kIidDirectSound3DListener = {0x279AFA84, 0x4981, 0x11CE, {0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60}};

template <typename T>
T* P(uint32_t a) {
  return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
}

HMODULE g_dsound = nullptr;

bool Load() {
  if (g_dsound) return true;
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  std::wstring home = self;
  home.resize(home.find_last_of(L'\\') + 1);
  const std::wstring openal = home + L"openal";
  SetDllDirectoryW(openal.c_str());  // DSOAL loads dsoal-aldrv.dll by bare name
  g_dsound = LoadLibraryExW((openal + L"\\dsound.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  SetDllDirectoryW(nullptr);
  if (g_dsound) {
    T3R_LOG("audio: OpenAL Soft via DSOAL (64-bit)");
  } else {
    g_dsound = LoadLibraryW(L"dsound.dll");
    T3R_LOG("audio: DSOAL not found; system DirectSound (no EAX)%s", g_dsound ? "" : " not loadable either");
  }
  return g_dsound != nullptr;
}

uint32_t VtDevice(), VtBuffer(), Vt3DBuffer(), VtListener(), VtProps();

// A sound buffer's guest mirror, and the native regions of the open lock.
struct Mirror {
  uint32_t guest = 0, bytes = 0;
  void* p1 = nullptr;
  void* p2 = nullptr;
  DWORD n1 = 0, n2 = 0;
  uint32_t off1 = 0;
};

uint32_t WrapBuffer(IDirectSoundBuffer* b, bool fresh) {
  const uint32_t g = Wrap(b, VtBuffer(), fresh);
  if (!WrapperData(g)) {
    auto* m = new Mirror;
    DSBCAPS caps{sizeof caps};
    if (SUCCEEDED(b->GetCaps(&caps))) m->bytes = caps.dwBufferBytes;
    if (m->bytes) m->guest = GuestAlloc(m->bytes);
    SetWrapperData(g, m, [](void* p) {
      auto* m = static_cast<Mirror*>(p);
      if (m->guest) GuestFree(m->guest);
      delete m;
    });
  }
  return g;
}

uint32_t Release(Ctx*, Args a) { return ReleaseWrapper(a[0]); }
uint32_t AddRef(Ctx*, Args a) {
  void* n = Native(a[0]);
  return n ? CallNative<ULONG>(n, 1) : 0;
}
// QueryInterface for every DirectSound interface.
uint32_t QueryInterface(Ctx*, Args a) {
  void* n = Native(a[0]);
  const GUID* iid = a.ptr<GUID>(1);
  if (!n || !iid) return E_POINTER;
  void* out = nullptr;
  const HRESULT hr = CallNative<HRESULT>(n, 0, iid, &out);
  if (FAILED(hr) || !out) {
    W32(a[2], 0);
    return static_cast<uint32_t>(hr);
  }
  uint32_t vt;
  if (*iid == IID_IDirectSoundBuffer || *iid == IID_IDirectSoundBuffer8) {
    W32(a[2], WrapBuffer(static_cast<IDirectSoundBuffer*>(out), false));
    return S_OK;
  }
  if (*iid == kIidDirectSound3DBuffer) vt = Vt3DBuffer();
  else if (*iid == kIidDirectSound3DListener) vt = VtListener();
  else if (*iid == kIidKsPropertySet) vt = VtProps();
  else if (*iid == IID_IDirectSound || *iid == IID_IDirectSound8 || *iid == IID_IUnknown) vt = VtDevice();
  else {
    static_cast<IUnknown*>(out)->Release();
    T3R_LOG("audio: QueryInterface for an unknown interface");
    W32(a[2], 0);
    return static_cast<uint32_t>(E_NOINTERFACE);
  }
  W32(a[2], Wrap(out, vt));
  return S_OK;
}

#define SELF(T) auto* self = static_cast<T*>(Native(a[0])); if (!self) return static_cast<uint32_t>(E_POINTER)
#define HR(x) static_cast<uint32_t>(x)

// --- IDirectSound8 ---------------------------------------------------------
uint32_t VtDevice() {
  static const uint32_t vt = MakeVtable(
      "IDirectSound8",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {16, [](Ctx*, Args a) -> uint32_t {  // CreateSoundBuffer
          SELF(IDirectSound8);
          const uint32_t d = a[1];
          DSBUFFERDESC desc{};
          desc.dwSize = sizeof desc;
          desc.dwFlags = R32(d + 4);
          desc.dwBufferBytes = R32(d + 8);
          desc.lpwfxFormat = P<WAVEFORMATEX>(R32(d + 16));
          if (R32(d) >= 36) std::memcpy(&desc.guid3DAlgorithm, T3R_PTR(d + 20), 16);
          IDirectSoundBuffer* b = nullptr;
          const HRESULT hr = self->CreateSoundBuffer(&desc, &b, nullptr);
          W32(a[2], SUCCEEDED(hr) ? WrapBuffer(b, true) : 0);
          return HR(hr);
        }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->GetCaps(a.ptr<DSCAPS>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t {  // DuplicateSoundBuffer
          SELF(IDirectSound8);
          IDirectSoundBuffer* b = nullptr;
          const HRESULT hr = self->DuplicateSoundBuffer(static_cast<IDirectSoundBuffer*>(Native(a[1])), &b);
          W32(a[2], SUCCEEDED(hr) ? WrapBuffer(b, true) : 0);
          return HR(hr);
        }},
       {12, [](Ctx*, Args a) -> uint32_t {  // SetCooperativeLevel
          SELF(IDirectSound8);
          return HR(self->SetCooperativeLevel(reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(a[1]))), a[2]));
        }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->Compact()); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->GetSpeakerConfig(a.ptr<DWORD>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->SetSpeakerConfig(a[1])); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->Initialize(a.ptr<GUID>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSound8); return HR(self->VerifyCertification(a.ptr<DWORD>(1))); }}});
  return vt;
}

// --- IDirectSoundBuffer8 -----------------------------------------------------
uint32_t VtBuffer() {
  static const uint32_t vt = MakeVtable(
      "IDirectSoundBuffer8",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->GetCaps(a.ptr<DSBCAPS>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t {
          SELF(IDirectSoundBuffer);
          return HR(self->GetCurrentPosition(a.ptr<DWORD>(1), a.ptr<DWORD>(2)));
        }},
       {16, [](Ctx*, Args a) -> uint32_t {
          SELF(IDirectSoundBuffer);
          return HR(self->GetFormat(a.ptr<WAVEFORMATEX>(1), a[2], a.ptr<DWORD>(3)));
        }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->GetVolume(a.ptr<LONG>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->GetPan(a.ptr<LONG>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->GetFrequency(a.ptr<DWORD>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->GetStatus(a.ptr<DWORD>(1))); }},
       {12, [](Ctx*, Args) -> uint32_t { return HR(DSERR_ALREADYINITIALIZED); }},  // Initialize
       {32, [](Ctx*, Args a) -> uint32_t {  // Lock(offset, bytes, p1, n1, p2, n2, flags)
          SELF(IDirectSoundBuffer);
          auto* m = static_cast<Mirror*>(WrapperData(a[0]));
          if (!m || !m->guest) return HR(DSERR_INVALIDCALL);
          uint32_t offset = a[1], bytes = a[2];
          DWORD flags = a[7];
          if (flags & DSBLOCK_FROMWRITECURSOR) {
            DWORD play = 0, write = 0;
            self->GetCurrentPosition(&play, &write);
            offset = write;
          }
          if (flags & DSBLOCK_ENTIREBUFFER) {
            offset = 0;
            bytes = m->bytes;
          }
          flags &= ~(DSBLOCK_FROMWRITECURSOR | DSBLOCK_ENTIREBUFFER);
          const HRESULT hr = self->Lock(offset, bytes, &m->p1, &m->n1, &m->p2, &m->n2, flags);
          if (FAILED(hr)) return HR(hr);
          m->off1 = offset;
          if (a[3]) W32(a[3], m->p1 ? m->guest + offset : 0);
          if (a[4]) W32(a[4], m->n1);
          if (a[5]) W32(a[5], m->p2 ? m->guest : 0);
          if (a[6]) W32(a[6], m->n2);
          return HR(hr);
        }},
       {16, [](Ctx*, Args a) -> uint32_t {
          SELF(IDirectSoundBuffer);
          return HR(self->Play(a[1], a[2], a[3]));
        }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->SetCurrentPosition(a[1])); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->SetFormat(a.ptr<WAVEFORMATEX>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->SetVolume(static_cast<LONG>(a[1]))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->SetPan(static_cast<LONG>(a[1]))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->SetFrequency(a[1])); }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->Stop()); }},
       {20, [](Ctx*, Args a) -> uint32_t {  // Unlock(p1, n1, p2, n2): the written bytes go to the native buffer
          SELF(IDirectSoundBuffer);
          auto* m = static_cast<Mirror*>(WrapperData(a[0]));
          if (!m) return HR(DSERR_INVALIDCALL);
          if (m->p1) std::memcpy(m->p1, T3R_PTR(m->guest + m->off1), std::min<DWORD>(m->n1, a[2]));
          if (m->p2) std::memcpy(m->p2, T3R_PTR(m->guest), std::min<DWORD>(m->n2, a[4]));
          const HRESULT hr = self->Unlock(m->p1, m->n1, m->p2, m->n2);
          m->p1 = m->p2 = nullptr;
          return HR(hr);
        }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(IDirectSoundBuffer); return HR(self->Restore()); }},
       {16, [](Ctx*, Args) -> uint32_t { return HR(E_NOTIMPL); }},  // SetFX
       {16, [](Ctx*, Args) -> uint32_t { return HR(E_NOTIMPL); }},  // AcquireResources
       {20, [](Ctx*, Args) -> uint32_t { return HR(E_NOTIMPL); }}});  // GetObjectInPath
  return vt;
}

// --- IDirectSound3DBuffer --------------------------------------------------
uint32_t Vt3DBuffer() {
  using B = IDirectSound3DBuffer;
  static const uint32_t vt = MakeVtable(
      "IDirectSound3DBuffer",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetAllParameters(a.ptr<DS3DBUFFER>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetConeAngles(a.ptr<DWORD>(1), a.ptr<DWORD>(2))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetConeOrientation(a.ptr<D3DVECTOR>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetConeOutsideVolume(a.ptr<LONG>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetMaxDistance(a.ptr<D3DVALUE>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetMinDistance(a.ptr<D3DVALUE>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetMode(a.ptr<DWORD>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetPosition(a.ptr<D3DVECTOR>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->GetVelocity(a.ptr<D3DVECTOR>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetAllParameters(a.ptr<DS3DBUFFER>(1), a[2])); }},
       {16, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetConeAngles(a[1], a[2], a[3])); }},
       {20, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetConeOrientation(F(a[1]), F(a[2]), F(a[3]), a[4])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetConeOutsideVolume(static_cast<LONG>(a[1]), a[2])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetMaxDistance(F(a[1]), a[2])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetMinDistance(F(a[1]), a[2])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetMode(a[1], a[2])); }},
       {20, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetPosition(F(a[1]), F(a[2]), F(a[3]), a[4])); }},
       {20, [](Ctx*, Args a) -> uint32_t { SELF(B); return HR(self->SetVelocity(F(a[1]), F(a[2]), F(a[3]), a[4])); }}});
  return vt;
}

// --- IDirectSound3DListener ----------------------------------------------------
uint32_t VtListener() {
  using L = IDirectSound3DListener;
  static const uint32_t vt = MakeVtable(
      "IDirectSound3DListener",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetAllParameters(a.ptr<DS3DLISTENER>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetDistanceFactor(a.ptr<D3DVALUE>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetDopplerFactor(a.ptr<D3DVALUE>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetOrientation(a.ptr<D3DVECTOR>(1), a.ptr<D3DVECTOR>(2))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetPosition(a.ptr<D3DVECTOR>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetRolloffFactor(a.ptr<D3DVALUE>(1))); }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->GetVelocity(a.ptr<D3DVECTOR>(1))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetAllParameters(a.ptr<DS3DLISTENER>(1), a[2])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetDistanceFactor(F(a[1]), a[2])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetDopplerFactor(F(a[1]), a[2])); }},
       {32, [](Ctx*, Args a) -> uint32_t {
          SELF(L);
          return HR(self->SetOrientation(F(a[1]), F(a[2]), F(a[3]), F(a[4]), F(a[5]), F(a[6]), a[7]));
        }},
       {20, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetPosition(F(a[1]), F(a[2]), F(a[3]), a[4])); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetRolloffFactor(F(a[1]), a[2])); }},
       {20, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->SetVelocity(F(a[1]), F(a[2]), F(a[3]), a[4])); }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(L); return HR(self->CommitDeferredSettings()); }}});
  return vt;
}

// --- IKsPropertySet (EAX) ---------------------------------------------------------
uint32_t VtProps() {
  static const uint32_t vt = MakeVtable(
      "IKsPropertySet",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {32, [](Ctx*, Args a) -> uint32_t {  // Get(set, id, inst, instLen, data, len, returned)
          void* self = Native(a[0]);
          if (!self) return HR(E_POINTER);
          ULONG got = 0;
          const HRESULT hr = CallNative<HRESULT>(self, 3, a.ptr<GUID>(1), static_cast<ULONG>(a[2]), a.ptr<void>(3),
                                                 static_cast<ULONG>(a[4]), a.ptr<void>(5), static_cast<ULONG>(a[6]), &got);
          if (a[7]) W32(a[7], got);
          return HR(hr);
        }},
       {28, [](Ctx*, Args a) -> uint32_t {  // Set(set, id, inst, instLen, data, len)
          void* self = Native(a[0]);
          if (!self) return HR(E_POINTER);
          return HR(CallNative<HRESULT>(self, 4, a.ptr<GUID>(1), static_cast<ULONG>(a[2]), a.ptr<void>(3),
                                        static_cast<ULONG>(a[4]), a.ptr<void>(5), static_cast<ULONG>(a[6])));
        }},
       {16, [](Ctx*, Args a) -> uint32_t {  // QuerySupport(set, id, support)
          void* self = Native(a[0]);
          if (!self) return HR(E_POINTER);
          return HR(CallNative<HRESULT>(self, 5, a.ptr<GUID>(1), static_cast<ULONG>(a[2]), a.ptr<ULONG>(3)));
        }}});
  return vt;
}

}  // namespace

HLE_ORDINAL(eax, 6, 3) {  // EAXDirectSoundCreate8(guid, out, outer)
  if (a[1]) W32(a[1], 0);
  if (!Load()) return HR(DSERR_NODRIVER);
  using Create = HRESULT(WINAPI*)(LPCGUID, LPDIRECTSOUND8*, LPUNKNOWN);
  auto create = reinterpret_cast<Create>(GetProcAddress(g_dsound, "DirectSoundCreate8"));
  IDirectSound8* ds = nullptr;
  const HRESULT hr = create ? create(a.ptr<GUID>(0), &ds, nullptr) : DSERR_NODRIVER;
  T3R_LOG("audio: DirectSoundCreate8 -> %08lX", hr);
  if (SUCCEEDED(hr) && a[1]) W32(a[1], Wrap(ds, VtDevice()));
  return HR(hr);
}

HLE_ORDINAL(DSOUND, 2, 2) {  // DirectSoundEnumerateA(callback, context)
  if (!Load()) return HR(DSERR_NODRIVER);
  using Enumerate = HRESULT(WINAPI*)(LPDSENUMCALLBACKA, LPVOID);
  auto enumerate = reinterpret_cast<Enumerate>(GetProcAddress(g_dsound, "DirectSoundEnumerateA"));
  if (!enumerate) return HR(DSERR_NODRIVER);
  struct Device {
    bool hasGuid;
    GUID guid;
    std::string desc, module;
  };
  std::vector<Device> devices;
  enumerate(
      [](LPGUID g, LPCSTR d, LPCSTR m, LPVOID p) -> BOOL {
        static_cast<std::vector<Device>*>(p)->push_back({g != nullptr, g ? *g : GUID{}, d ? d : "", m ? m : ""});
        return TRUE;
      },
      &devices);
  for (const Device& d : devices) {
    // The callback's arguments in guest memory, below the guest stack.
    Ctx* cc = Current();
    const uint32_t esp = cc->esp;
    cc->esp = (cc->esp - 16 - static_cast<uint32_t>(d.desc.size() + d.module.size()) - 2 - 16) & ~15u;
    const uint32_t g = cc->esp, desc = g + 16, module = desc + static_cast<uint32_t>(d.desc.size()) + 1;
    std::memcpy(T3R_PTR(g), &d.guid, 16);
    std::memcpy(T3R_PTR(desc), d.desc.c_str(), d.desc.size() + 1);
    std::memcpy(T3R_PTR(module), d.module.c_str(), d.module.size() + 1);
    const uint32_t more = CallGuest(a[0], {d.hasGuid ? g : 0u, desc, module, a[1]});
    cc->esp = esp;
    if (!more) break;
  }
  return DS_OK;
}

// Between runs: the sound devices the game left. A device frees its buffers
// with itself (and the game may have released a device and kept its buffers'
// wrappers), so buffers and their other interfaces are only forgotten.
void ReleaseSoundLeftovers() {
  for (uint32_t vt : {VtBuffer(), Vt3DBuffer(), VtListener(), VtProps()}) ReleaseLeftovers(vt, [](void*) { return false; });
  const unsigned devices = ReleaseLeftovers(VtDevice());
  if (devices) T3R_LOG("restart: released %u sound device(s) the game left", devices);
}

}  // namespace t3r::hle
