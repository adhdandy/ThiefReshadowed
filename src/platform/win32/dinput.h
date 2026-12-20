#pragma once
// DirectInput 8 (keyboard and mouse) for the compatibility layer: the
// interfaces hle/dinput.cpp uses, implemented in platform/win32/dinput.cpp
// over the platform's input (t3r::win32::PostKey etc.).
#include <windows.h>

#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif

#define DI_OK S_OK
#define DI_NOTATTACHED S_FALSE
#define DI_BUFFEROVERFLOW S_FALSE
#define DI_PROPNOEFFECT S_FALSE
#define DIERR_INVALIDPARAM E_INVALIDARG
#define DIERR_NOINTERFACE E_NOINTERFACE
#define DIERR_GENERIC E_FAIL
#define DIERR_UNSUPPORTED E_NOTIMPL
#define DIERR_NOTACQUIRED ((HRESULT)0x8007000C)
#define DIERR_INPUTLOST ((HRESULT)0x8007001E)
#define DIERR_DEVICENOTREG ((HRESULT)0x80040154)
#define DIERR_NOTFOUND ((HRESULT)0x80070002)
#define DIERR_OBJECTNOTFOUND DIERR_NOTFOUND
#define DIERR_ACQUIRED ((HRESULT)0x800700AA)
#define DIENUM_STOP 0
#define DIENUM_CONTINUE 1

#define DI8DEVCLASS_ALL 0
#define DI8DEVCLASS_DEVICE 1
#define DI8DEVCLASS_POINTER 2
#define DI8DEVCLASS_KEYBOARD 3
#define DI8DEVCLASS_GAMECTRL 4
#define DI8DEVTYPE_MOUSE 0x12
#define DI8DEVTYPE_KEYBOARD 0x13
#define DIEDFL_ALLDEVICES 0
#define DIEDFL_ATTACHEDONLY 1

#define DIDFT_ALL 0x00000000
#define DIDFT_RELAXIS 0x00000001
#define DIDFT_ABSAXIS 0x00000002
#define DIDFT_AXIS 0x00000003
#define DIDFT_PSHBUTTON 0x00000004
#define DIDFT_TGLBUTTON 0x00000008
#define DIDFT_BUTTON 0x0000000C
#define DIDFT_POV 0x00000010
#define DIDFT_INSTANCEMASK 0x00FFFF00
#define DIDFT_ANYINSTANCE 0x00FFFF00
#define DIDFT_MAKEINSTANCE(n) ((DWORD)(WORD)(n) << 8)
#define DIDFT_GETINSTANCE(n) LOWORD((n) >> 8)
#define DIDFT_OPTIONAL 0x80000000
#define DIDF_ABSAXIS 1
#define DIDF_RELAXIS 2
#define DIDC_ATTACHED 1
#define DIDC_FORCEFEEDBACK 0x00000100
#define DI8DEVTYPE_GAMEPAD 0x15
#define DIEGES_PLAYING 0x00000001
#define DIPH_DEVICE 0
#define DIPH_BYOFFSET 1
#define DIPH_BYID 2
#define DIGDD_PEEK 1
#define DISCL_EXCLUSIVE 1
#define DISCL_NONEXCLUSIVE 2
#define DISCL_FOREGROUND 4
#define DISCL_BACKGROUND 8
#define DISCL_NOWINKEY 16
#define DIPROPAXISMODE_ABS 0
#define DIPROPAXISMODE_REL 1
#define MAKEDIPROP(prop) (*(const GUID*)(prop))
#define DIPROP_BUFFERSIZE MAKEDIPROP(1)
#define DIPROP_AXISMODE MAKEDIPROP(2)
#define DIPROP_GRANULARITY MAKEDIPROP(3)
#define DIPROP_RANGE MAKEDIPROP(4)

#define DIMOFS_X 0
#define DIMOFS_Y 4
#define DIMOFS_Z 8
#define DIMOFS_BUTTON0 12

typedef struct DIDEVICEINSTANCEA {
  DWORD dwSize;
  GUID guidInstance, guidProduct;
  DWORD dwDevType;
  CHAR tszInstanceName[MAX_PATH], tszProductName[MAX_PATH];
  GUID guidFFDriver;
  WORD wUsagePage, wUsage;
} DIDEVICEINSTANCEA, *LPDIDEVICEINSTANCEA;
typedef const DIDEVICEINSTANCEA* LPCDIDEVICEINSTANCEA;
typedef struct DIDEVICEOBJECTINSTANCEA {
  DWORD dwSize;
  GUID guidType;
  DWORD dwOfs, dwType, dwFlags;
  CHAR tszName[MAX_PATH];
  DWORD dwFFMaxForce, dwFFForceResolution;
  WORD wCollectionNumber, wDesignatorIndex, wUsagePage, wUsage;
  DWORD dwDimension;
  WORD wExponent, wReserved;
} DIDEVICEOBJECTINSTANCEA, *LPDIDEVICEOBJECTINSTANCEA;
typedef const DIDEVICEOBJECTINSTANCEA* LPCDIDEVICEOBJECTINSTANCEA;
struct DIJOYSTATE {
  LONG lX, lY, lZ, lRx, lRy, lRz;
  LONG rglSlider[2];
  DWORD rgdwPOV[4];
  BYTE rgbButtons[32];
};
typedef struct DIDEVCAPS {
  DWORD dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs, dwFFSamplePeriod, dwFFMinTimeResolution,
      dwFirmwareRevision, dwHardwareRevision, dwFFDriverVersion;
} DIDEVCAPS, *LPDIDEVCAPS;
typedef struct _DIOBJECTDATAFORMAT {
  const GUID* pguid;
  DWORD dwOfs, dwType, dwFlags;
} DIOBJECTDATAFORMAT, *LPDIOBJECTDATAFORMAT;
typedef struct _DIDATAFORMAT {
  DWORD dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs;
  LPDIOBJECTDATAFORMAT rgodf;
} DIDATAFORMAT, *LPDIDATAFORMAT;
typedef const DIDATAFORMAT* LPCDIDATAFORMAT;
typedef struct DIDEVICEOBJECTDATA {
  DWORD dwOfs, dwData, dwTimeStamp, dwSequence;
  UINT_PTR uAppData;
} DIDEVICEOBJECTDATA, *LPDIDEVICEOBJECTDATA;
typedef struct DIPROPHEADER {
  DWORD dwSize, dwHeaderSize, dwObj, dwHow;
} DIPROPHEADER, *LPDIPROPHEADER;
typedef const DIPROPHEADER* LPCDIPROPHEADER;
typedef struct DIPROPDWORD {
  DIPROPHEADER diph;
  DWORD dwData;
} DIPROPDWORD;
typedef struct DIPROPRANGE {
  DIPROPHEADER diph;
  LONG lMin, lMax;
} DIPROPRANGE;

typedef BOOL (*LPDIENUMDEVICESCALLBACKA)(LPCDIDEVICEINSTANCEA, LPVOID);
typedef BOOL (*LPDIENUMDEVICEOBJECTSCALLBACKA)(LPCDIDEVICEOBJECTINSTANCEA, LPVOID);

struct IDirectInputDevice8A : IUnknown {
  virtual HRESULT GetCapabilities(LPDIDEVCAPS caps) = 0;
  virtual HRESULT EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref, DWORD flags) = 0;
  virtual HRESULT GetProperty(REFGUID prop, LPDIPROPHEADER header) = 0;
  virtual HRESULT SetProperty(REFGUID prop, LPCDIPROPHEADER header) = 0;
  virtual HRESULT Acquire() = 0;
  virtual HRESULT Unacquire() = 0;
  virtual HRESULT GetDeviceState(DWORD size, LPVOID data) = 0;
  virtual HRESULT GetDeviceData(DWORD objSize, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) = 0;
  virtual HRESULT SetDataFormat(LPCDIDATAFORMAT format) = 0;
  virtual HRESULT SetEventNotification(HANDLE event) = 0;
  virtual HRESULT SetCooperativeLevel(HWND h, DWORD flags) = 0;
  virtual HRESULT GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA out, DWORD obj, DWORD how) = 0;
  virtual HRESULT GetDeviceInfo(LPDIDEVICEINSTANCEA out) = 0;
  virtual HRESULT RunControlPanel(HWND h, DWORD flags) = 0;
  virtual HRESULT Initialize(HINSTANCE inst, DWORD version, REFGUID guid) = 0;
  virtual HRESULT Poll() = 0;
};
typedef IDirectInputDevice8A* LPDIRECTINPUTDEVICE8A;

struct IDirectInput8A : IUnknown {
  virtual HRESULT CreateDevice(REFGUID guid, IDirectInputDevice8A** out, LPUNKNOWN outer) = 0;
  virtual HRESULT EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKA cb, LPVOID ref, DWORD flags) = 0;
  virtual HRESULT GetDeviceStatus(REFGUID guid) = 0;
  virtual HRESULT RunControlPanel(HWND h, DWORD flags) = 0;
  virtual HRESULT Initialize(HINSTANCE inst, DWORD version) = 0;
  virtual HRESULT FindDevice(REFGUID cls, LPCSTR name, LPGUID out) = 0;
};
typedef IDirectInput8A* LPDIRECTINPUT8A;

DEFINE_GUID(IID_IDirectInput8A, 0xBF798030, 0x483A, 0x4DA2, 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00);
DEFINE_GUID(IID_IDirectInputDevice8A, 0x54D41080, 0xDC15, 0x4833, 0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79);
DEFINE_GUID(GUID_SysMouse, 0x6F1D2B60, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_SysKeyboard, 0x6F1D2B61, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_XAxis, 0xA36D02E0, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_YAxis, 0xA36D02E1, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_ZAxis, 0xA36D02E2, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_Button, 0xA36D02F0, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DEFINE_GUID(GUID_Key, 0x55728220, 0xD33C, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);

HRESULT DirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, LPVOID* out, LPUNKNOWN outer);
