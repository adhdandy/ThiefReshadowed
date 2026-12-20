// DirectInput 8 for the compatibility layer: the system keyboard and mouse,
// fed by the platform's input (user.cpp hands every key, button, wheel turn
// and relative motion here as well as to the windows, as Windows does).
//
// A device has fixed objects (the keyboard: 256 keys by DIK code; the mouse:
// X, Y and Z axes and 8 buttons). SetDataFormat maps the caller's format
// onto them the way DirectInput does (by GUID, type and instance, first fit),
// which gives each object its offset for GetDeviceState and GetDeviceData.
#include <windows.h>
#include <dinput.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include "common/log.h"
#include "platform/win32/platform.h"

namespace {

std::mutex g_lock;

struct Object {
  const GUID* type;
  DWORD didft;     // DIDFT_RELAXIS or DIDFT_PSHBUTTON, with the instance
  DWORD ofs = ~0u;  // in the caller's format, ~0 when not in it
};

struct Device;
std::vector<Device*> g_devices;  // under g_lock

struct Device final : IDirectInputDevice8A {
  std::atomic<ULONG> refs{1};
  bool mouse;
  bool acquired = false;
  std::vector<Object> objects;
  DWORD dataSize = 0;
  DWORD bufferSize = 0;
  HANDLE event = nullptr;
  std::deque<DIDEVICEOBJECTDATA> queue;
  bool overflow = false;
  // State: keys/buttons 0x80 when down; the mouse's axes accumulate.
  uint8_t keys[256] = {};
  LONG axes[3] = {};

  explicit Device(bool isMouse) : mouse(isMouse) {
    if (mouse) {
      objects.push_back({&GUID_XAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(0)});
      objects.push_back({&GUID_YAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(1)});
      objects.push_back({&GUID_ZAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(2)});
      for (int i = 0; i < 8; ++i) objects.push_back({&GUID_Button, DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(i)});
    } else {
      for (int i = 0; i < 256; ++i) objects.push_back({&GUID_Key, DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(i)});
    }
    std::lock_guard<std::mutex> lock(g_lock);
    g_devices.push_back(this);
  }
  ~Device() {
    std::lock_guard<std::mutex> lock(g_lock);
    g_devices.erase(std::remove(g_devices.begin(), g_devices.end(), this), g_devices.end());
  }

  // An input on object i (under g_lock).
  void Input(size_t i, DWORD value) {
    if (i >= objects.size()) return;
    if (mouse && i < 3) axes[i] += static_cast<LONG>(value);
    else if (mouse) keys[i - 3] = static_cast<uint8_t>(value);
    else keys[i] = static_cast<uint8_t>(value);
    if (!acquired || objects[i].ofs == ~0u || !bufferSize) return;
    static DWORD sequence = 1;
    if (queue.size() >= bufferSize) {
      queue.pop_front();
      overflow = true;
    }
    queue.push_back({objects[i].ofs, value, GetTickCount(), sequence++, 0});
    if (event) SetEvent(event);
  }

  HRESULT QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    if (iid == IID_IUnknown || iid == IID_IDirectInputDevice8A) {
      *out = this;
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG AddRef() override { return ++refs; }
  ULONG Release() override {
    const ULONG n = --refs;
    if (!n) delete this;
    return n;
  }
  HRESULT GetCapabilities(LPDIDEVCAPS caps) override {
    if (!caps) return DIERR_INVALIDPARAM;
    const DWORD size = caps->dwSize;
    std::memset(caps, 0, sizeof *caps);
    caps->dwSize = size;
    caps->dwFlags = DIDC_ATTACHED;
    caps->dwDevType = mouse ? DI8DEVTYPE_MOUSE | (1 << 8) : DI8DEVTYPE_KEYBOARD | (4 << 8);
    caps->dwAxes = mouse ? 3 : 0;
    caps->dwButtons = mouse ? 8 : 256;
    return DI_OK;
  }
  void Describe(size_t i, LPDIDEVICEOBJECTINSTANCEA o) const {
    std::memset(o, 0, sizeof *o);
    o->dwSize = sizeof *o;
    o->guidType = *objects[i].type;
    o->dwOfs = objects[i].ofs == ~0u ? static_cast<DWORD>(i) : objects[i].ofs;
    o->dwType = objects[i].didft;
    static const char* kAxes[3] = {"X-axis", "Y-axis", "Wheel"};
    if (mouse && i < 3) std::strcpy(o->tszName, kAxes[i]);
    else if (mouse) std::snprintf(o->tszName, sizeof o->tszName, "Button %d", static_cast<int>(i - 3));
    else std::snprintf(o->tszName, sizeof o->tszName, "Key %02X", static_cast<unsigned>(i));
  }
  HRESULT EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref, DWORD flags) override {
    if (!cb) return DIERR_INVALIDPARAM;
    const DWORD types = flags & 0xFF;
    for (size_t i = 0; i < objects.size(); ++i) {
      if (types && !(objects[i].didft & types)) continue;
      DIDEVICEOBJECTINSTANCEA o;
      Describe(i, &o);
      if (cb(&o, ref) == DIENUM_STOP) break;
    }
    return DI_OK;
  }
  // MAKEDIPROP(n) is the "address" n, not a GUID: hidden from the optimiser,
  // which may assume a GUID's address is never 1 and drop the comparisons.
  static uintptr_t PropId(REFGUID g) {
    uintptr_t v = reinterpret_cast<uintptr_t>(&g);
    asm volatile("" : "+r"(v));
    return v;
  }
  HRESULT GetProperty(REFGUID prop, LPDIPROPHEADER h) override {
    if (!h) return DIERR_INVALIDPARAM;
    switch (PropId(prop)) {
      case 1:  // DIPROP_BUFFERSIZE
        reinterpret_cast<DIPROPDWORD*>(h)->dwData = bufferSize;
        return DI_OK;
      case 2:  // DIPROP_AXISMODE
        reinterpret_cast<DIPROPDWORD*>(h)->dwData = DIPROPAXISMODE_REL;
        return DI_OK;
      case 3:  // DIPROP_GRANULARITY: the wheel moves in notches
        reinterpret_cast<DIPROPDWORD*>(h)->dwData = mouse && h->dwHow == DIPH_BYOFFSET && h->dwObj == DIMOFS_Z ? 120 : 1;
        return DI_OK;
      default:
        return DIERR_UNSUPPORTED;
    }
  }
  HRESULT SetProperty(REFGUID prop, LPCDIPROPHEADER h) override {
    if (!h) return DIERR_INVALIDPARAM;
    if (PropId(prop) == 1) {
      std::lock_guard<std::mutex> lock(g_lock);
      bufferSize = std::min<DWORD>(reinterpret_cast<const DIPROPDWORD*>(h)->dwData, 4096);
      return DI_OK;
    }
    return PropId(prop) < 0x10000 ? DI_OK : DIERR_UNSUPPORTED;
  }
  HRESULT Acquire() override {
    std::lock_guard<std::mutex> lock(g_lock);
    if (!dataSize) return DIERR_INVALIDPARAM;  // no data format yet
    if (acquired) return S_FALSE;
    acquired = true;
    queue.clear();
    axes[0] = axes[1] = axes[2] = 0;
    return DI_OK;
  }
  HRESULT Unacquire() override {
    std::lock_guard<std::mutex> lock(g_lock);
    if (!acquired) return S_FALSE;  // DI_NOEFFECT
    acquired = false;
    return DI_OK;
  }
  HRESULT GetDeviceState(DWORD size, LPVOID out) override {
    std::lock_guard<std::mutex> lock(g_lock);
    if (!acquired) return DIERR_NOTACQUIRED;
    if (!out || size != dataSize) return DIERR_INVALIDPARAM;
    auto* p = static_cast<uint8_t*>(out);
    std::memset(p, 0, size);
    for (size_t i = 0; i < objects.size(); ++i) {
      const DWORD ofs = objects[i].ofs;
      if (ofs == ~0u) continue;
      if (mouse && i < 3) {
        if (ofs + 4 <= size) std::memcpy(p + ofs, &axes[i], 4);
        axes[i] = 0;  // relative: the motion since the last read
      } else if (ofs < size) {
        p[ofs] = mouse ? keys[i - 3] : keys[i];
      }
    }
    return DI_OK;
  }
  HRESULT GetDeviceData(DWORD objSize, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override {
    if (!count) return DIERR_INVALIDPARAM;
    std::lock_guard<std::mutex> lock(g_lock);
    if (!acquired) return DIERR_NOTACQUIRED;
    if (!bufferSize) return DIERR_NOTACQUIRED;  // DIERR_NOTBUFFERED
    const bool peek = flags & DIGDD_PEEK;
    DWORD n = 0;
    if (!data) {
      n = std::min<DWORD>(*count, static_cast<DWORD>(queue.size()));
      if (!peek) queue.erase(queue.begin(), queue.begin() + n);
    } else {
      for (; n < *count && n < queue.size(); ++n) {
        DIDEVICEOBJECTDATA d = queue[n];
        std::memcpy(reinterpret_cast<uint8_t*>(data) + n * objSize, &d, std::min<DWORD>(objSize, sizeof d));
      }
      if (!peek) queue.erase(queue.begin(), queue.begin() + n);
    }
    *count = n;
    const bool over = overflow;
    if (!peek) overflow = false;
    return over ? DI_BUFFEROVERFLOW : DI_OK;
  }
  HRESULT SetDataFormat(LPCDIDATAFORMAT f) override {
    if (!f || !f->rgodf) return DIERR_INVALIDPARAM;
    std::lock_guard<std::mutex> lock(g_lock);
    if (acquired) return DIERR_ACQUIRED;
    for (Object& o : objects) o.ofs = ~0u;
    for (DWORD k = 0; k < f->dwNumObjs; ++k) {
      const DIOBJECTDATAFORMAT& want = f->rgodf[k];
      const WORD inst = DIDFT_GETINSTANCE(want.dwType);
      for (Object& o : objects) {
        if (o.ofs != ~0u) continue;
        if (want.pguid && *want.pguid != *o.type) continue;
        if ((want.dwType & 0xFF) && !(want.dwType & o.didft & 0xFF)) continue;
        if (inst != 0xFFFF && inst != DIDFT_GETINSTANCE(o.didft)) continue;
        o.ofs = want.dwOfs;
        break;
      }
    }
    dataSize = f->dwDataSize;
    return DI_OK;
  }
  HRESULT SetEventNotification(HANDLE e) override {
    std::lock_guard<std::mutex> lock(g_lock);
    event = e;
    return DI_OK;
  }
  HRESULT SetCooperativeLevel(HWND, DWORD) override { return DI_OK; }
  HRESULT GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA out, DWORD obj, DWORD how) override {
    if (!out) return DIERR_INVALIDPARAM;
    for (size_t i = 0; i < objects.size(); ++i)
      if ((how == DIPH_BYOFFSET && objects[i].ofs == obj) || (how == DIPH_BYID && objects[i].didft == obj)) {
        Describe(i, out);
        return DI_OK;
      }
    return DIERR_OBJECTNOTFOUND;
  }
  HRESULT GetDeviceInfo(LPDIDEVICEINSTANCEA out) override;
  HRESULT RunControlPanel(HWND, DWORD) override { return DI_OK; }
  HRESULT Initialize(HINSTANCE, DWORD, REFGUID) override { return DI_OK; }
  HRESULT Poll() override { return S_FALSE; }  // DI_NOEFFECT: not a polled device
};

void Instance(bool mouse, LPDIDEVICEINSTANCEA d) {
  std::memset(d, 0, sizeof *d);
  d->dwSize = sizeof *d;
  d->guidInstance = d->guidProduct = mouse ? GUID_SysMouse : GUID_SysKeyboard;
  d->dwDevType = mouse ? DI8DEVTYPE_MOUSE | (1 << 8) : DI8DEVTYPE_KEYBOARD | (4 << 8);
  std::strcpy(d->tszInstanceName, mouse ? "Mouse" : "Keyboard");
  std::strcpy(d->tszProductName, mouse ? "Mouse" : "Keyboard");
  d->wUsagePage = 1;
  d->wUsage = mouse ? 2 : 6;
}
HRESULT Device::GetDeviceInfo(LPDIDEVICEINSTANCEA out) {
  if (!out) return DIERR_INVALIDPARAM;
  Instance(mouse, out);
  return DI_OK;
}

struct Input final : IDirectInput8A {
  std::atomic<ULONG> refs{1};
  HRESULT QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    if (iid == IID_IUnknown || iid == IID_IDirectInput8A) {
      *out = this;
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG AddRef() override { return ++refs; }
  ULONG Release() override {
    const ULONG n = --refs;
    if (!n) delete this;
    return n;
  }
  HRESULT CreateDevice(REFGUID guid, IDirectInputDevice8A** out, LPUNKNOWN) override {
    if (!out) return DIERR_INVALIDPARAM;
    *out = nullptr;
    if (guid == GUID_SysMouse) *out = new Device(true);
    else if (guid == GUID_SysKeyboard) *out = new Device(false);
    else return DIERR_DEVICENOTREG;
    return DI_OK;
  }
  HRESULT EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKA cb, LPVOID ref, DWORD) override {
    if (!cb) return DIERR_INVALIDPARAM;
    DIDEVICEINSTANCEA d;
    const DWORD cls = type & 0xFF;
    if (cls == DI8DEVCLASS_ALL || cls == DI8DEVCLASS_POINTER || cls == DI8DEVTYPE_MOUSE) {
      Instance(true, &d);
      if (cb(&d, ref) == DIENUM_STOP) return DI_OK;
    }
    if (cls == DI8DEVCLASS_ALL || cls == DI8DEVCLASS_KEYBOARD || cls == DI8DEVTYPE_KEYBOARD) {
      Instance(false, &d);
      cb(&d, ref);
    }
    return DI_OK;  // game controllers come through gamepad.cpp, not DirectInput
  }
  HRESULT GetDeviceStatus(REFGUID guid) override {
    return guid == GUID_SysMouse || guid == GUID_SysKeyboard ? DI_OK : DI_NOTATTACHED;
  }
  HRESULT RunControlPanel(HWND, DWORD) override { return DI_OK; }
  HRESULT Initialize(HINSTANCE, DWORD) override { return DI_OK; }
  HRESULT FindDevice(REFGUID, LPCSTR, LPGUID) override { return DIERR_DEVICENOTREG; }
};

}  // namespace

HRESULT DirectInput8Create(HINSTANCE, DWORD, REFIID iid, LPVOID* out, LPUNKNOWN) {
  if (!out) return DIERR_INVALIDPARAM;
  *out = nullptr;
  if (iid != IID_IDirectInput8A && iid != IID_IUnknown) return DIERR_NOINTERFACE;
  *out = static_cast<IDirectInput8A*>(new Input);
  return DI_OK;
}

namespace t3r::win32 {
void DirectInputKey(int dik, bool down) {
  std::lock_guard<std::mutex> lock(g_lock);
  for (Device* d : g_devices)
    if (!d->mouse) d->Input(static_cast<size_t>(dik & 0xFF), down ? 0x80 : 0);
}
void DirectInputMouse(int dx, int dy, int dz) {
  std::lock_guard<std::mutex> lock(g_lock);
  for (Device* d : g_devices)
    if (d->mouse) {
      if (dx) d->Input(0, static_cast<DWORD>(dx));
      if (dy) d->Input(1, static_cast<DWORD>(dy));
      if (dz) d->Input(2, static_cast<DWORD>(dz));
    }
}
void DirectInputButton(int button, bool down) {
  std::lock_guard<std::mutex> lock(g_lock);
  for (Device* d : g_devices)
    if (d->mouse) d->Input(3 + static_cast<size_t>(button & 7), down ? 0x80 : 0);
}
}  // namespace t3r::win32
