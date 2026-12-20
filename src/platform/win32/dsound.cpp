// DirectSound 8 for the compatibility layer: a software mixer.
//
// Each secondary buffer is a voice: its PCM (8- or 16-bit, mono or stereo)
// resampled to the output rate with linear interpolation, scaled by its
// volume and pan, and for 3D buffers by DS3D's distance roll-off and a pan
// from where the sound is around the listener. The mix goes to the platform's
// audio output (AAudio on Android, SDL on a desktop); without one it is made and dropped at the
// output's pace, so the game's cursors still move.
//
// Not done: EAX (IKsPropertySet answers that no property is supported, as the
// system DirectSound did, so the game plays without reverb), Doppler, cones.
#include <windows.h>
#include <dsound.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#endif

#include "common/log.h"
#include "platform/win32/platform.h"

namespace {

constexpr HRESULT kPropUnsupported = static_cast<HRESULT>(0x80070490);  // E_PROP_ID_UNSUPPORTED

std::mutex g_mix;  // voices and their parameters
int g_rate = 48000;
uint64_t g_mixed = 0;  // output frames mixed so far (under g_mix)
// A voice is heard from a little after Play, fading in, as from DirectSound's
// own mixer: when the game has more sounds than it allows, it starts a quiet
// one and stops it again a moment later, every frame, and those starts must
// stay silent (mixed at once, every 4 ms, they buzz).
constexpr int kStartDelayMs = 10;
constexpr int kFadeInFrames = 72;  // 1.5 ms

float DbGain(LONG hundredths) {
  return hundredths <= DSBVOLUME_MIN ? 0.f : std::pow(10.f, static_cast<float>(hundredths) / 2000.f);
}

struct Listener {
  D3DVECTOR pos{0, 0, 0}, vel{0, 0, 0}, front{0, 0, 1}, top{0, 1, 0};
  float distanceFactor = 1, rolloff = 1, doppler = 1;
} g_listener;

struct Buffer;
std::vector<Buffer*> g_playing;  // under g_mix

// --- buffers -----------------------------------------------------------------------------------------
struct Buffer final : IDirectSoundBuffer, IDirectSound3DBuffer, IKsPropertySet {
  std::atomic<ULONG> refs{1};
  bool primary = false;
  DWORD flags = 0;
  WAVEFORMATEX format{};
  std::shared_ptr<std::vector<uint8_t>> data;  // shared by duplicates
  // Playback, under g_mix.
  double pos = 0;  // in frames
  bool playing = false, looping = false;
  uint64_t startFrame = 0;  // the output frame it is heard from
  int fade = 0;             // frames of its fade-in done
  DWORD frequency = 0;
  LONG volume = 0, pan = 0;
  DS3DBUFFER p3d{};

  Buffer() {
    p3d.dwSize = sizeof p3d;
    p3d.dwInsideConeAngle = p3d.dwOutsideConeAngle = DS3D_DEFAULTCONEANGLE;
    p3d.vConeOrientation = {0, 0, 1};
    p3d.flMinDistance = DS3D_DEFAULTMINDISTANCE;
    p3d.flMaxDistance = DS3D_DEFAULTMAXDISTANCE;
  }
  ~Buffer() { StopVoice(); }

  DWORD Bytes() const { return data ? static_cast<DWORD>(data->size()) : 0; }
  DWORD Frames() const { return format.nBlockAlign ? Bytes() / format.nBlockAlign : 0; }
  void StopVoice() {
    std::lock_guard<std::mutex> lock(g_mix);
    playing = false;
    g_playing.erase(std::remove(g_playing.begin(), g_playing.end(), this), g_playing.end());
  }

  // One sample of channel c at frame i, -1..1.
  float Sample(DWORD i, int c) const {
    const uint8_t* p = data->data() + i * format.nBlockAlign;
    if (format.nChannels == 1) c = 0;
    if (format.wBitsPerSample == 8) return (static_cast<float>(p[c]) - 128.f) / 128.f;
    int16_t v;
    std::memcpy(&v, p + c * 2, 2);
    return static_cast<float>(v) / 32768.f;
  }

  // The voice's left and right gains now.
  void Gains(float* gl, float* gr) const {
    const float g = DbGain(volume);
    float l = 1, r = 1;
    if ((flags & DSBCAPS_CTRL3D) && p3d.dwMode != DS3DMODE_DISABLE) {
      D3DVECTOR rel = p3d.vPosition;
      float x = rel.x, z = rel.z, y = rel.y;
      if (p3d.dwMode == DS3DMODE_NORMAL) {
        const Listener& L = g_listener;
        rel = {rel.x - L.pos.x, rel.y - L.pos.y, rel.z - L.pos.z};
        const D3DVECTOR f = L.front, t = L.top;
        const D3DVECTOR right{t.y * f.z - t.z * f.y, t.z * f.x - t.x * f.z, t.x * f.y - t.y * f.x};
        const auto dot = [](D3DVECTOR a, D3DVECTOR b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
        const auto len = [&](D3DVECTOR a) { return std::sqrt(dot(a, a)); };
        const float rl = len(right), fl = len(f), tl = len(t);
        x = rl > 0 ? dot(rel, right) / rl : rel.x;
        z = fl > 0 ? dot(rel, f) / fl : rel.z;
        y = tl > 0 ? dot(rel, t) / tl : rel.y;
      }
      const float dist = std::sqrt(x * x + y * y + z * z);
      const float minD = std::max(p3d.flMinDistance, 1e-4f);
      if ((flags & DSBCAPS_MUTE3DATMAXDISTANCE) && dist > p3d.flMaxDistance) {
        *gl = *gr = 0;
        return;
      }
      const float d = std::clamp(dist, minD, std::max(minD, p3d.flMaxDistance));
      const float att = minD / (minD + g_listener.rolloff * (d - minD));
      // Equal-power pan by the azimuth; straight ahead (or on the listener) is both sides at full.
      const float s = dist > 1e-4f ? std::clamp(x / dist, -1.f, 1.f) : 0.f;
      const float a = (s + 1.f) * 0.78539816f;  // 0..pi/2
      l = std::min(1.f, std::cos(a) * 1.41421356f) * att;
      r = std::min(1.f, std::sin(a) * 1.41421356f) * att;
    } else if (pan) {
      if (pan > 0) l = DbGain(-pan);
      else r = DbGain(pan);
    }
    *gl = g * l;
    *gr = g * r;
  }

  // Adds `frames` output frames to out (stereo). False when it ended.
  bool Mix(float* out, int frames) {
    const DWORD n = Frames();
    if (!n || !format.nSamplesPerSec) return false;
    float gl, gr;
    Gains(&gl, &gr);
    const double step = static_cast<double>(frequency ? frequency : format.nSamplesPerSec) / g_rate;
    const bool stereo = format.nChannels >= 2;
    for (int i = 0; i < frames; ++i) {
      float ramp = 1.f;
      if (fade < kFadeInFrames) ramp = static_cast<float>(++fade) / kFadeInFrames;
      if (pos >= n) {
        if (!looping) {
          pos = 0;
          return false;
        }
        pos = std::fmod(pos, static_cast<double>(n));
      }
      const DWORD i0 = static_cast<DWORD>(pos);
      DWORD i1 = i0 + 1;
      if (i1 >= n) i1 = looping ? 0 : i0;
      const float t = static_cast<float>(pos - i0);
      const float l = Sample(i0, 0) + (Sample(i1, 0) - Sample(i0, 0)) * t;
      const float r = stereo ? Sample(i0, 1) + (Sample(i1, 1) - Sample(i0, 1)) * t : l;
      out[2 * i] += l * gl * ramp;
      out[2 * i + 1] += r * gr * ramp;
      pos += step;
    }
    return true;
  }

  // IUnknown, for all three interfaces.
  HRESULT QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid == IID_IUnknown || iid == IID_IDirectSoundBuffer || iid == IID_IDirectSoundBuffer8)
      *out = static_cast<IDirectSoundBuffer*>(this);
    else if (iid == IID_IDirectSound3DBuffer && (flags & DSBCAPS_CTRL3D) && !primary)
      *out = static_cast<IDirectSound3DBuffer*>(this);
    else if (iid == IID_IDirectSound3DListener && primary)
      *out = ListenerInterface();
    else if (iid == IID_IKsPropertySet)
      *out = static_cast<IKsPropertySet*>(this);
    else
      return E_NOINTERFACE;
    AddRef();
    return S_OK;
  }
  ULONG AddRef() override { return ++refs; }
  ULONG Release() override {
    const ULONG n = --refs;
    if (!n) delete this;
    return n;
  }
  IDirectSound3DListener* ListenerInterface();

  // IDirectSoundBuffer
  HRESULT GetCaps(LPDSBCAPS caps) override {
    if (!caps) return DSERR_INVALIDPARAM;
    caps->dwFlags = flags | DSBCAPS_LOCSOFTWARE;
    caps->dwBufferBytes = Bytes();
    caps->dwUnlockTransferRate = 0;
    caps->dwPlayCpuOverhead = 0;
    return DS_OK;
  }
  HRESULT GetCurrentPosition(LPDWORD play, LPDWORD write) override {
    std::lock_guard<std::mutex> lock(g_mix);
    const DWORD align = std::max<WORD>(format.nBlockAlign, 1);
    const DWORD bytes = Bytes();
    const DWORD p = bytes ? static_cast<DWORD>(pos) * align % bytes : 0;
    // The write cursor: what the mixer may already have taken (15 ms ahead).
    DWORD w = p;
    if (playing && bytes) {
      const DWORD rate = frequency ? frequency : format.nSamplesPerSec;
      w = (p + (rate * 15 / 1000) * align) % bytes;
    }
    if (play) *play = p;
    if (write) *write = w;
    return DS_OK;
  }
  HRESULT GetFormat(LPWAVEFORMATEX out, DWORD size, LPDWORD written) override {
    const DWORD need = sizeof(WAVEFORMATEX);
    if (written) *written = need;
    if (out) std::memcpy(out, &format, std::min(size, need));
    return DS_OK;
  }
  HRESULT GetVolume(LPLONG v) override {
    if (v) *v = volume;
    return DS_OK;
  }
  HRESULT GetPan(LPLONG v) override {
    if (v) *v = pan;
    return DS_OK;
  }
  HRESULT GetFrequency(LPDWORD v) override {
    if (v) *v = frequency ? frequency : format.nSamplesPerSec;
    return DS_OK;
  }
  HRESULT GetStatus(LPDWORD v) override {
    std::lock_guard<std::mutex> lock(g_mix);
    // As DirectSound: where it plays only for a LOCDEFER buffer that is
    // playing, so a stopped one reads exactly 0 (the game waits for that
    // before it counts a sound as gone; else its sounds pile up to its limit,
    // MaxPlayingSounds, and it silences the quietest).
    if (v)
      *v = playing ? DSBSTATUS_PLAYING | (looping ? DSBSTATUS_LOOPING : 0) |
                         ((flags & DSBCAPS_LOCDEFER) ? DSBSTATUS_LOCSOFTWARE : 0)
                   : 0;
    return DS_OK;
  }
  HRESULT Initialize(IDirectSound*, LPCDSBUFFERDESC) override { return DSERR_ALREADYINITIALIZED; }
  HRESULT Lock(DWORD offset, DWORD bytes, LPVOID* p1, LPDWORD n1, LPVOID* p2, LPDWORD n2, DWORD lockFlags) override {
    const DWORD size = Bytes();
    if (!size) return DSERR_INVALIDCALL;
    if (lockFlags & DSBLOCK_FROMWRITECURSOR) GetCurrentPosition(nullptr, &offset);
    if (lockFlags & DSBLOCK_ENTIREBUFFER) offset = 0, bytes = size;
    if (offset >= size || bytes > size || !bytes) return DSERR_INVALIDPARAM;
    const DWORD first = std::min(bytes, size - offset);
    if (p1) *p1 = data->data() + offset;
    if (n1) *n1 = first;
    if (p2) *p2 = bytes > first ? data->data() : nullptr;
    if (n2) *n2 = bytes > first ? bytes - first : 0;
    return DS_OK;
  }
  HRESULT Play(DWORD, DWORD, DWORD playFlags) override {
    if (primary) return DS_OK;
    std::lock_guard<std::mutex> lock(g_mix);
    looping = playFlags & DSBPLAY_LOOPING;
    if (!playing) {
      playing = true;
      startFrame = g_mixed + static_cast<uint64_t>(g_rate * kStartDelayMs / 1000);
      fade = 0;
      g_playing.push_back(this);
    }
    return DS_OK;
  }
  HRESULT SetCurrentPosition(DWORD position) override {
    std::lock_guard<std::mutex> lock(g_mix);
    if (format.nBlockAlign) pos = static_cast<double>(std::min(position, Bytes()) / format.nBlockAlign);
    return DS_OK;
  }
  // The primary buffer's format: the output keeps the device's own.
  HRESULT SetFormat(LPCWAVEFORMATEX) override { return DS_OK; }
  HRESULT SetVolume(LONG v) override {
    std::lock_guard<std::mutex> lock(g_mix);
    volume = std::clamp<LONG>(v, DSBVOLUME_MIN, DSBVOLUME_MAX);
    return DS_OK;
  }
  HRESULT SetPan(LONG v) override {
    std::lock_guard<std::mutex> lock(g_mix);
    pan = std::clamp<LONG>(v, DSBPAN_LEFT, DSBPAN_RIGHT);
    return DS_OK;
  }
  HRESULT SetFrequency(DWORD v) override {
    std::lock_guard<std::mutex> lock(g_mix);
    frequency = v == DSBFREQUENCY_ORIGINAL ? 0 : std::clamp<DWORD>(v, DSBFREQUENCY_MIN, DSBFREQUENCY_MAX);
    return DS_OK;
  }
  HRESULT Stop() override {
    StopVoice();
    return DS_OK;
  }
  HRESULT Unlock(LPVOID, DWORD, LPVOID, DWORD) override { return DS_OK; }
  HRESULT Restore() override { return DS_OK; }

  // IDirectSound3DBuffer
  HRESULT GetAllParameters(LPDS3DBUFFER p) override {
    std::lock_guard<std::mutex> lock(g_mix);
    if (p) *p = p3d;
    return DS_OK;
  }
  HRESULT GetConeAngles(LPDWORD in, LPDWORD out) override {
    if (in) *in = p3d.dwInsideConeAngle;
    if (out) *out = p3d.dwOutsideConeAngle;
    return DS_OK;
  }
  HRESULT GetConeOrientation(D3DVECTOR* v) override {
    if (v) *v = p3d.vConeOrientation;
    return DS_OK;
  }
  HRESULT GetConeOutsideVolume(LPLONG v) override {
    if (v) *v = p3d.lConeOutsideVolume;
    return DS_OK;
  }
  HRESULT GetMaxDistance(D3DVALUE* v) override {
    if (v) *v = p3d.flMaxDistance;
    return DS_OK;
  }
  HRESULT GetMinDistance(D3DVALUE* v) override {
    if (v) *v = p3d.flMinDistance;
    return DS_OK;
  }
  HRESULT GetMode(LPDWORD v) override {
    if (v) *v = p3d.dwMode;
    return DS_OK;
  }
  HRESULT GetPosition(D3DVECTOR* v) override {
    if (v) *v = p3d.vPosition;
    return DS_OK;
  }
  HRESULT GetVelocity(D3DVECTOR* v) override {
    if (v) *v = p3d.vVelocity;
    return DS_OK;
  }
  HRESULT SetAllParameters(LPCDS3DBUFFER p, DWORD) override {
    if (!p) return DSERR_INVALIDPARAM;
    std::lock_guard<std::mutex> lock(g_mix);
    p3d = *p;
    p3d.dwSize = sizeof p3d;
    return DS_OK;
  }
  HRESULT SetConeAngles(DWORD in, DWORD out, DWORD) override {
    p3d.dwInsideConeAngle = in, p3d.dwOutsideConeAngle = out;
    return DS_OK;
  }
  HRESULT SetConeOrientation(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD) override {
    p3d.vConeOrientation = {x, y, z};
    return DS_OK;
  }
  HRESULT SetConeOutsideVolume(LONG v, DWORD) override {
    p3d.lConeOutsideVolume = v;
    return DS_OK;
  }
  HRESULT SetMaxDistance(D3DVALUE v, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    p3d.flMaxDistance = v;
    return DS_OK;
  }
  HRESULT SetMinDistance(D3DVALUE v, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    p3d.flMinDistance = v;
    return DS_OK;
  }
  HRESULT SetMode(DWORD v, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    p3d.dwMode = v;
    return DS_OK;
  }
  HRESULT SetPosition(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    p3d.vPosition = {x, y, z};
    return DS_OK;
  }
  HRESULT SetVelocity(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD) override {
    p3d.vVelocity = {x, y, z};
    return DS_OK;
  }

  // IKsPropertySet: no EAX.
  HRESULT Get(REFGUID, ULONG, LPVOID, ULONG, LPVOID, ULONG, ULONG* returned) override {
    if (returned) *returned = 0;
    return kPropUnsupported;
  }
  HRESULT Set(REFGUID, ULONG, LPVOID, ULONG, LPVOID, ULONG) override { return kPropUnsupported; }
  HRESULT QuerySupport(REFGUID, ULONG, ULONG* support) override {
    if (support) *support = 0;
    return kPropUnsupported;
  }
};

// --- the listener (the primary buffer's) -----------------------------------------------------------
struct ListenerImpl final : IDirectSound3DListener {
  Buffer* owner;
  explicit ListenerImpl(Buffer* b) : owner(b) {}
  HRESULT QueryInterface(REFIID iid, void** out) override { return owner->QueryInterface(iid, out); }
  ULONG AddRef() override { return owner->AddRef(); }
  ULONG Release() override { return owner->Release(); }
  HRESULT GetAllParameters(LPDS3DLISTENER p) override {
    if (!p) return DSERR_INVALIDPARAM;
    std::lock_guard<std::mutex> lock(g_mix);
    const Listener& L = g_listener;
    p->dwSize = sizeof *p;
    p->vPosition = L.pos, p->vVelocity = L.vel, p->vOrientFront = L.front, p->vOrientTop = L.top;
    p->flDistanceFactor = L.distanceFactor, p->flRolloffFactor = L.rolloff, p->flDopplerFactor = L.doppler;
    return DS_OK;
  }
  HRESULT GetDistanceFactor(D3DVALUE* v) override {
    if (v) *v = g_listener.distanceFactor;
    return DS_OK;
  }
  HRESULT GetDopplerFactor(D3DVALUE* v) override {
    if (v) *v = g_listener.doppler;
    return DS_OK;
  }
  HRESULT GetOrientation(D3DVECTOR* f, D3DVECTOR* t) override {
    if (f) *f = g_listener.front;
    if (t) *t = g_listener.top;
    return DS_OK;
  }
  HRESULT GetPosition(D3DVECTOR* v) override {
    if (v) *v = g_listener.pos;
    return DS_OK;
  }
  HRESULT GetRolloffFactor(D3DVALUE* v) override {
    if (v) *v = g_listener.rolloff;
    return DS_OK;
  }
  HRESULT GetVelocity(D3DVECTOR* v) override {
    if (v) *v = g_listener.vel;
    return DS_OK;
  }
  HRESULT SetAllParameters(LPCDS3DLISTENER p, DWORD) override {
    if (!p) return DSERR_INVALIDPARAM;
    std::lock_guard<std::mutex> lock(g_mix);
    Listener& L = g_listener;
    L.pos = p->vPosition, L.vel = p->vVelocity, L.front = p->vOrientFront, L.top = p->vOrientTop;
    L.distanceFactor = p->flDistanceFactor, L.rolloff = p->flRolloffFactor, L.doppler = p->flDopplerFactor;
    return DS_OK;
  }
  HRESULT SetDistanceFactor(D3DVALUE v, DWORD) override {
    g_listener.distanceFactor = v;
    return DS_OK;
  }
  HRESULT SetDopplerFactor(D3DVALUE v, DWORD) override {
    g_listener.doppler = v;
    return DS_OK;
  }
  HRESULT SetOrientation(D3DVALUE fx, D3DVALUE fy, D3DVALUE fz, D3DVALUE tx, D3DVALUE ty, D3DVALUE tz, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    g_listener.front = {fx, fy, fz};
    g_listener.top = {tx, ty, tz};
    return DS_OK;
  }
  HRESULT SetPosition(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    g_listener.pos = {x, y, z};
    return DS_OK;
  }
  HRESULT SetRolloffFactor(D3DVALUE v, DWORD) override {
    std::lock_guard<std::mutex> lock(g_mix);
    g_listener.rolloff = v;
    return DS_OK;
  }
  HRESULT SetVelocity(D3DVALUE x, D3DVALUE y, D3DVALUE z, DWORD) override {
    g_listener.vel = {x, y, z};
    return DS_OK;
  }
  HRESULT CommitDeferredSettings() override { return DS_OK; }  // all settings apply at once
};

IDirectSound3DListener* Buffer::ListenerInterface() {
  static ListenerImpl* listener = nullptr;  // one primary buffer at a time in practice
  if (!listener || listener->owner != this) listener = new ListenerImpl(this);
  return listener;
}

// --- the output ------------------------------------------------------------------------------------
std::vector<float> g_scratch;

// Mixes `frames` stereo frames into out (overwritten).
void MixInto(float* out, int frames) {
  std::fill(out, out + 2 * frames, 0.f);
  std::lock_guard<std::mutex> lock(g_mix);
  for (size_t i = 0; i < g_playing.size();) {
    Buffer* b = g_playing[i];
    if (b->startFrame > g_mixed) {  // not heard yet
      ++i;
      continue;
    }
    if (b->Mix(out, frames)) {
      ++i;
    } else {
      b->playing = false;
      g_playing.erase(g_playing.begin() + static_cast<std::ptrdiff_t>(i));
    }
  }
  g_mixed += static_cast<uint64_t>(frames);
  for (int i = 0; i < 2 * frames; ++i) out[i] = std::clamp(out[i], -1.f, 1.f);
}

#ifdef __ANDROID__
AAudioStream* g_stream = nullptr;
std::atomic<bool> g_reopen{false};

aaudio_data_callback_result_t OnAudio(AAudioStream*, void*, void* data, int32_t frames) {
  MixInto(static_cast<float*>(data), frames);
  return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
void OpenOutput();
void OnAudioError(AAudioStream*, void*, aaudio_result_t error) {
  // The device went away (headphones, Bluetooth): a new stream, from another thread.
  T3R_LOG("audio: output error %d; reopening", static_cast<int>(error));
  if (!g_reopen.exchange(true))
    std::thread([] {
      if (g_stream) {
        AAudioStream_requestStop(g_stream);
        AAudioStream_close(g_stream);
        g_stream = nullptr;
      }
      OpenOutput();
      g_reopen = false;
    }).detach();
}
void OpenOutput() {
  AAudioStreamBuilder* b = nullptr;
  if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
  AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
  AAudioStreamBuilder_setChannelCount(b, 2);
  AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
  AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
  AAudioStreamBuilder_setDataCallback(b, &OnAudio, nullptr);
  AAudioStreamBuilder_setErrorCallback(b, &OnAudioError, nullptr);
  AAudioStream* s = nullptr;
  const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
  AAudioStreamBuilder_delete(b);
  if (r != AAUDIO_OK) {
    T3R_LOG("audio: AAudio output failed: %s", AAudio_convertResultToText(r));
    return;
  }
  g_rate = AAudioStream_getSampleRate(s);
  g_stream = s;
  AAudioStream_requestStart(s);
  T3R_LOG("audio: AAudio output, %d Hz, burst %d frames", g_rate, AAudioStream_getFramesPerBurst(s));
}
#endif

void StartOutput() {
  static std::once_flag once;
  std::call_once(once, [] {
#ifdef __ANDROID__
    OpenOutput();
    if (g_stream) return;
#endif
    if (t3r::win32::g_desktop.openAudio) {
      if (const int rate = t3r::win32::g_desktop.openAudio(&MixInto)) {
        g_rate = rate;
        T3R_LOG("audio: SDL output, %d Hz", rate);
        return;
      }
    }
    // No output: mix in real time and drop it.
    std::thread([] {
      std::vector<float> buf(2 * 480);
      auto next = std::chrono::steady_clock::now();
      for (;;) {
        MixInto(buf.data(), 480);
        next += std::chrono::microseconds(480 * 1000000LL / g_rate);
        std::this_thread::sleep_until(next);
      }
    }).detach();
    T3R_LOG("audio: no output device; mixing silently");
  });
}

// --- the device ------------------------------------------------------------------------------------
struct Device final : IDirectSound8 {
  std::atomic<ULONG> refs{1};
  HRESULT QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    if (iid == IID_IUnknown || iid == IID_IDirectSound || iid == IID_IDirectSound8) {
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
  HRESULT CreateSoundBuffer(LPCDSBUFFERDESC desc, IDirectSoundBuffer** out, LPUNKNOWN) override {
    if (!desc || !out) return DSERR_INVALIDPARAM;
    *out = nullptr;
    auto* b = new Buffer;
    b->flags = desc->dwFlags;
    if (desc->dwFlags & DSBCAPS_PRIMARYBUFFER) {
      b->primary = true;
      b->format = {WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0};
    } else {
      if (!desc->lpwfxFormat || !desc->dwBufferBytes) {
        delete b;
        return DSERR_INVALIDPARAM;
      }
      const WAVEFORMATEX& f = *desc->lpwfxFormat;
      if ((f.wFormatTag != WAVE_FORMAT_PCM && f.wFormatTag != WAVE_FORMAT_EXTENSIBLE) ||
          (f.wBitsPerSample != 8 && f.wBitsPerSample != 16) || f.nChannels < 1 || f.nChannels > 2) {
        T3R_LOG("audio: unsupported buffer format (tag %u, %u bits, %u channels)", f.wFormatTag, f.wBitsPerSample,
                f.nChannels);
        delete b;
        return DSERR_BADFORMAT;
      }
      b->format = f;
      b->format.wFormatTag = WAVE_FORMAT_PCM;
      b->format.cbSize = 0;
      b->format.nBlockAlign = static_cast<WORD>(f.nChannels * f.wBitsPerSample / 8);
      const DWORD bytes = desc->dwBufferBytes / b->format.nBlockAlign * b->format.nBlockAlign;
      b->data = std::make_shared<std::vector<uint8_t>>(bytes, f.wBitsPerSample == 8 ? 0x80 : 0);
    }
    *out = b;
    return DS_OK;
  }
  HRESULT GetCaps(LPDSCAPS caps) override {
    if (!caps) return DSERR_INVALIDPARAM;
    const DWORD size = caps->dwSize;
    std::memset(caps, 0, sizeof *caps);
    caps->dwSize = size;
    caps->dwFlags = DSCAPS_PRIMARYMONO | DSCAPS_PRIMARYSTEREO | DSCAPS_PRIMARY8BIT | DSCAPS_PRIMARY16BIT |
                    DSCAPS_CONTINUOUSRATE | DSCAPS_SECONDARYMONO | DSCAPS_SECONDARYSTEREO | DSCAPS_SECONDARY8BIT |
                    DSCAPS_SECONDARY16BIT;
    caps->dwMinSecondarySampleRate = DSBFREQUENCY_MIN;
    caps->dwMaxSecondarySampleRate = DSBFREQUENCY_MAX;
    caps->dwPrimaryBuffers = 1;
    caps->dwMaxHwMixingAllBuffers = caps->dwMaxHwMixingStaticBuffers = caps->dwMaxHwMixingStreamingBuffers = 128;
    caps->dwFreeHwMixingAllBuffers = caps->dwFreeHwMixingStaticBuffers = caps->dwFreeHwMixingStreamingBuffers = 128;
    caps->dwMaxHw3DAllBuffers = caps->dwMaxHw3DStaticBuffers = caps->dwMaxHw3DStreamingBuffers = 128;
    caps->dwFreeHw3DAllBuffers = caps->dwFreeHw3DStaticBuffers = caps->dwFreeHw3DStreamingBuffers = 128;
    return DS_OK;
  }
  HRESULT DuplicateSoundBuffer(IDirectSoundBuffer* original, IDirectSoundBuffer** out) override {
    if (!original || !out) return DSERR_INVALIDPARAM;
    auto* o = static_cast<Buffer*>(original);
    if (o->primary) return DSERR_INVALIDCALL;
    auto* b = new Buffer;
    b->flags = o->flags;
    b->format = o->format;
    b->data = o->data;
    std::lock_guard<std::mutex> lock(g_mix);
    b->volume = o->volume, b->pan = o->pan, b->frequency = o->frequency, b->p3d = o->p3d;
    *out = b;
    return DS_OK;
  }
  HRESULT SetCooperativeLevel(HWND, DWORD) override { return DS_OK; }
  HRESULT Compact() override { return DS_OK; }
  HRESULT GetSpeakerConfig(LPDWORD v) override {
    if (v) *v = DSSPEAKER_STEREO;
    return DS_OK;
  }
  HRESULT SetSpeakerConfig(DWORD) override { return DS_OK; }
  HRESULT Initialize(LPCGUID) override { return DSERR_ALREADYINITIALIZED; }
  HRESULT VerifyCertification(LPDWORD v) override {
    if (v) *v = 0;  // DS_UNCERTIFIED
    return DS_OK;
  }
};

HRESULT DirectSoundCreate8(LPCGUID, LPDIRECTSOUND8* out, LPUNKNOWN) {
  if (!out) return DSERR_INVALIDPARAM;
  StartOutput();
  *out = new Device;
  return DS_OK;
}
HRESULT DirectSoundEnumerateA(LPDSENUMCALLBACKA callback, LPVOID context) {
  if (callback) callback(nullptr, "Primary Sound Driver", "", context);
  return DS_OK;
}

}  // namespace

namespace t3r::win32 {
void RegisterDirectSound() {
  RegisterProc("dsound.dll", "DirectSoundCreate8", reinterpret_cast<void*>(&DirectSoundCreate8));
  RegisterProc("dsound.dll", "DirectSoundEnumerateA", reinterpret_cast<void*>(&DirectSoundEnumerateA));
}
}  // namespace t3r::win32
