#pragma once
// DirectSound 8 for the compatibility layer: the interfaces the host uses
// (hle/dsound.cpp, hle/bink.cpp), implemented in platform/win32/dsound.cpp
// (a software mixer) and reached as "dsound.dll" (see RegisterProc).
#include <windows.h>
#include <mmsystem.h>

typedef float D3DVALUE;
typedef struct _D3DVECTOR {
  float x, y, z;
} D3DVECTOR;
typedef const D3DVECTOR* LPCD3DVECTOR;

typedef struct _DSCAPS {
  DWORD dwSize, dwFlags, dwMinSecondarySampleRate, dwMaxSecondarySampleRate, dwPrimaryBuffers,
      dwMaxHwMixingAllBuffers, dwMaxHwMixingStaticBuffers, dwMaxHwMixingStreamingBuffers,
      dwFreeHwMixingAllBuffers, dwFreeHwMixingStaticBuffers, dwFreeHwMixingStreamingBuffers, dwMaxHw3DAllBuffers,
      dwMaxHw3DStaticBuffers, dwMaxHw3DStreamingBuffers, dwFreeHw3DAllBuffers, dwFreeHw3DStaticBuffers,
      dwFreeHw3DStreamingBuffers, dwTotalHwMemBytes, dwFreeHwMemBytes, dwMaxContigFreeHwMemBytes,
      dwUnlockTransferRateHwBuffers, dwPlayCpuOverheadSwBuffers, dwReserved1, dwReserved2;
} DSCAPS, *LPDSCAPS;
typedef struct _DSBCAPS {
  DWORD dwSize, dwFlags, dwBufferBytes, dwUnlockTransferRate, dwPlayCpuOverhead;
} DSBCAPS, *LPDSBCAPS;
typedef struct _DSBUFFERDESC {
  DWORD dwSize, dwFlags, dwBufferBytes, dwReserved;
  LPWAVEFORMATEX lpwfxFormat;
  GUID guid3DAlgorithm;
} DSBUFFERDESC, *LPDSBUFFERDESC;
typedef const DSBUFFERDESC* LPCDSBUFFERDESC;
typedef struct _DS3DBUFFER {
  DWORD dwSize;
  D3DVECTOR vPosition, vVelocity;
  DWORD dwInsideConeAngle, dwOutsideConeAngle;
  D3DVECTOR vConeOrientation;
  LONG lConeOutsideVolume;
  D3DVALUE flMinDistance, flMaxDistance;
  DWORD dwMode;
} DS3DBUFFER, *LPDS3DBUFFER;
typedef const DS3DBUFFER* LPCDS3DBUFFER;
typedef struct _DS3DLISTENER {
  DWORD dwSize;
  D3DVECTOR vPosition, vVelocity, vOrientFront, vOrientTop;
  D3DVALUE flDistanceFactor, flRolloffFactor, flDopplerFactor;
} DS3DLISTENER, *LPDS3DLISTENER;
typedef const DS3DLISTENER* LPCDS3DLISTENER;

#define DS_OK S_OK
#define DSERR_ALLOCATED ((HRESULT)0x8878000A)
#define DSERR_CONTROLUNAVAIL ((HRESULT)0x8878001E)
#define DSERR_INVALIDPARAM E_INVALIDARG
#define DSERR_INVALIDCALL ((HRESULT)0x88780032)
#define DSERR_GENERIC E_FAIL
#define DSERR_PRIOLEVELNEEDED ((HRESULT)0x88780046)
#define DSERR_OUTOFMEMORY E_OUTOFMEMORY
#define DSERR_BADFORMAT ((HRESULT)0x88780064)
#define DSERR_UNSUPPORTED E_NOTIMPL
#define DSERR_NODRIVER ((HRESULT)0x88780078)
#define DSERR_ALREADYINITIALIZED ((HRESULT)0x88780082)
#define DSERR_BUFFERLOST ((HRESULT)0x88780096)
#define DSERR_NOINTERFACE E_NOINTERFACE

#define DSCAPS_PRIMARYMONO 0x00000001
#define DSCAPS_PRIMARYSTEREO 0x00000002
#define DSCAPS_PRIMARY8BIT 0x00000004
#define DSCAPS_PRIMARY16BIT 0x00000008
#define DSCAPS_CONTINUOUSRATE 0x00000010
#define DSCAPS_SECONDARYMONO 0x00000100
#define DSCAPS_SECONDARYSTEREO 0x00000200
#define DSCAPS_SECONDARY8BIT 0x00000400
#define DSCAPS_SECONDARY16BIT 0x00000800

#define DSBCAPS_PRIMARYBUFFER 0x00000001
#define DSBCAPS_STATIC 0x00000002
#define DSBCAPS_LOCHARDWARE 0x00000004
#define DSBCAPS_LOCSOFTWARE 0x00000008
#define DSBCAPS_CTRL3D 0x00000010
#define DSBCAPS_CTRLFREQUENCY 0x00000020
#define DSBCAPS_CTRLPAN 0x00000040
#define DSBCAPS_CTRLVOLUME 0x00000080
#define DSBCAPS_CTRLPOSITIONNOTIFY 0x00000100
#define DSBCAPS_CTRLFX 0x00000200
#define DSBCAPS_STICKYFOCUS 0x00004000
#define DSBCAPS_GLOBALFOCUS 0x00008000
#define DSBCAPS_GETCURRENTPOSITION2 0x00010000
#define DSBCAPS_MUTE3DATMAXDISTANCE 0x00020000
#define DSBCAPS_LOCDEFER 0x00040000

#define DSBPLAY_LOOPING 0x00000001
#define DSBSTATUS_PLAYING 0x00000001
#define DSBSTATUS_BUFFERLOST 0x00000002
#define DSBSTATUS_LOOPING 0x00000004
#define DSBSTATUS_LOCSOFTWARE 0x00000008
#define DSBLOCK_FROMWRITECURSOR 0x00000001
#define DSBLOCK_ENTIREBUFFER 0x00000002
#define DSBVOLUME_MIN (-10000)
#define DSBVOLUME_MAX 0
#define DSBPAN_LEFT (-10000)
#define DSBPAN_CENTER 0
#define DSBPAN_RIGHT 10000
#define DSBFREQUENCY_ORIGINAL 0
#define DSBFREQUENCY_MIN 100
#define DSBFREQUENCY_MAX 200000
#define DSSCL_NORMAL 1
#define DSSCL_PRIORITY 2
#define DSSCL_EXCLUSIVE 3
#define DSSPEAKER_STEREO 4
#define DSSPEAKER_HEADPHONE 1
#define DS3DMODE_NORMAL 0
#define DS3DMODE_HEADRELATIVE 1
#define DS3DMODE_DISABLE 2
#define DS3D_IMMEDIATE 0
#define DS3D_DEFERRED 1
#define DS3D_DEFAULTDISTANCEFACTOR 1.0f
#define DS3D_DEFAULTROLLOFFFACTOR 1.0f
#define DS3D_DEFAULTDOPPLERFACTOR 1.0f
#define DS3D_DEFAULTMINDISTANCE 1.0f
#define DS3D_DEFAULTMAXDISTANCE 1000000000.0f
#define DS3D_DEFAULTCONEANGLE 360
#define DS3D_DEFAULTCONEOUTSIDEVOLUME DSBVOLUME_MAX

struct IDirectSoundBuffer;
struct IDirectSound8;

struct IDirectSound : IUnknown {
  virtual HRESULT CreateSoundBuffer(LPCDSBUFFERDESC desc, IDirectSoundBuffer** out, LPUNKNOWN outer) = 0;
  virtual HRESULT GetCaps(LPDSCAPS caps) = 0;
  virtual HRESULT DuplicateSoundBuffer(IDirectSoundBuffer* original, IDirectSoundBuffer** out) = 0;
  virtual HRESULT SetCooperativeLevel(HWND h, DWORD level) = 0;
  virtual HRESULT Compact() = 0;
  virtual HRESULT GetSpeakerConfig(LPDWORD config) = 0;
  virtual HRESULT SetSpeakerConfig(DWORD config) = 0;
  virtual HRESULT Initialize(LPCGUID device) = 0;
};
struct IDirectSound8 : IDirectSound {
  virtual HRESULT VerifyCertification(LPDWORD certified) = 0;
};
typedef IDirectSound8* LPDIRECTSOUND8;

struct IDirectSoundBuffer : IUnknown {
  virtual HRESULT GetCaps(LPDSBCAPS caps) = 0;
  virtual HRESULT GetCurrentPosition(LPDWORD play, LPDWORD write) = 0;
  virtual HRESULT GetFormat(LPWAVEFORMATEX format, DWORD size, LPDWORD written) = 0;
  virtual HRESULT GetVolume(LPLONG volume) = 0;
  virtual HRESULT GetPan(LPLONG pan) = 0;
  virtual HRESULT GetFrequency(LPDWORD frequency) = 0;
  virtual HRESULT GetStatus(LPDWORD status) = 0;
  virtual HRESULT Initialize(IDirectSound* ds, LPCDSBUFFERDESC desc) = 0;
  virtual HRESULT Lock(DWORD offset, DWORD bytes, LPVOID* p1, LPDWORD n1, LPVOID* p2, LPDWORD n2, DWORD flags) = 0;
  virtual HRESULT Play(DWORD reserved, DWORD priority, DWORD flags) = 0;
  virtual HRESULT SetCurrentPosition(DWORD position) = 0;
  virtual HRESULT SetFormat(LPCWAVEFORMATEX format) = 0;
  virtual HRESULT SetVolume(LONG volume) = 0;
  virtual HRESULT SetPan(LONG pan) = 0;
  virtual HRESULT SetFrequency(DWORD frequency) = 0;
  virtual HRESULT Stop() = 0;
  virtual HRESULT Unlock(LPVOID p1, DWORD n1, LPVOID p2, DWORD n2) = 0;
  virtual HRESULT Restore() = 0;
};
typedef IDirectSoundBuffer* LPDIRECTSOUNDBUFFER;

struct IDirectSound3DBuffer : IUnknown {
  virtual HRESULT GetAllParameters(LPDS3DBUFFER p) = 0;
  virtual HRESULT GetConeAngles(LPDWORD inside, LPDWORD outside) = 0;
  virtual HRESULT GetConeOrientation(D3DVECTOR* v) = 0;
  virtual HRESULT GetConeOutsideVolume(LPLONG v) = 0;
  virtual HRESULT GetMaxDistance(D3DVALUE* v) = 0;
  virtual HRESULT GetMinDistance(D3DVALUE* v) = 0;
  virtual HRESULT GetMode(LPDWORD v) = 0;
  virtual HRESULT GetPosition(D3DVECTOR* v) = 0;
  virtual HRESULT GetVelocity(D3DVECTOR* v) = 0;
  virtual HRESULT SetAllParameters(LPCDS3DBUFFER p, DWORD apply) = 0;
  virtual HRESULT SetConeAngles(DWORD inside, DWORD outside, DWORD apply) = 0;
  virtual HRESULT SetConeOrientation(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD apply) = 0;
  virtual HRESULT SetConeOutsideVolume(LONG v, DWORD apply) = 0;
  virtual HRESULT SetMaxDistance(D3DVALUE v, DWORD apply) = 0;
  virtual HRESULT SetMinDistance(D3DVALUE v, DWORD apply) = 0;
  virtual HRESULT SetMode(DWORD v, DWORD apply) = 0;
  virtual HRESULT SetPosition(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD apply) = 0;
  virtual HRESULT SetVelocity(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD apply) = 0;
};

struct IDirectSound3DListener : IUnknown {
  virtual HRESULT GetAllParameters(LPDS3DLISTENER p) = 0;
  virtual HRESULT GetDistanceFactor(D3DVALUE* v) = 0;
  virtual HRESULT GetDopplerFactor(D3DVALUE* v) = 0;
  virtual HRESULT GetOrientation(D3DVECTOR* front, D3DVECTOR* top) = 0;
  virtual HRESULT GetPosition(D3DVECTOR* v) = 0;
  virtual HRESULT GetRolloffFactor(D3DVALUE* v) = 0;
  virtual HRESULT GetVelocity(D3DVECTOR* v) = 0;
  virtual HRESULT SetAllParameters(LPCDS3DLISTENER p, DWORD apply) = 0;
  virtual HRESULT SetDistanceFactor(D3DVALUE v, DWORD apply) = 0;
  virtual HRESULT SetDopplerFactor(D3DVALUE v, DWORD apply) = 0;
  virtual HRESULT SetOrientation(D3DVALUE fx, D3DVALUE fy, D3DVALUE fz, D3DVALUE tx, D3DVALUE ty, D3DVALUE tz,
                                 DWORD apply) = 0;
  virtual HRESULT SetPosition(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD apply) = 0;
  virtual HRESULT SetRolloffFactor(D3DVALUE v, DWORD apply) = 0;
  virtual HRESULT SetVelocity(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD apply) = 0;
  virtual HRESULT CommitDeferredSettings() = 0;
};

struct IKsPropertySet : IUnknown {
  virtual HRESULT Get(REFGUID set, ULONG id, LPVOID instance, ULONG instanceLength, LPVOID data, ULONG length,
                      ULONG* returned) = 0;
  virtual HRESULT Set(REFGUID set, ULONG id, LPVOID instance, ULONG instanceLength, LPVOID data, ULONG length) = 0;
  virtual HRESULT QuerySupport(REFGUID set, ULONG id, ULONG* support) = 0;
};
#define KSPROPERTY_SUPPORT_GET 1
#define KSPROPERTY_SUPPORT_SET 2

typedef BOOL (*LPDSENUMCALLBACKA)(LPGUID guid, LPCSTR description, LPCSTR module, LPVOID context);

DEFINE_GUID(IID_IDirectSound, 0x279AFA83, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
DEFINE_GUID(IID_IDirectSound8, 0xC50A7E93, 0xF395, 0x4834, 0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66);
DEFINE_GUID(IID_IDirectSoundBuffer, 0x279AFA85, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
DEFINE_GUID(IID_IDirectSoundBuffer8, 0x6825A449, 0x7524, 0x4D82, 0x92, 0x0F, 0x50, 0xE3, 0x6A, 0xB3, 0xAB, 0x1E);
DEFINE_GUID(IID_IDirectSound3DBuffer, 0x279AFA86, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
DEFINE_GUID(IID_IDirectSound3DListener, 0x279AFA84, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60);
DEFINE_GUID(IID_IKsPropertySet, 0x31EFAC30, 0x515C, 0x11D0, 0xA9, 0xAA, 0x00, 0xAA, 0x00, 0x61, 0xBE, 0x93);
