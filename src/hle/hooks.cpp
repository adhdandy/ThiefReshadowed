// The game hooks that config/recomp.toml patches into the recompiled code
// (recomp.h, "host interface"), for the 64-bit host, with guest memory read
// through T3R_PTR. Mods' texture overrides (t3r_ibt_directory) are in
// mods.cpp.
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/log.h"
#include "core/dxt.h"
#include "hle/com.h"
#include "hle/hle.h"

#include <windows.h>

namespace {

using namespace t3r::hle;

std::unordered_set<uint32_t> g_deadHandles;
std::vector<std::string> g_pendingSections;

constexpr uint32_t kGameObject = 0x10F35DC4;         // created by 0x109E51F0
constexpr uint32_t kSetSectionName = 0x109E53B0;     // thiscall (const char*), ret 4

// Calls a guest thiscall/stdcall function whose arguments are already pushed.
void CallPushed(Ctx* c, uint32_t target) {
  PUSH32(0u);
  t3r_call(c, target);
}

// --- level travel ---
constexpr uint32_t kTravelUrl = 0x10F34AD8;        // char[0x400] built by the travel code
constexpr uint32_t kRequestingExit = 0x10F46D84;   // GIsRequestingExit
constexpr uint32_t kQuickShutdown = 0x10F01151;    // bool, [Engine.Engine] QuickShutdown
std::string g_restartUrl;

void RequestTravel(const std::string& url) {
  g_restartUrl = url;
  W8(kTravelUrl, 0u);      // WinMain's final teardown would hand it to Ion Launcher
  W8(kQuickShutdown, 1u);  // as shipped: no teardown, the host drops the run (recomp.toml)
  T3R_LOG("travel: restarting the engine for \"%s\"", url.c_str());
  PostQuitMessage(0);
  W32(kRequestingExit, 1u);
}

}  // namespace

// Leaves the game as its menu does, the main loop ending after the frame.
void t3r::hle::RequestExit() {
  W8(kQuickShutdown, 1u);
  PostQuitMessage(0);
  W32(kRequestingExit, 1u);
}

namespace {

// Test hook: with T3R_TEST_TRAVEL="url|url|...", travels to each URL in turn,
// 15 s after start and then every 70 s.
void TravelTestHook() {
  using Clock = std::chrono::steady_clock;
  static Clock::time_point next = Clock::now() + std::chrono::seconds(15);
  static unsigned fired = 0;
  const char* env = std::getenv("T3R_TEST_TRAVEL");
  if (!env || Clock::now() < next) return;
  std::vector<std::string> urls;
  for (std::string rest = env; !rest.empty();) {
    const size_t bar = rest.find('|');
    urls.push_back(rest.substr(0, bar));
    rest = bar == std::string::npos ? "" : rest.substr(bar + 1);
  }
  if (fired < urls.size()) {
    next = Clock::now() + std::chrono::seconds(70);
    T3R_LOG("travel: TEST trigger %u \"%s\"", fired + 1, urls[fired].c_str());
    RequestTravel(urls[fired++]);
  }
}

}  // namespace

extern "C" {

// Resource handles the resource manager has freed (see recomp.toml).
void t3r_resource_freed(uint32_t handle) { g_deadHandles.insert(handle); }
int t3r_resource_dead(uint32_t handle) { return g_deadHandles.count(handle) != 0; }
void t3r_resource_created(uint32_t handle) { g_deadHandles.erase(handle); }

void t3r_static_mesh_no_material(uint32_t mesh) {
  static bool logged = false;
  if (!logged) T3R_LOG("static mesh %08X has no material; not drawn", mesh);
  logged = true;
}

// Section names set before the game object exists.
void t3r_section_name_early(Ctx* c) {
  std::string name;
  for (uint32_t a = R32(c->esp); name.size() < 512; ++a) {
    const uint8_t ch = R8(a);
    if (!ch) break;
    name.push_back(static_cast<char>(ch));
  }
  T3R_LOG("section name \"%s\" before the game object: set once it exists", name.c_str());
  g_pendingSections.push_back(std::move(name));
}
void t3r_section_name_replay(Ctx* c) {
  const uint32_t object = R32(kGameObject);
  if (g_pendingSections.empty() || !object) return;
  const uint32_t esp = c->esp, ecx = c->ecx, eax = c->eax, edx = c->edx;
  for (const std::string& name : g_pendingSections) {
    c->esp = (esp - static_cast<uint32_t>(name.size()) - 1u) & ~3u;
    const uint32_t text = c->esp;
    std::memcpy(T3R_PTR(text), name.c_str(), name.size() + 1);
    PUSH32(text);
    c->ecx = object;
    CallPushed(c, kSetSectionName);
  }
  c->esp = esp;
  c->ecx = ecx;
  c->eax = eax;
  c->edx = edx;
  g_pendingSections.clear();
}

// Level travel: the original game ends the process and
// has Ion Launcher start a new one with the destination URL. Here the run ends
// with the game's quick shutdown, and when the guest entry returns the host runs
// it again with the URL as its command line (thread.cpp, RunGuestEntry).
void t3r_travel_request(void) {
  const char* url = reinterpret_cast<const char*>(T3R_PTR(kTravelUrl));
  RequestTravel(std::string(url, strnlen(url, 0x400)));
}
void t3r_travel_tick(Ctx*) {
  TravelTestHook();
}
int t3r_restart_begin(void) {
  if (g_restartUrl.empty()) return 0;
  const std::string& cmd = GuestCommandLine();
  const size_t exeEnd = cmd[0] == '"' ? cmd.find('"', 1) + 1 : cmd.find(' ');
  SetGuestCommandLine(cmd.substr(0, exeEnd) + " " + g_restartUrl);
  T3R_LOG("travel: starting the game again with \"%s\"", g_restartUrl.c_str());
  g_restartUrl.clear();
  g_deadHandles.clear();
  g_pendingSections.clear();
  RequestRestart();
  return 1;
}
int t3r_restart_pending(void) { return !g_restartUrl.empty(); }
// Startup movies: always skipped, straight to the main menu.
int t3r_show_intro_movies(int found, int value) {
  T3R_LOG("startup movies: skipped (game setting %s)", found ? (value ? "on" : "off") : "absent");
  return 0;
}

// The front-end cursor: the game's own `pos += delta` for now.
// Replaces the game's per-axis `pos += delta` for its front-end cursor (X at
// +0x818, Y at +0x814 of the input state). While the menu pointer is shown
// and the game window is active, the game's position is the Windows cursor
// (both axes), so buttons react under the arrow. The Windows cursor itself is
// never moved here: a delta can arrive before Windows has moved the pointer.
void t3r_menu_cursor_axis(Ctx*, uint32_t field, uint32_t delta, int axis) {
  const uint32_t state = field - (axis ? 0x814u : 0x818u);
  NoteCursorState(state);
  int32_t x, y;
  if (!MenuCursorVisible() || !PointerInBackBuffer(&x, &y)) {
    W32(field, R32(field) + delta);  // original behaviour
    return;
  }
  W32(state + 0x818u, static_cast<uint32_t>(x));
  W32(state + 0x814u, static_cast<uint32_t>(y));
}

// 0x10906DC0: "is there a default.ini in this folder?", asked of the disk
// once per folder.
void t3r_ovr_has_default_ini(Ctx* c) {
  constexpr uint32_t kBuffer = 0x10F2BFF0u;
  static std::mutex lock;
  static std::unordered_map<std::string, bool> known;
  char* buf = reinterpret_cast<char*>(T3R_PTR(kBuffer));
  const char* folder = reinterpret_cast<const char*>(T3R_PTR(R32(c->esp + 4u)));
  size_t len = std::strlen(folder);
  std::memmove(buf, folder, len);
  if (buf[static_cast<ptrdiff_t>(len) - 1] != '\\') buf[len++] = '\\';
  std::memcpy(buf + len, "default.ini", sizeof "default.ini");
  bool found;
  {
    std::lock_guard<std::mutex> guard(lock);
    std::string key = buf;
    for (char& ch : key) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    auto it = known.find(key);
    if (it == known.end()) {
      found = GetFileAttributesA(buf) != INVALID_FILE_ATTRIBUTES;
      known.emplace(key, found);
    } else {
      found = it->second;
    }
  }
  c->eax = found ? 1u : 0u;
  c->ecx = found;
  c->edx = 0x10E480A0u;  // the "default.ini" literal, as the original leaves it
  c->esp += 4u;          // ret (cdecl: the caller pops the argument)
}

// D3DXLoadSurfaceFromSurface(dst, dstPalette, dstRect, src, srcPalette,
// srcRect, filter, colorKey) at its entry ([esp] the return address): an
// unfiltered same-size copy between A8R8G8B8 / X8R8G8B8 and DXT1/3/5 is done
// natively (core/dxt); anything
// else goes on to the game's D3DX. Returns 1 when done here.
int t3r_fast_load_surface(Ctx* c) {
  using namespace t3r::dxt;
  constexpr uint32_t kA8R8G8B8 = 21, kX8R8G8B8 = 22, kFilterNone = 1, kLockReadOnly = 0x10;
  auto argb = [](uint32_t f) { return f == kA8R8G8B8 || f == kX8R8G8B8; };
  auto dxt = [](uint32_t f) { return f == kDXT1 || f == kDXT3 || f == kDXT5; };
  const uint32_t a = c->esp + 4u;
  if (!R32(a) || !R32(a + 12) || R32(a + 4) || R32(a + 8) || R32(a + 16) || R32(a + 20) ||
      R32(a + 24) != kFilterNone || R32(a + 28))
    return 0;
  void* dst = t3r::hle::Native(R32(a));
  void* src = t3r::hle::Native(R32(a + 12));
  if (!dst || !src) return 0;
  uint32_t sd[8] = {}, dd[8] = {};  // D3DSURFACE_DESC: Format .. Width, Height
  auto slot = [](void* o, int i) { return reinterpret_cast<void**>(*reinterpret_cast<void***>(o))[i]; };
  using GetDesc = long(__stdcall*)(void*, uint32_t*);
  using Lock = long(__stdcall*)(void*, void*, const void*, uint32_t);
  using Unlock = long(__stdcall*)(void*);
  if (reinterpret_cast<GetDesc>(slot(src, 8))(src, sd) < 0 || reinterpret_cast<GetDesc>(slot(dst, 8))(dst, dd) < 0)
    return 0;
  const bool encode = argb(sd[0]) && dxt(dd[0]);
  const bool decode = dxt(sd[0]) && argb(dd[0]);
  if (!(encode || decode) || sd[6] != dd[6] || sd[7] != dd[7] || !sd[6] || !sd[7]) return 0;
  struct {
    int pitch;
    void* bits;
  } sl{}, dl{};
  if (reinterpret_cast<Lock>(slot(src, 9))(src, &sl, nullptr, kLockReadOnly) < 0) return 0;
  if (reinterpret_cast<Lock>(slot(dst, 9))(dst, &dl, nullptr, 0) < 0) {
    reinterpret_cast<Unlock>(slot(src, 10))(src);
    return 0;
  }
  if (encode)
    Compress(static_cast<const uint8_t*>(sl.bits), sl.pitch, sd[0] == kA8R8G8B8, sd[6], sd[7], dd[0],
             static_cast<uint8_t*>(dl.bits), dl.pitch);
  else
    Decompress(static_cast<const uint8_t*>(sl.bits), sl.pitch, sd[0], sd[6], sd[7], dd[0] == kA8R8G8B8,
               static_cast<uint8_t*>(dl.bits), dl.pitch);
  reinterpret_cast<Unlock>(slot(dst, 10))(dst);
  reinterpret_cast<Unlock>(slot(src, 10))(src);
  c->eax = 0;          // D3D_OK
  c->esp += 4u + 32u;  // ret 0x20
  return 1;
}

// The loading screen: a few redraws a second.
int t3r_loading_redraw_due(void) {
  using Clock = std::chrono::steady_clock;
  static Clock::time_point last{};
  const Clock::time_point now = Clock::now();
  if (last.time_since_epoch().count() && now - last < std::chrono::milliseconds(250)) return 0;
  last = now;
  return 1;
}

}  // extern "C"
