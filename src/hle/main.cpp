// ThiefReshadowed, 64-bit host: start-up on Windows. Reserves the guest's 4 GB, maps
// T3Main.exe into it, binds its imports to the host's implementations and
// runs the recompiled entry point.
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "hle/hle.h"

namespace t3r::hle {
namespace {

std::string g_exePath, g_gameRoot, g_commandLine;
Ini g_ini;

// Test runs set T3R_NO_DIALOG so a stop does not wait on a message box.
void Report(const char* msg) {
  if (!GetEnvironmentVariableA("T3R_NO_DIALOG", nullptr, 0)) MessageBoxA(nullptr, msg, "ThiefReshadowed", MB_ICONERROR | MB_OK);
}

bool FileExists(const std::wstring& p) {
  const DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring WithSlash(std::wstring p) {
  if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += L'\\';
  return p;
}

std::wstring FindSystemDir(const Ini& ini, const std::wstring& home, const std::wstring& argDir) {
  std::vector<std::wstring> candidates;
  if (!argDir.empty()) candidates.push_back(WithSlash(argDir));
  const std::wstring iniDir = ini.GetString(L"Game", L"GameDir", L"");
  if (!iniDir.empty()) candidates.push_back(WithSlash(iniDir));
  std::wstring walk = home;
  for (int i = 0; i < 4 && walk.size() > 3; ++i) {
    candidates.push_back(walk);
    walk = walk.substr(0, walk.find_last_of(L'\\', walk.size() - 2) + 1);
  }
  for (const auto& c : candidates) {
    if (FileExists(c + L"System\\T3Main.exe")) return c + L"System\\";
    if (FileExists(c + L"T3Main.exe")) return c;
  }
  return {};
}

[[noreturn]] void Die(const std::string& msg) {
  T3R_LOG("FATAL: %s", msg.c_str());
  log::Close();
  Report(msg.c_str());
  ExitProcess(1);
}

// A crash in host or recompiled code: where, and the guest state.
LONG WINAPI Crashed(EXCEPTION_POINTERS* ep) {
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  const uintptr_t pc = reinterpret_cast<uintptr_t>(er->ExceptionAddress);
  HMODULE mod = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(pc), &mod);
  char name[MAX_PATH] = "?";
  if (mod) {
    GetModuleFileNameA(mod, name, sizeof name);
    if (const char* slash = std::strrchr(name, '\\')) std::memmove(name, slash + 1, std::strlen(slash));
  }
  char where[MAX_PATH + 32];
  std::snprintf(where, sizeof where, "%s+%llX", name,
                static_cast<unsigned long long>(pc - reinterpret_cast<uintptr_t>(mod)));
  char detail[160] = "";
  if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
    const uintptr_t at = er->ExceptionInformation[1];
    const uintptr_t base = reinterpret_cast<uintptr_t>(t3r_membase);
    if (at >= base && at - base < (uintptr_t{1} << 32) + 0x10000)
      std::snprintf(detail, sizeof detail, "; %s guest address %08llX", er->ExceptionInformation[0] ? "writing" : "reading",
                    static_cast<unsigned long long>(at - base));
    else
      std::snprintf(detail, sizeof detail, "; %s host address %llX", er->ExceptionInformation[0] ? "writing" : "reading",
                    static_cast<unsigned long long>(at));
  }
  const uint32_t guestFn = rt::GuestFunctionForHost(pc);
  Fatal(Current(), "host exception %08lX at %s (guest function %08X)%s", er->ExceptionCode, where, guestFn, detail);
}

DWORD WINAPI GameThread(LPVOID) {
  RunGuestEntry(8u << 20);
  log::Close();
  return 0;
}

}  // namespace

const std::string& GameExePath() { return g_exePath; }
const std::string& GuestCommandLine() { return g_commandLine; }
void SetGuestCommandLine(const std::string& commandLine) { g_commandLine = commandLine; }
const std::string& GameRoot() { return g_gameRoot; }
bool IniString(const char* section, const char* key, std::string* out) {
  std::wstring v;
  if (!g_ini.TryGetString(Widen(section).c_str(), Widen(key).c_str(), &v)) return false;
  *out = Narrow(v);
  return true;
}
int IniInt(const char* section, const char* key, int def) {
  return g_ini.GetInt(Widen(section).c_str(), Widen(key).c_str(), def);
}

namespace {
DisplaySettings g_display;
void LoadDisplaySettings() {
  DisplaySettings& d = g_display;
  d.vsync = IniInt("Graphics", "VSync", 1) != 0 ? 1 : 0;  // an old -1 (the game's setting) is on
  d.maxFps = IniInt("Graphics", "MaxFPS", 0);
  d.borderless = IniInt("Graphics", "Borderless", 0) != 0;
  d.windowed = !d.borderless && IniInt("Graphics", "Windowed", 0) != 0;
  d.customWidth = IniInt("Graphics", "CustomWidth", 0);
  d.customHeight = IniInt("Graphics", "CustomHeight", 0);
  d.captureMouse = IniInt("Input", "CaptureMouse", 1) != 0;
  d.dpiAware = IniInt("Input", "DpiAware", 1) != 0;
  d.hdr = IniInt("Graphics", "HDR", 0) != 0;
  d.hdrWhite = std::clamp(IniInt("Graphics", "HDRWhite", 200), 80, 500);
  d.hdrBlack = std::clamp(IniInt("Graphics", "HDRBlack", 0), -10, 10);
  const auto fov = [&d](const char* key) {
    const int v = IniInt("Graphics", key, 0);
    return v <= 0 ? 0 : std::clamp(v, d.kFovMin, d.kFovMax);
  };
  d.firstPersonFov = fov("FirstPersonFOV");
  d.thirdPersonFov = fov("ThirdPersonFOV");
  T3R_LOG("display: %s, %dx%d, vsync %d, max fps %d, capture mouse %d",
          d.borderless ? "borderless" : d.windowed ? "windowed" : "fullscreen", d.customWidth, d.customHeight,
          d.vsync, d.maxFps, d.captureMouse);
}
// Large Windows font scaling would virtualise the game's coordinates (a
// frozen or hidden cursor): the process is DPI-aware before any window.
void MakeDpiAware() {
  if (!g_display.dpiAware) return;
  BOOL ok = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (!ok) ok = SetProcessDPIAware();
  T3R_LOG("window: DPI awareness %s", ok ? "enabled" : "unchanged");
}
}  // namespace
const DisplaySettings& Display() { return g_display; }

void SetDisplay(const DisplaySettings& d) {
  DisplaySettings& o = g_display;
  const auto put = [](const wchar_t* key, int value) { g_ini.SetInt(L"Graphics", key, value); };
  if (d.vsync != o.vsync) put(L"VSync", d.vsync);
  if (d.maxFps != o.maxFps) put(L"MaxFPS", d.maxFps);
  if (d.borderless != o.borderless || d.windowed != o.windowed) {
    put(L"Borderless", d.borderless);
    put(L"Windowed", d.windowed);
  }
  if (d.customWidth != o.customWidth || d.customHeight != o.customHeight) {
    put(L"CustomWidth", d.customWidth);
    put(L"CustomHeight", d.customHeight);
  }
  if (d.hdr != o.hdr) put(L"HDR", d.hdr);
  if (d.hdrWhite != o.hdrWhite) put(L"HDRWhite", d.hdrWhite);
  if (d.hdrBlack != o.hdrBlack) put(L"HDRBlack", d.hdrBlack);
  if (d.firstPersonFov != o.firstPersonFov) put(L"FirstPersonFOV", d.firstPersonFov);
  if (d.thirdPersonFov != o.thirdPersonFov) put(L"ThirdPersonFOV", d.thirdPersonFov);
  o = d;
  T3R_LOG("display: now %s, %dx%d, vsync %d, max fps %d (t3r.ini updated)",
          d.borderless ? "borderless" : d.windowed ? "windowed" : "fullscreen", d.customWidth, d.customHeight,
          d.vsync, d.maxFps);
}

void Fatal(Ctx* c, const char* fmt, ...) {
  char what[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(what, sizeof what, fmt, ap);
  va_end(ap);
  char msg[1024];
  if (c)
    std::snprintf(msg, sizeof msg,
                  "ThiefReshadowed: %s\n\neax=%08X ecx=%08X edx=%08X ebx=%08X\nesp=%08X ebp=%08X esi=%08X edi=%08X", what,
                  c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
  else
    std::snprintf(msg, sizeof msg, "ThiefReshadowed: %s", what);
  T3R_LOG("FATAL: %s", msg);
  if (c) {
    // Return addresses on the guest stack: an approximate call stack.
    char line[1024];
    int n = std::snprintf(line, sizeof line, "guest stack (esp %08X):", c->esp);
    for (uint32_t p = c->esp, k = 0; k < 4096 && n < static_cast<int>(sizeof line) - 12 && Readable(p, 4);
         p += 4, ++k) {
      const uint32_t v = R32(p);
      if (v >= Image().textLo && v < Image().textHi) n += std::snprintf(line + n, sizeof line - n, " %08X", v);
    }
    T3R_LOG("%s", line);
  }
  log::Close();
  Report(msg);
  ExitProcess(3);
}

}  // namespace t3r::hle

extern "C" void t3r_fatal(Ctx* c, uint32_t va, const char* what, const char* detail) {
  t3r::hle::Fatal(c, "%s at %08X%s%s", what, va, detail ? ": " : "", detail ? detail : "");
}

extern "C" void t3r_trace(Ctx* c, uint32_t va) { T3R_LOG("trace %08X eax=%08X esp=%08X", va, c->eax, c->esp); }

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
  using namespace t3r;
  using namespace t3r::hle;
  const std::wstring home = ModuleDir(nullptr);
  Ini& ini = g_ini;
  ini.SetPath(home + L"t3r.ini");
  log::Open((home + L"t3r.log").c_str());
  T3R_LOG("ThiefReshadowed, 64-bit host");

  // Arguments: [--game-dir <path>] [game args...]
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring argDir, passthrough;
  for (int i = 1; i < argc; ++i) {
    const std::wstring a = argv[i];
    if (a == L"--game-dir" && i + 1 < argc) {
      argDir = argv[++i];
      continue;
    }
    passthrough += L" " + (a.find(L' ') != std::wstring::npos ? L"\"" + a + L"\"" : a);
  }
  LocalFree(argv);
  const std::wstring extra = ini.GetString(L"Game", L"ExtraArgs", L"");
  if (!extra.empty()) passthrough += L" " + extra;

  const std::wstring systemDir = FindSystemDir(ini, home, argDir);
  if (systemDir.empty()) Die("Could not find System\\T3Main.exe. Set [Game] GameDir in t3r.ini or pass --game-dir.");
  const std::wstring exe = systemDir + L"T3Main.exe";
  SetCurrentDirectoryW(systemDir.c_str());  // the game resolves ..\Content etc. from here
  g_exePath = Narrow(exe);
  g_gameRoot = Narrow(systemDir.substr(0, systemDir.find_last_of(L'\\', systemDir.size() - 2)));
  g_commandLine = "\"" + g_exePath + "\"" + Narrow(passthrough);
  T3R_LOG("game: %s", g_exePath.c_str());
  // Fallback the game checks when the registry has no ION_ROOT.
  if (!GetEnvironmentVariableA("ION_ROOT", nullptr, 0)) SetEnvironmentVariableA("ION_ROOT", g_gameRoot.c_str());

  LoadDisplaySettings();
  InstallMods(home);
  MakeDpiAware();
  // A level load (and a restart) runs on the window's thread for seconds
  // without reading its messages: Windows would take the window for hung
  // and show a frozen copy in its place.
  DisableProcessWindowsGhosting();
  SetUnhandledExceptionFilter(&Crashed);
  if (!rt::ReserveGuestSpace()) Die("Could not reserve the guest's 4 GB of address space.");
  std::string error;
  if (!LoadGuestImage(exe, &error)) Die(error);
  rt::InitDispatch();

  // Recompiled code recurses on the host stack as the guest does on its own.
  HANDLE thread = CreateThread(nullptr, 64u << 20, &GameThread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (!thread) Die("could not create the game thread");
  WaitForSingleObject(thread, INFINITE);
  return 0;
}
