#pragma once
// The 64-bit host ("hle"): T3Main.exe's imports implemented as host functions
// that read their arguments from the guest stack, over a guest address space
// at t3r_membase. See docs/HOST64.md.
//
// An import is a handler registered under its DLL and name (HLE_IMPORT). The
// loader fills the guest's import table with thunk addresses, guest
// addresses at the top of the space that hold no code: t3r_call does not
// find them among the recompiled functions and hands them to NativeCall,
// which runs the handler. Host COM objects use the same thunks for their
// methods.
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "core/guest.h"

struct _WIN32_FIND_DATAA;

namespace t3r::hle {

using rt::GuestImage;
using rt::Image;

// The arguments of a guest call: the dwords above the return address.
struct Args {
  uint32_t esp;
  uint32_t operator[](unsigned i) const { return R32(esp + 4 + 4 * i); }
  // A guest pointer argument as a host pointer (null stays null).
  template <typename T = void>
  T* ptr(unsigned i) const {
    const uint32_t a = (*this)[i];
    return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
  }
  const char* str(unsigned i) const { return ptr<const char>(i); }
};

// A handler returns eax (and may set c->edx). For stdcall, argBytes are popped
// with the return address; cdecl handlers register kCdecl.
using Handler = uint32_t (*)(Ctx* c, Args a);
constexpr int kCdecl = -1;

struct Registration {
  Registration(const char* dll, const char* name, int argBytes, Handler fn);
};

// Thunks: a guest address that runs fn when the guest calls it.
uint32_t NewThunk(const char* name, int argBytes, Handler fn);
// The thunk of a registered import (0 if none), for GetProcAddress.
uint32_t ImportThunk(const char* dll, const char* name);
bool IsThunk(uint32_t va);

// Maps T3Main.exe into guest space and binds its imports to thunks (an
// import without a handler gets one that stops with its name when called).
bool LoadGuestImage(const std::wstring& path, std::string* error);

// --- guest memory (memory.cpp) -------------------------------------------
// VirtualAlloc semantics over the guest space; 0 on failure.
constexpr uint32_t kMemCommit = 0x1000, kMemReserve = 0x2000, kMemDecommit = 0x4000, kMemRelease = 0x8000,
                   kMemTopDown = 0x100000;
uint32_t VirtualAlloc(uint32_t va, uint32_t size, uint32_t type);
bool VirtualFree(uint32_t va, uint32_t size, uint32_t type);
// MEMORY_BASIC_INFORMATION (32-bit layout) for va; false past the space.
struct MemInfo {
  uint32_t base, allocationBase, allocationProtect, regionSize, state, protect, type;
};
bool VirtualQuery(uint32_t va, MemInfo* out);
// True if every byte of [va, va + size) is committed.
bool Readable(uint32_t va, uint32_t size);
// Reserves [va, va + size) for the image (fixed address) and commits it.
bool MapFixed(uint32_t va, uint32_t size);

// Heaps (HeapCreate etc.); a heap handle is a guest address.
uint32_t HeapCreate(uint32_t initial);
bool HeapDestroy(uint32_t heap);
uint32_t ProcessHeap();
constexpr uint32_t kHeapZeroMemory = 0x08, kHeapReallocInPlaceOnly = 0x10;
uint32_t HeapAlloc(uint32_t heap, uint32_t flags, uint32_t size);
bool HeapFree(uint32_t heap, uint32_t p);
uint32_t HeapReAlloc(uint32_t heap, uint32_t flags, uint32_t p, uint32_t size);
uint32_t HeapSize(uint32_t heap, uint32_t p);  // UINT32_MAX if p is not a block
// Host-side allocations in guest memory (process heap).
inline uint32_t GuestAlloc(uint32_t size) { return HeapAlloc(ProcessHeap(), kHeapZeroMemory, size); }
inline void GuestFree(uint32_t p) { HeapFree(ProcessHeap(), p); }
// A copy of s in guest memory (NUL-terminated).
uint32_t GuestString(const std::string& s);

// --- threads (thread.cpp) -------------------------------------------------
// Each host thread that runs guest code has a context and a guest TEB.
Ctx* Current();
uint32_t CurrentTeb();
// Runs the guest function fn with stdcall/cdecl arguments on the current
// thread's guest stack; returns eax. esp is restored either way.
uint32_t CallGuest(uint32_t fn, std::initializer_list<uint32_t> args);
// Starts a guest thread at fn(arg); returns its host handle and id.
uintptr_t StartGuestThread(uint32_t fn, uint32_t arg, uint32_t stackBytes, bool suspended, uint32_t* id);
// Guest waits: on a thread made by StartGuestThread they end it once a
// restart stops the run's threads.
uint32_t GuestWait(uintptr_t handle, uint32_t ms);
void GuestSleep(uint32_t ms);
// Runs the image's entry point on the calling thread (does not return unless
// the guest's entry does).
void RunGuestEntry(uint32_t guestStackBytes);
// The guest's TLS slots (TlsAlloc etc.), in the TEB.
constexpr uint32_t kTebTlsSlots = 0xE10, kTlsSlots = 64;

// Paths, settings and the command line (main.cpp).
const std::string& GameExePath();  // ...\System\T3Main.exe
const std::string& GameRoot();     // the install folder, no trailing separator
const std::string& GuestCommandLine();
void SetGuestCommandLine(const std::string& commandLine);  // for the next run

// --- restarts (level travel) ----------------------------------------------
// After the guest entry returns, run it again as a new process would
// (thread.cpp): the image's data as loaded, a fresh TLS block and stack. In
// between, what the old run left is released, in this order:
void RequestRestart();
// Ends the game's main loop after the current frame (hooks.cpp).
void RequestExit();
void KeepGameWindow();         // user32.cpp: the game window kept, its other windows and timers gone
void StopBink();               // bink.cpp: open movies and their sound
void ReleaseSoundLeftovers();  // dsound.cpp: buffers, then the device
void ReleaseInputLeftovers();  // dinput.cpp: devices, then DirectInput
void ReleaseGfxLeftovers();    // d3d8.cpp: device surfaces, resources, the device, Direct3D
void ResetKernel32();          // kernel32.cpp: open files and other handles, TLS slots, cached strings
// memory.cpp: the regions and heaps there are at the first entry (the image,
// the host's process heap, the game thread's stack) outlive runs; the rest is
// the run's, freed between runs.
void MarkRunMemory();
void ReleaseRunMemory();
// A t3r.ini value; false if absent.
bool IniString(const char* section, const char* key, std::string* out);
int IniInt(const char* section, const char* key, int def);

// [Graphics] and [Input] of t3r.ini (main.cpp).
struct DisplaySettings {
  int vsync = 1;          // 0 = off, 1 = on (the options screen's VSync)
  int maxFps = 0;         // frame cap; 0 = none
  bool borderless = false;
  bool windowed = false;  // a framed window around the back buffer (Borderless wins)
  int customWidth = 0, customHeight = 0;
  bool captureMouse = true;
  bool dpiAware = true;
  // HDR output (the native Vulkan backend, an HDR10 display): on or off,
  // full white in nits, black level in steps of 1/255 (+ lifts).
  bool hdr = false;
  int hdrWhite = 200;
  int hdrBlack = 0;
  // Horizontal field of view in degrees (camera.cpp); 0 = the game's.
  static constexpr int kFovMin = 60, kFovMax = 130;
  int firstPersonFov = 0, thirdPersonFov = 0;
};
const DisplaySettings& Display();
// The game's own field of view, as last seen (camera.cpp).
int GameFov();
// The options screen's changes: applied from now on and written to t3r.ini
// (only the keys that changed).
void SetDisplay(const DisplaySettings& d);
// The monitor the game window is on (user32.cpp).
void* GameMonitor();  // an HMONITOR
// Borderless or windowed: the host places the game window, not the game.
inline bool OwnWindow() { return Display().borderless || Display().windowed; }
// After a device is made or reset (user32.cpp): the window restyled and
// placed for borderless or windowed, on the device's monitor, and the mouse
// clipped to it.
void PlaceGameWindow(void* monitor);  // an HMONITOR
// The frame cap ([Graphics] MaxFPS), before each Present (d3d8.cpp).
void LimitFrame();
// A display mode changed: the cap asks for the refresh rate again.
void DisplayChanged();
// HDR output through the Vulkan backend (d3d8.cpp): whether the display
// takes HDR10 (1), not (0), or not known yet (-1, also without the
// backend); and the settings to use (applied at once, also before a
// device).
int HdrSupported();
void ApplyHdr(bool on, int whiteNits, int blackLevel);
// The game's MultiSampling option (options.ini), which switches temporal
// anti-aliasing: on when not 0.
constexpr uint32_t kAntiAliasingOption = 0x10F31B28 + 4 + 15 * 4;
// The options screen's HDR rows go to the brightness popup, which shows the
// game behind it, where HDR can be on (options.cpp; menus.cpp places them).
// Appends their records to a popup's record array: whether it did.
bool AppendHdrRecords(uint32_t array);
// An HDR row's label into the FString `text` (only for the HDR options).
void HdrLabel(uint32_t option, uint32_t text);

// Game controllers (gamepad.cpp, SDL3): polled after each Present; keys and
// buttons go in as input, look motion through the game's DirectInput mouse.
void PadTick();
void PadShutdown();  // all synthetic keys released
// The next piece of look motion for the mouse's GetDeviceData (dinput.cpp).
bool TakePadMotion(uint32_t* ofs, uint32_t* data, uint32_t* time, uint32_t* sequence);
// The game window (or its top-level parent) has the focus (user32.cpp).
bool GameWindowActive();
// Moves the menu pointer by an offset in back-buffer heights (fractions
// add up), the game's own cursor position with it (user32.cpp).
void MoveMenuPointer(float dx, float dy);
void SetMenuPointer(int32_t x, int32_t y);  // to a back-buffer pixel
// Puts it on the next thing to choose that way, or moves the slider it is on
// (`held`: a repeated step; menus.cpp). False: nothing is,
// or the list is to scroll first.
bool StepMenuPointer(int dx, int dy, bool held);

// Mods (mods.cpp): the mod folders found under <home>\mods (those with
// Content or System inside), in path order (the last wins), overlaid on the
// game folder, read-only.
void InstallMods(const std::wstring& home);
void AddModRoot(const char* root);  // another folder the game takes for its own (ION_ROOT)
bool ModPath(const char* path, std::string* out);  // the top mod's copy of a file
// The listing for a FindFirstFileA pattern merged with the mods' copies of
// its folder; false when no mod has that folder.
bool ModListing(const char* pattern, std::vector<_WIN32_FIND_DATAA>* items);

// The front end's mouse pointer (user32.cpp). The menus hit-test against the
// game's own cursor position, built from DirectInput deltas, while the
// pointer on screen is the Windows cursor; the two are kept in sync (hooks.cpp
// t3r_menu_cursor_axis, d3d8.cpp SetCursorPosition / ShowCursor).
void SetBackBufferSize(uint32_t width, uint32_t height);
void SetMenuCursorVisible(bool visible);
bool MenuCursorVisible();
// Whether the frame being presented is play (menus.cpp): no menu, book, map,
// shop or video window is up (some show no pointer), and it is neither a
// loading screen nor a movie. For the game's thread, as it presents.
bool GameplayOnScreen();

// Opens the host's cloud saves, where it has them (the Android app; set before
// the game starts): the save screen then has a button for it (menus.cpp).
// Called on the game's thread; must not wait.
extern void (*g_cloudSaves)();
// The frame being presented is the loading screen's (d3d8.cpp).
bool LoadingScreenFrame();
// A movie (not a level's video texture) drew within the last half second (bink.cpp).
bool MoviePlaying();
// The Windows cursor in back-buffer pixels, if the game window is active.
bool PointerInBackBuffer(int32_t* x, int32_t* y);
// Back-buffer pixels to screen coordinates.
bool BackBufferToScreen(int32_t x, int32_t y, int32_t* sx, int32_t* sy);
// Sets the game's front-end cursor position (in its input state) to the
// Windows cursor; false if there is none to use.
bool KeepPointerOnRecentre();
void NoteCursorState(uint32_t state);  // the input state the axis updates use

// Stops with a message (an import the host does not implement, and the like).
[[noreturn]] void Fatal(Ctx* c, const char* fmt, ...);

}  // namespace t3r::hle

// Registers a handler: HLE_IMPORT(KERNEL32, GetTickCount, 0) { return ...; }
// with `c` and `a` (Args) in scope. Argument count in dwords; HLE_CDECL for
// cdecl functions.
#define HLE_IMPORT(dll, name, nargs)                                                                          \
  static uint32_t hle_##dll##_##name(Ctx* c, ::t3r::hle::Args a);                                              \
  static const ::t3r::hle::Registration hle_reg_##dll##_##name(#dll ".dll", #name, (nargs) * 4,              \
                                                               &hle_##dll##_##name);                           \
  static uint32_t hle_##dll##_##name([[maybe_unused]] Ctx* c, [[maybe_unused]] ::t3r::hle::Args a)
#define HLE_CDECL(dll, name)                                                                                   \
  static uint32_t hle_##dll##_##name(Ctx* c, ::t3r::hle::Args a);                                              \
  static const ::t3r::hle::Registration hle_reg_##dll##_##name(#dll ".dll", #name, ::t3r::hle::kCdecl,       \
                                                               &hle_##dll##_##name);                           \
  static uint32_t hle_##dll##_##name([[maybe_unused]] Ctx* c, [[maybe_unused]] ::t3r::hle::Args a)
// An import by ordinal: HLE_ORDINAL(COMCTL32, 17, 0) { ... }
#define HLE_ORDINAL(dll, ord, nargs)                                                                          \
  static uint32_t hle_##dll##_ord##ord(Ctx* c, ::t3r::hle::Args a);                                            \
  static const ::t3r::hle::Registration hle_reg_##dll##_ord##ord(#dll ".dll", "#" #ord, (nargs) * 4,           \
                                                                 &hle_##dll##_ord##ord);                       \
  static uint32_t hle_##dll##_ord##ord([[maybe_unused]] Ctx* c, [[maybe_unused]] ::t3r::hle::Args a)
