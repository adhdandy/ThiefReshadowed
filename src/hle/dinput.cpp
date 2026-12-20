// DirectInput 8 for the 64-bit host: guest wrappers (com.h) of the system's
// 64-bit DirectInput 8 objects.
//
// What differs between the 32- and 64-bit structures is converted here: the
// data format (it holds pointers), buffered data (DIDEVICEOBJECTDATA has a
// pointer-sized uAppData) and property ids (MAKEDIPROP values, not pointers).
// Enumeration callbacks get their structures in guest memory.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

#include <vector>

#include "common/log.h"
#include "hle/com.h"
#include "hle/joystick.h"

namespace t3r::hle {
namespace {

#define SELF(T) auto* self = static_cast<T*>(Native(a[0])); if (!self) return static_cast<uint32_t>(E_POINTER)
#define HR(x) static_cast<uint32_t>(x)

HWND Window(uint32_t h) { return reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(h))); }
template <typename T>
T* P(uint32_t a) {
  return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
}
// A property id: MAKEDIPROP(n) below 0x10000, else a GUID in guest memory.
const GUID& Prop(uint32_t g) {
  return g < 0x10000 ? *reinterpret_cast<const GUID*>(static_cast<uintptr_t>(g)) : *P<const GUID>(g);
}

// Calls a guest enumeration callback with a copy of `data` on the guest stack.
template <typename T>
BOOL CallBack(uint32_t fn, const T& data, uint32_t ref) {
  Ctx* c = Current();
  const uint32_t esp = c->esp;
  c->esp = (c->esp - sizeof(T) - 16) & ~15u;
  const uint32_t g = c->esp;
  std::memcpy(T3R_PTR(g), &data, sizeof(T));
  const uint32_t more = CallGuest(fn, {g, ref});
  c->esp = esp;
  return more ? DIENUM_CONTINUE : DIENUM_STOP;
}

uint32_t VtInput(), VtDevice();

uint32_t AddRef(Ctx*, Args a) {
  void* n = Native(a[0]);
  return n ? CallNative<ULONG>(n, 1) : 0;
}
uint32_t Release(Ctx*, Args a) { return ReleaseWrapper(a[0]); }
uint32_t QueryInterface(Ctx*, Args a) {
  void* n = Native(a[0]);
  if (!n || !a[2]) return HR(E_POINTER);
  void* out = nullptr;
  const HRESULT hr = CallNative<HRESULT>(n, 0, P<const GUID>(a[1]), &out);
  if (FAILED(hr) || !out) {
    W32(a[2], 0);
    return HR(hr);
  }
  if (out != n) {
    static_cast<IUnknown*>(out)->Release();
    T3R_LOG("dinput: QueryInterface for another interface");
    W32(a[2], 0);
    return HR(E_NOINTERFACE);
  }
  W32(a[2], a[0]);
  return HR(hr);
}

uint32_t VtInput() {
  static const uint32_t vt = MakeVtable(
      "IDirectInput8A",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {16, [](Ctx*, Args a) -> uint32_t {  // CreateDevice(guid, device, outer)
          SELF(IDirectInput8A);
          if (a[1] && a[2] && IsGameController(T3R_PTR(a[1]))) {
            W32(a[2], GameController());
            return HR(DI_OK);
          }
          IDirectInputDevice8A* d = nullptr;
          const HRESULT hr = self->CreateDevice(*P<const GUID>(a[1]), &d, nullptr);
          if (a[2]) W32(a[2], SUCCEEDED(hr) ? Wrap(d, VtDevice(), true) : 0);
          return HR(hr);
        }},
       {20, [](Ctx*, Args a) -> uint32_t {  // EnumDevices(type, callback, ref, flags)
          SELF(IDirectInput8A);
          if (a[1] == DI8DEVCLASS_GAMECTRL) {  // the host's controller (joystick.cpp), not the system's
            DIDEVICEINSTANCEA pad;
            DescribeGameController(&pad);
            CallBack(a[2], pad, a[3]);
            return HR(DI_OK);
          }
          std::vector<DIDEVICEINSTANCEA> found;
          const HRESULT hr = self->EnumDevices(
              a[1],
              [](LPCDIDEVICEINSTANCEA d, LPVOID p) -> BOOL {
                static_cast<std::vector<DIDEVICEINSTANCEA>*>(p)->push_back(*d);
                return DIENUM_CONTINUE;
              },
              &found, a[4]);
          for (const DIDEVICEINSTANCEA& d : found)
            if (CallBack(a[2], d, a[3]) == DIENUM_STOP) break;
          return HR(hr);
        }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(IDirectInput8A); return HR(self->GetDeviceStatus(*P<const GUID>(a[1]))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(IDirectInput8A); return HR(self->RunControlPanel(Window(a[1]), a[2])); }},
       {12, [](Ctx*, Args) -> uint32_t { return HR(DI_OK); }},  // Initialize: done by DirectInput8Create
       {16, [](Ctx*, Args a) -> uint32_t {
          SELF(IDirectInput8A);
          return HR(self->FindDevice(*P<const GUID>(a[1]), a.str(2), P<GUID>(a[3])));
        }},
       {24, [](Ctx*, Args) -> uint32_t { return HR(DIERR_UNSUPPORTED); }},  // EnumDevicesBySemantics
       {20, [](Ctx*, Args) -> uint32_t { return HR(DIERR_UNSUPPORTED); }}});  // ConfigureDevices
  return vt;
}

uint32_t Unsupported(Ctx*, Args) { return HR(DIERR_UNSUPPORTED); }

uint32_t VtDevice() {
  using D = IDirectInputDevice8A;
  static const uint32_t vt = MakeVtable(
      "IDirectInputDevice8A",
      {{12, &QueryInterface},
       {4, &AddRef},
       {4, &Release},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->GetCapabilities(P<DIDEVCAPS>(a[1]))); }},
       {16, [](Ctx*, Args a) -> uint32_t {  // EnumObjects(callback, ref, flags)
          SELF(D);
          std::vector<DIDEVICEOBJECTINSTANCEA> found;
          const HRESULT hr = self->EnumObjects(
              [](LPCDIDEVICEOBJECTINSTANCEA o, LPVOID p) -> BOOL {
                static_cast<std::vector<DIDEVICEOBJECTINSTANCEA>*>(p)->push_back(*o);
                return DIENUM_CONTINUE;
              },
              &found, a[3]);
          for (const DIDEVICEOBJECTINSTANCEA& o : found)
            if (CallBack(a[1], o, a[2]) == DIENUM_STOP) break;
          return HR(hr);
        }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->GetProperty(Prop(a[1]), P<DIPROPHEADER>(a[2]))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->SetProperty(Prop(a[1]), P<DIPROPHEADER>(a[2]))); }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->Acquire()); }},
       {4, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->Unacquire()); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->GetDeviceState(a[1], P<void>(a[2]))); }},
       {20, [](Ctx*, Args a) -> uint32_t {  // GetDeviceData(size, data, count, flags)
          SELF(D);
          const uint32_t size = a[1];
          DWORD n = a[3] ? R32(a[3]) : 0;
          std::vector<DIDEVICEOBJECTDATA> data(a[2] ? n : 0);
          const HRESULT hr = self->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), a[2] ? data.data() : nullptr, &n, a[4]);
          if (a[2] && SUCCEEDED(hr))
            for (DWORD i = 0; i < n; ++i) {
              const uint32_t g = a[2] + i * size;
              W32(g, data[i].dwOfs), W32(g + 4, data[i].dwData), W32(g + 8, data[i].dwTimeStamp);
              W32(g + 12, data[i].dwSequence);
              if (size >= 20) W32(g + 16, static_cast<uint32_t>(data[i].uAppData));
            }
          // The mouse's reads (not peeks) that come back empty get the
          // controller's look motion, one event at a time (gamepad.cpp).
          constexpr uint32_t kGameMouse = 0x10FF71C0u;  // the game's mouse device (guest global)
          if (a[0] == R32(kGameMouse) && SUCCEEDED(hr) && a[2] && n == 0 && R32(a[3]) > 0 && !(a[4] & 1) &&
              size >= 16) {
            uint32_t ofs, value, time, sequence;
            if (TakePadMotion(&ofs, &value, &time, &sequence)) {
              W32(a[2], ofs), W32(a[2] + 4, value), W32(a[2] + 8, time), W32(a[2] + 12, sequence);
              if (size >= 20) W32(a[2] + 16, 0);
              n = 1;
            }
          }
          if (a[3]) W32(a[3], n);
          return HR(hr);
        }},
       {8, [](Ctx*, Args a) -> uint32_t {  // SetDataFormat: the object formats hold GUID pointers
          SELF(D);
          const uint32_t g = a[1];
          DIDATAFORMAT f{sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), R32(g + 8), R32(g + 12), R32(g + 16), nullptr};
          std::vector<DIOBJECTDATAFORMAT> objects(f.dwNumObjs);
          for (DWORD i = 0; i < f.dwNumObjs; ++i) {
            const uint32_t o = R32(g + 20) + i * R32(g + 4);
            objects[i] = {P<const GUID>(R32(o)), R32(o + 4), R32(o + 8), R32(o + 12)};
          }
          f.rgodf = objects.data();
          return HR(self->SetDataFormat(&f));
        }},
       {8, [](Ctx*, Args a) -> uint32_t {
          SELF(D);
          return HR(self->SetEventNotification(reinterpret_cast<HANDLE>(static_cast<intptr_t>(static_cast<int32_t>(a[1])))));
        }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->SetCooperativeLevel(Window(a[1]), a[2])); }},
       {16, [](Ctx*, Args a) -> uint32_t {
          SELF(D);
          return HR(self->GetObjectInfo(P<DIDEVICEOBJECTINSTANCEA>(a[1]), a[2], a[3]));
        }},
       {8, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->GetDeviceInfo(P<DIDEVICEINSTANCEA>(a[1]))); }},
       {12, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->RunControlPanel(Window(a[1]), a[2])); }},
       {16, [](Ctx*, Args) -> uint32_t { return HR(DI_OK); }},  // Initialize
       {20, &Unsupported},                                      // CreateEffect
       {16, &Unsupported},                                      // EnumEffects
       {12, &Unsupported},                                      // GetEffectInfo
       {8, &Unsupported},                                       // GetForceFeedbackState
       {8, &Unsupported},                                       // SendForceFeedbackCommand
       {16, &Unsupported},                                      // EnumCreatedEffectObjects
       {8, &Unsupported},                                       // Escape
       {4, [](Ctx*, Args a) -> uint32_t { SELF(D); return HR(self->Poll()); }},
       {20, &Unsupported},  // SendDeviceData
       {20, &Unsupported},  // EnumEffectsInFile
       {20, &Unsupported},  // WriteEffectToFile
       {16, &Unsupported},  // BuildActionMap
       {16, &Unsupported},  // SetActionMap
       {8, &Unsupported}});  // GetImageInfo
  return vt;
}

}  // namespace

HLE_IMPORT(DINPUT8, DirectInput8Create, 5) {  // (instance, version, iid, out, outer)
  IDirectInput8A* di = nullptr;
  // DirectInput checks the instance: the guest image base is not a module.
  const HRESULT hr = DirectInput8Create(GetModuleHandleW(nullptr), a[1], IID_IDirectInput8A,
                                        reinterpret_cast<void**>(&di), nullptr);
  T3R_LOG("DirectInput8Create(version %X) -> %08lX", a[1], hr);
  if (a[3]) W32(a[3], SUCCEEDED(hr) ? Wrap(di, VtInput(), true) : 0);
  return HR(hr);
}

// Between runs: the input devices the game left, then DirectInput.
void ReleaseInputLeftovers() {
  const unsigned devices = ReleaseLeftovers(VtDevice());
  const unsigned inputs = ReleaseLeftovers(VtInput());
  if (devices || inputs) T3R_LOG("restart: released %u input device(s), %u DirectInput", devices, inputs);
}

}  // namespace t3r::hle
