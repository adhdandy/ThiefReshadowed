// binkw32.dll for the 64-bit host: the game's movies (cutscenes, logos) and
// video textures (the main menu's background), decoded by core/bink.h.
//
// T3Main.exe delay-loads binkw32 and drives it directly. The movie player
// calls BinkSetSoundSystem(BinkOpenDirectSound, its IDirectSound) and
// BinkOpen(path, 0); the video-texture player calls BinkOpen(path, 0x4080000).
// Then, each time it renders: if BinkWait returns 0, BinkDoFrame, then
// BinkCopyToBuffer into a locked texture, then BinkNextFrame (which wraps to
// frame 1 after the last; the movie player stops at the last frame instead).
//
// The handle is a BINK structure in guest memory, of which the game reads
// Width, Height, Frames and FrameNum. Audio (the first track) plays through a
// streaming buffer of the game's DirectSound device, fed by a host thread.
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <dsound.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "core/bink.h"
#include "hle/com.h"

namespace t3r::hle {
namespace {

using Clock = std::chrono::steady_clock;

// Fields of the guest BINK structure.
constexpr uint32_t kWidth = 0, kHeight = 4, kFrames = 8, kFrameNum = 12, kLastFrameNum = 16, kFrameRate = 20,
                   kFrameRateDiv = 24, kBinkSize = 0x400;
constexpr uint32_t kFromMemory = 0x04000000, kFileHandle = 0x00800000;

// The file, from a path or from guest memory (kept as a copy).
struct Source {
  std::string path;
  std::shared_ptr<const std::vector<uint8_t>> image;
  bool Open(bink::File* f, std::string* error) const {
    if (image) return f->OpenMemory(image->data(), image->size(), error);
#ifdef T3R_WIN32_COMPAT
    // The install is the compatibility layer's (packaged files): read through it.
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      *error = "cannot open the file";
      return false;
    }
    std::shared_ptr<void> file(h, [](void* p) { CloseHandle(p); });
    return f->OpenReader(
        [file](uint32_t offset, void* dst, size_t size) {
          OVERLAPPED at{};
          at.Offset = offset;
          DWORD got = 0;
          return ReadFile(file.get(), dst, static_cast<DWORD>(size), &got, &at) && got == size;
        },
        error);
#else
    return f->Open(path.c_str(), error);
#endif
  }
};

// Streams the first audio track into a DirectSound buffer until the track
// ends or Stop.
class AudioStream {
 public:
  AudioStream(const Source& source, IDirectSound8* ds, LONG volume) : source_(source), ds_(ds), volume_(volume) {
    ds_->AddRef();
    thread_ = std::thread([this] { Run(); });
  }
  ~AudioStream() {
    stop_ = true;
    thread_.join();
    ds_->Release();
  }
  void Start() { start_ = true; }
  void SetVolume(LONG v) { volume_ = v; }

 private:
  void Run() {
    bink::File file;
    std::string error;
    if (!source_.Open(&file, &error)) return;
    const bink::Info& info = file.info();
    bink::Audio decoder(info);
    WAVEFORMATEX wf = {};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = static_cast<WORD>(info.channels);
    wf.nSamplesPerSec = info.sampleRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = static_cast<WORD>(wf.nChannels * 2);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    const DWORD size = (wf.nAvgBytesPerSec / 2) / wf.nBlockAlign * wf.nBlockAlign;  // half a second
    DSBUFFERDESC desc = {sizeof desc};
    desc.dwFlags = DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_CTRLVOLUME | DSBCAPS_GLOBALFOCUS;
    desc.dwBufferBytes = size;
    desc.lpwfxFormat = &wf;
    IDirectSoundBuffer* buffer = nullptr;
    HRESULT hr = ds_->CreateSoundBuffer(&desc, &buffer, nullptr);
    if (FAILED(hr)) {
      T3R_LOG("bink: no sound buffer (%08lX)", hr);
      return;
    }

    std::vector<uint8_t> packet;
    std::vector<int16_t> pcm;
    size_t used = 0;  // samples of pcm already written
    uint32_t frame = 0;
    DWORD silence = 0;  // bytes written after the track ended
    // Writes bytes at offset; false once the track and a buffer's worth of
    // silence after it are written.
    auto fill = [&](DWORD offset, DWORD bytes) {
      void *p1, *p2;
      DWORD n1, n2;
      if (FAILED(buffer->Lock(offset, bytes, &p1, &n1, &p2, &n2, 0))) return true;
      for (auto [p, n] : {std::pair{p1, n1}, std::pair{p2, n2}}) {
        auto* out = static_cast<int16_t*>(p);
        for (DWORD i = 0; i < n / 2; ++i) {
          while (used == pcm.size() && frame < info.frames) {
            pcm.clear();
            used = 0;
            if (!file.Read(frame++, &packet, nullptr) ||
                (!packet.empty() && !decoder.Decode(packet.data(), packet.size(), &pcm)))
              frame = info.frames;  // stop at a bad packet
          }
          if (used < pcm.size()) {
            out[i] = pcm[used++];
          } else {
            out[i] = 0;
            silence += 2;
          }
        }
      }
      buffer->Unlock(p1, n1, p2, n2);
      return silence < size;
    };

    fill(0, size);
    while (!start_ && !stop_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    LONG volume = volume_;
    buffer->SetVolume(volume);
    if (!stop_) buffer->Play(0, 0, DSBPLAY_LOOPING);
    DWORD written = 0;  // where the next bytes go
    while (!stop_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      if (volume != volume_) buffer->SetVolume(volume = volume_);
      DWORD play = 0, write = 0;
      if (FAILED(buffer->GetCurrentPosition(&play, &write))) break;
      const DWORD free = (play + size - written) % size;
      if (!free) continue;
      const bool more = fill(written, free);
      written = (written + free) % size;
      if (!more) break;
    }
    buffer->Stop();
    buffer->Release();
  }

  Source source_;
  IDirectSound8* ds_;
  std::atomic<LONG> volume_;
  std::atomic<bool> start_{false}, stop_{false};
  std::thread thread_;
};

struct Player {
  uint32_t guest = 0;  // the BINK structure
  Source source;
  bink::File file;
  std::unique_ptr<bink::Video> video;
  std::vector<uint8_t> packet;
  int64_t decoded = -1;  // the frame index in the decoder
  bool started = false;
  Clock::time_point start;
  uint64_t shown = 0;  // frames decoded since the clock started
  std::unique_ptr<AudioStream> audio;
  uint32_t copies = 0;
  bool movie = false;  // played from its file: not a level's video texture or the title background

  Clock::duration Period() const {
    const bink::Info& i = file.info();
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(i.fpsDen) / i.fpsNum));
  }
};

std::mutex g_mutex;
std::unordered_map<uint32_t, std::unique_ptr<Player>> g_players;
IDirectSound8* g_sound = nullptr;  // from BinkSetSoundSystem
Clock::time_point g_movieDrawn{};  // when a movie last gave a picture

Player* Find(uint32_t b) {
  auto it = g_players.find(b);
  return it == g_players.end() ? nullptr : it->second.get();
}

// Bink volume (32768 = unchanged, up to 65536) as DirectSound attenuation.
LONG DsVolume(uint32_t v) {
  if (!v) return DSBVOLUME_MIN;
  const double db100 = 2000.0 * std::log10(v / 32768.0);
  return static_cast<LONG>(std::clamp(db100, double(DSBVOLUME_MIN), double(DSBVOLUME_MAX)));
}

#define BINK(name, bytes) \
  uint32_t Bink_##name(Ctx*, Args a); \
  const Registration bink_##name("binkw32.dll", "_" #name "@" #bytes, bytes, Bink_##name); \
  uint32_t Bink_##name(Ctx*, Args a)

BINK(BinkOpen, 8) {
  const uint32_t name = a[0], flags = a[1];
  auto p = std::make_unique<Player>();
  if (flags & kFileHandle) {
    T3R_LOG("bink: open by file handle is not supported");
    return 0;
  }
  const uint8_t* bytes = name ? reinterpret_cast<const uint8_t*>(T3R_PTR(name)) : nullptr;
  if (!bytes) return 0;
  if ((flags & kFromMemory) && bytes[0] == 'B' && bytes[1] == 'I' && bytes[2] == 'K') {
    const uint32_t size = (bytes[4] | bytes[5] << 8 | bytes[6] << 16 | uint32_t(bytes[7]) << 24) + 8;
    p->source.image = std::make_shared<const std::vector<uint8_t>>(bytes, bytes + size);
    p->source.path = "(memory)";
  } else {
    p->source.path = reinterpret_cast<const char*>(bytes);
    std::string modded;
    if (ModPath(p->source.path.c_str(), &modded)) p->source.path = modded;
  }
  std::string error;
  if (!p->source.Open(&p->file, &error)) {
    T3R_LOG("bink: cannot open \"%s\": %s", p->source.path.c_str(), error.c_str());
    return 0;
  }
  // The title screen's background (T3UI.ini's Background_Movie_Video,
  // looptop_01) is a file too, but the menu over it is no movie.
  std::string lower = p->source.path;
  for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  p->movie = !(flags & kFromMemory) && lower.find("looptop") == std::string::npos;
  const bink::Info& info = p->file.info();
  p->video = std::make_unique<bink::Video>(info);
  p->guest = GuestAlloc(kBinkSize);
  if (!p->guest) return 0;
  W32(p->guest + kWidth, info.width);
  W32(p->guest + kHeight, info.height);
  W32(p->guest + kFrames, info.frames);
  W32(p->guest + kFrameNum, 1);
  W32(p->guest + kLastFrameNum, 0);
  W32(p->guest + kFrameRate, info.fpsNum);
  W32(p->guest + kFrameRateDiv, info.fpsDen);
  std::lock_guard lock(g_mutex);
  if (info.audioTracks && info.audioDct && g_sound) p->audio = std::make_unique<AudioStream>(p->source, g_sound, DSBVOLUME_MAX);
  T3R_LOG("bink: open \"%s\" flags=%08X: %ux%u, %u frames at %.2f fps, %s", p->source.path.c_str(), flags, info.width,
          info.height, info.frames, double(info.fpsNum) / info.fpsDen,
          p->audio ? "with sound" : info.audioTracks ? "sound not played" : "no sound");
  const uint32_t g = p->guest;
  g_players[g] = std::move(p);
  return g;
}

BINK(BinkClose, 4) {
  std::unique_ptr<Player> p;
  {
    std::lock_guard lock(g_mutex);
    auto it = g_players.find(a[0]);
    if (it == g_players.end()) return 0;
    p = std::move(it->second);
    g_players.erase(it);
  }
  T3R_LOG("bink: close \"%s\" after %u copies", p->source.path.c_str(), p->copies);
  p->audio.reset();
  GuestFree(p->guest);
  return 0;
}

// 0 when the next frame is due.
BINK(BinkWait, 4) {
  std::lock_guard lock(g_mutex);
  Player* p = Find(a[0]);
  if (!p) return 0;
  const Clock::time_point now = Clock::now();
  if (!p->started) {
    p->started = true;
    p->start = now;
    if (p->audio) p->audio->Start();
    return 0;
  }
  const Clock::time_point due = p->start + p->Period() * p->shown;
  if (now < due) return 1;
  // Far behind (the game was loading): a silent video resumes from now.
  if (!p->audio && now - due > std::chrono::milliseconds(250)) p->start = now - p->Period() * p->shown;
  return 0;
}

BINK(BinkDoFrame, 4) {
  std::lock_guard lock(g_mutex);
  Player* p = Find(a[0]);
  if (!p) return 0;
  const uint32_t frames = p->file.info().frames;
  const uint32_t target = std::clamp<uint32_t>(R32(p->guest + kFrameNum), 1, frames) - 1;
  if (p->decoded == target) return 0;
  // Decoding goes forward from the last frame decoded, or from frame 0 (a keyframe).
  int64_t next = target > p->decoded ? p->decoded + 1 : 0;
  for (; next <= target; ++next) {
    if (!p->file.Read(static_cast<uint32_t>(next), nullptr, &p->packet) ||
        !p->video->Decode(p->packet.data(), p->packet.size())) {
      T3R_LOG("bink: \"%s\" frame %lld does not decode", p->source.path.c_str(), static_cast<long long>(next + 1));
      p->decoded = target;  // keep the picture and move on
      return 0;
    }
    p->decoded = next;
  }
  ++p->shown;
  return 0;
}

BINK(BinkNextFrame, 4) {
  std::lock_guard lock(g_mutex);
  Player* p = Find(a[0]);
  if (!p) return 0;
  const uint32_t n = R32(p->guest + kFrameNum);
  W32(p->guest + kLastFrameNum, n);
  W32(p->guest + kFrameNum, n >= p->file.info().frames ? 1 : n + 1);
  return 0;
}

// (bink, dest, pitch, rows, x, y, surface type and flags); 0 on success.
BINK(BinkCopyToBuffer, 28) {
  std::lock_guard lock(g_mutex);
  Player* p = Find(a[0]);
  if (!p || !a[1]) return static_cast<uint32_t>(-1);
  const uint32_t type = a[6] & 0xF;
  if (type < 3 || type > 6) {  // 32-bit BGRx, RGBx, BGRA, RGBA
    static bool logged = false;
    if (!logged) T3R_LOG("bink: surface type %u is not supported", type);
    logged = true;
    return static_cast<uint32_t>(-1);
  }
  const int32_t pitch = static_cast<int32_t>(a[2]);
  uint8_t* dst = reinterpret_cast<uint8_t*>(T3R_PTR(a[1] + a[5] * pitch + a[4] * 4));
  const bink::Info& info = p->file.info();
  p->video->Convert(dst, pitch, a[3], info.width, type == 4 || type == 6);
  ++p->copies;
  if (p->movie) g_movieDrawn = Clock::now();
  return 0;
}

// (open function, its parameter): the game passes BinkOpenDirectSound and its
// IDirectSound.
BINK(BinkSetSoundSystem, 8) {
  void* ds = Native(a[1]);
  if (!ds && a[1]) ds = Native(R32(a[1]));
  std::lock_guard lock(g_mutex);
  if (g_sound) g_sound->Release();
  g_sound = static_cast<IDirectSound8*>(ds);
  if (g_sound) g_sound->AddRef();
  return g_sound ? 1 : 0;
}
BINK(BinkOpenDirectSound, 4) { return 1; }

// (bink, track, volume)
BINK(BinkSetVolume, 12) {
  std::lock_guard lock(g_mutex);
  if (Player* p = Find(a[0]); p && p->audio) p->audio->SetVolume(DsVolume(a[2]));
  return 0;
}

// The game's allocator for binkw32: the host's decoder uses its own.
BINK(RADSetMemory, 8) { return 0; }

}  // namespace
bool MoviePlaying() {
  std::lock_guard lock(g_mutex);
  return g_movieDrawn.time_since_epoch().count() && Clock::now() - g_movieDrawn < std::chrono::milliseconds(500);
}

// Between runs: movies the game left open, and the sound device it gave.
void StopBink() {
  std::unordered_map<uint32_t, std::unique_ptr<Player>> players;
  {
    std::lock_guard lock(g_mutex);
    players.swap(g_players);
    // Our reference; if the game still has the device, releasing what the
    // game left takes it (dsound.cpp) and counts ours.
    if (g_sound && !Wrapped(g_sound)) g_sound->Release();
    g_sound = nullptr;
  }
  for (auto& [guest, p] : players) {
    p->audio.reset();
    GuestFree(guest);
  }
  if (!players.empty()) T3R_LOG("restart: closed %zu movie(s)", players.size());
}

}  // namespace t3r::hle
