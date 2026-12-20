// KERNEL32 for the 64-bit host, over the 64-bit Windows API. Guest pointers
// are converted with T3R_PTR; kernel handles fit in 32 bits (Windows keeps
// them small for 32-bit interop), pseudo handles (-1, -2) are sign-extended.
// Memory, heaps, TLS and threads are the guest's own (memory.cpp, thread.cpp).
#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "hle/hle.h"

#undef GetEnvironmentStrings  // the ANSI one, not the UNICODE macro

// The guest's wide characters: UTF-16 (wchar_t is 32 bits off Windows).
#ifdef T3R_WIN32_COMPAT
using GWCHAR = WCHAR16;
#else
using GWCHAR = wchar_t;
#endif

namespace t3r::hle {
namespace {

HANDLE H(uint32_t h) { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(static_cast<int32_t>(h))); }
uint32_t G(HANDLE h) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h)); }
template <typename T>
T* P(uint32_t a) {
  return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
}
// A guest pointer to a 32-bit value: writes v if non-null.
void Out(uint32_t a, uint32_t v) {
  if (a) W32(a, v);
}

// Module handles for the DLLs the game imports or loads: fake guest addresses
// below the thunks. GetProcAddress gives their functions' thunks.
constexpr uint32_t kModuleBase = 0xFFE10000;
const char* const kModules[] = {"kernel32.dll", "user32.dll",  "gdi32.dll",    "advapi32.dll", "shell32.dll",
                                "version.dll",  "winmm.dll",   "d3d8.dll",     "dinput8.dll",  "dsound.dll",
                                "comctl32.dll", "imm32.dll",   "comdlg32.dll", "eax.dll",      "binkw32.dll",
                                "ntdll.dll",    "ole32.dll"};
std::string LowerName(const char* s) {
  std::string r(s ? s : "");
  for (char& ch : r) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
  const size_t slash = r.find_last_of("\\/");
  if (slash != std::string::npos) r = r.substr(slash + 1);
  if (r.find('.') == std::string::npos) r += ".dll";
  return r;
}
uint32_t ModuleHandle(const char* name) {
  const std::string n = LowerName(name);
  for (size_t i = 0; i < std::size(kModules); ++i)
    if (n == kModules[i]) return kModuleBase + static_cast<uint32_t>(i) * 0x1000;
  return 0;
}
const char* ModuleName(uint32_t h) {
  const uint32_t i = (h - kModuleBase) / 0x1000;
  return h >= kModuleBase && i < std::size(kModules) && !(h & 0xFFF) ? kModules[i] : nullptr;
}

// --- critical sections ---------------------------------------------------
// The guest's CRITICAL_SECTION (24 bytes) holds a host one's address in its
// last 8 bytes (LockSemaphore, SpinCount), made on first use. Those are only
// 4-byte aligned, which an 8-byte atomic on ARM64 refuses: the address is
// published as two halves, the high one first and the low one (never 0) last.
std::mutex g_csInit;
std::unordered_set<CRITICAL_SECTION*> g_sections;  // under g_csInit
CRITICAL_SECTION* Cs(uint32_t a) {
  auto* half = reinterpret_cast<uint32_t*>(T3R_PTR(a + 16));
  uint32_t lo = std::atomic_ref<uint32_t>(half[0]).load(std::memory_order_acquire);
  if (!lo) {
    std::lock_guard<std::mutex> lock(g_csInit);
    lo = std::atomic_ref<uint32_t>(half[0]).load(std::memory_order_acquire);
    if (!lo) {
      auto* cs = new CRITICAL_SECTION;
      while (!static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cs))) cs = new CRITICAL_SECTION;  // (leaks one)
      InitializeCriticalSection(cs);
      g_sections.insert(cs);
      const uint64_t v = reinterpret_cast<uint64_t>(cs);
      std::atomic_ref<uint32_t>(half[1]).store(static_cast<uint32_t>(v >> 32), std::memory_order_relaxed);
      std::atomic_ref<uint32_t>(half[0]).store(static_cast<uint32_t>(v), std::memory_order_release);
      return cs;
    }
  }
  const uint64_t hi = std::atomic_ref<uint32_t>(half[1]).load(std::memory_order_relaxed);
  return reinterpret_cast<CRITICAL_SECTION*>(hi << 32 | lo);
}

// --- TLS slots -------------------------------------------------------------
std::mutex g_tlsLock;
uint64_t g_tlsUsed = 0;

// --- memory-mapped files: copies in guest memory ------------------------
struct Mapping {
  HANDLE file;
  uint32_t size;
};
std::mutex g_mapLock;
std::unordered_map<uint32_t, Mapping> g_mappings;  // by fake handle
uint32_t g_nextMapping = 0x7E000000;
std::unordered_map<uint32_t, uint32_t> g_views;  // view -> size

// Find handles are pointers, not kernel handles: they get small numbers.
std::mutex g_findLock;
std::unordered_map<uint32_t, HANDLE> g_finds;
struct Listing {  // a merged mod listing (mods.cpp)
  std::vector<WIN32_FIND_DATAA> items;
  size_t next = 0;
};
std::unordered_map<uint32_t, Listing> g_listings;
uint32_t g_nextFind = 0x7F000000;

// The kernel handles the game has open, closed between runs: a restart does
// not shut the engine down, so it leaves its files open.
std::mutex g_openLock;
std::unordered_set<uint32_t> g_open;
uint32_t Opened(HANDLE h) {
  if (h && h != INVALID_HANDLE_VALUE) {
    std::lock_guard<std::mutex> lock(g_openLock);
    g_open.insert(G(h));
  }
  return G(h);
}

uint32_t g_unhandledFilter = 0;
uint32_t g_envA = 0, g_envW = 0, g_cmdLine = 0;

}  // namespace

// Between runs: the handles the game left open closed, its critical sections
// deleted, no TLS slots in use (the old run's values cleared), and the
// command line read again (a travel changes it).
void ResetKernel32() {
  {
    std::lock_guard<std::mutex> lock(g_mapLock);
    g_mappings.clear();
    g_views.clear();
  }
  std::unordered_map<uint32_t, HANDLE> finds;
  {
    std::lock_guard<std::mutex> lock(g_findLock);
    finds.swap(g_finds);
    g_listings.clear();
  }
  for (const auto& [id, h] : finds) FindClose(h);
  std::unordered_set<uint32_t> open;
  {
    std::lock_guard<std::mutex> lock(g_openLock);
    open.swap(g_open);
  }
  for (uint32_t h : open) CloseHandle(H(h));
  std::unordered_set<CRITICAL_SECTION*> sections;
  {
    std::lock_guard<std::mutex> lock(g_csInit);
    sections.swap(g_sections);
  }
  for (CRITICAL_SECTION* cs : sections) {
    DeleteCriticalSection(cs);
    delete cs;
  }
  T3R_LOG("restart: closed %zu handle(s) and %zu search(es), %zu critical section(s)", open.size(), finds.size(),
          sections.size());
  {
    std::lock_guard<std::mutex> lock(g_tlsLock);
    g_tlsUsed = 0;
  }
  std::memset(T3R_PTR(CurrentTeb() + kTebTlsSlots), 0, 4 * kTlsSlots);
  g_cmdLine = 0;
  g_unhandledFilter = 0;
}

// --- memory ----------------------------------------------------------------
HLE_IMPORT(KERNEL32, GlobalMemoryStatus, 1) {
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof ms;
  GlobalMemoryStatusEx(&ms);
  const uint32_t p = a[0];
  auto cap = [](DWORDLONG v) { return static_cast<uint32_t>(std::min<DWORDLONG>(v, 0x7FFFFFFF)); };
  W32(p + 0, 32);
  W32(p + 4, ms.dwMemoryLoad);
  W32(p + 8, cap(ms.ullTotalPhys));
  W32(p + 12, cap(ms.ullAvailPhys));
  W32(p + 16, cap(ms.ullTotalPageFile));
  W32(p + 20, cap(ms.ullAvailPageFile));
  W32(p + 24, 0x7FFE0000);
  W32(p + 28, 0x7F000000);
  return 0;
}
HLE_IMPORT(KERNEL32, GetSystemInfo, 1) {
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  const uint32_t p = a[0], n = std::min<uint32_t>(si.dwNumberOfProcessors, 32);
  std::memset(T3R_PTR(p), 0, 36);
  W32(p + 4, 0x1000);
  W32(p + 8, 0x10000);
  W32(p + 12, 0x7FFEFFFF);
  W32(p + 16, n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1);
  W32(p + 20, n);
  W32(p + 24, 586);  // PROCESSOR_INTEL_PENTIUM
  W32(p + 28, 0x10000);
  W16(p + 32, 6);
  return 0;
}
HLE_IMPORT(KERNEL32, GetProcessHeap, 0) { return ProcessHeap(); }
HLE_IMPORT(KERNEL32, HeapCreate, 3) { return HeapCreate(a[1]); }
HLE_IMPORT(KERNEL32, HeapDestroy, 1) { return HeapDestroy(a[0]); }
HLE_IMPORT(KERNEL32, HeapAlloc, 3) { return HeapAlloc(a[0], a[1], a[2]); }
HLE_IMPORT(KERNEL32, HeapFree, 3) { return HeapFree(a[0], a[2]); }
HLE_IMPORT(KERNEL32, HeapReAlloc, 4) { return HeapReAlloc(a[0], a[1], a[2], a[3]); }
HLE_IMPORT(KERNEL32, HeapSize, 3) { return HeapSize(a[0], a[2]); }
HLE_IMPORT(KERNEL32, HeapWalk, 2) {
  SetLastError(ERROR_NO_MORE_ITEMS);
  return 0;
}
HLE_IMPORT(KERNEL32, VirtualAlloc, 4) { return VirtualAlloc(a[0], a[1], a[2]); }
HLE_IMPORT(KERNEL32, VirtualFree, 3) { return VirtualFree(a[0], a[1], a[2]); }
HLE_IMPORT(KERNEL32, VirtualProtect, 4) {
  Out(a[3], PAGE_READWRITE);
  return 1;
}
HLE_IMPORT(KERNEL32, VirtualQuery, 3) {
  MemInfo mi;
  if (a[2] < sizeof mi || !VirtualQuery(a[0], &mi)) return 0;
  std::memcpy(T3R_PTR(a[1]), &mi, sizeof mi);
  return sizeof mi;
}
HLE_IMPORT(KERNEL32, IsBadReadPtr, 2) { return !Readable(a[0], a[1]); }
HLE_IMPORT(KERNEL32, IsBadWritePtr, 2) { return !Readable(a[0], a[1]); }
HLE_IMPORT(KERNEL32, IsBadCodePtr, 1) { return !(rt::Lookup(a[0]) || IsThunk(a[0])); }
HLE_IMPORT(KERNEL32, GlobalAlloc, 2) { return HeapAlloc(ProcessHeap(), (a[0] & GMEM_ZEROINIT) ? kHeapZeroMemory : 0, a[1]); }
HLE_IMPORT(KERNEL32, GlobalLock, 1) { return a[0]; }
HLE_IMPORT(KERNEL32, GlobalUnlock, 1) { return 1; }
HLE_IMPORT(KERNEL32, LocalAlloc, 2) { return HeapAlloc(ProcessHeap(), (a[0] & LMEM_ZEROINIT) ? kHeapZeroMemory : 0, a[1]); }
HLE_IMPORT(KERNEL32, LocalFree, 1) {
  HeapFree(ProcessHeap(), a[0]);
  return 0;
}
HLE_IMPORT(KERNEL32, LocalHandle, 1) { return a[0]; }

// --- synchronisation --------------------------------------------------------
HLE_IMPORT(KERNEL32, InitializeCriticalSection, 1) {
  std::memset(T3R_PTR(a[0]), 0, 24);
  Cs(a[0]);
  return 0;
}
HLE_IMPORT(KERNEL32, DeleteCriticalSection, 1) {
  uint64_t v;
  std::memcpy(&v, T3R_PTR(a[0] + 16), 8);
  if (v) {
    {
      std::lock_guard<std::mutex> lock(g_csInit);
      g_sections.erase(reinterpret_cast<CRITICAL_SECTION*>(v));
    }
    DeleteCriticalSection(reinterpret_cast<CRITICAL_SECTION*>(v));
    delete reinterpret_cast<CRITICAL_SECTION*>(v);
  }
  std::memset(T3R_PTR(a[0]), 0, 24);
  return 0;
}
HLE_IMPORT(KERNEL32, EnterCriticalSection, 1) {
  EnterCriticalSection(Cs(a[0]));
  return 0;
}
HLE_IMPORT(KERNEL32, LeaveCriticalSection, 1) {
  LeaveCriticalSection(Cs(a[0]));
  return 0;
}
HLE_IMPORT(KERNEL32, InterlockedIncrement, 1) {
  return static_cast<uint32_t>(++std::atomic_ref<int32_t>(*P<int32_t>(a[0])));
}
HLE_IMPORT(KERNEL32, InterlockedDecrement, 1) {
  return static_cast<uint32_t>(--std::atomic_ref<int32_t>(*P<int32_t>(a[0])));
}
HLE_IMPORT(KERNEL32, InterlockedExchange, 2) {
  return static_cast<uint32_t>(std::atomic_ref<int32_t>(*P<int32_t>(a[0])).exchange(static_cast<int32_t>(a[1])));
}
HLE_IMPORT(KERNEL32, CreateEventA, 4) { return Opened(CreateEventA(nullptr, a[1], a[2], a.str(3))); }
HLE_IMPORT(KERNEL32, CreateMutexA, 3) { return Opened(CreateMutexA(nullptr, a[1], a.str(2))); }
HLE_IMPORT(KERNEL32, CreateSemaphoreA, 4) { return Opened(CreateSemaphoreA(nullptr, a[1], a[2], a.str(3))); }
HLE_IMPORT(KERNEL32, SetEvent, 1) { return SetEvent(H(a[0])); }
HLE_IMPORT(KERNEL32, ResetEvent, 1) { return ResetEvent(H(a[0])); }
HLE_IMPORT(KERNEL32, WaitForSingleObject, 2) { return GuestWait(reinterpret_cast<uintptr_t>(H(a[0])), a[1]); }
HLE_IMPORT(KERNEL32, CloseHandle, 1) {
  {
    std::lock_guard<std::mutex> lock(g_mapLock);
    auto it = g_mappings.find(a[0]);
    if (it != g_mappings.end()) {
      g_mappings.erase(it);
      return 1;
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_openLock);
    g_open.erase(a[0]);
  }
  return CloseHandle(H(a[0]));
}
HLE_IMPORT(KERNEL32, DuplicateHandle, 7) {
  HANDLE out = nullptr;
  const BOOL ok = DuplicateHandle(H(a[0]), H(a[1]), H(a[2]), &out, a[4], a[5], a[6]);
  Out(a[3], ok ? Opened(out) : 0u);
  return ok;
}

// --- threads and the process ------------------------------------------------
HLE_IMPORT(KERNEL32, GetCurrentThreadId, 0) { return GetCurrentThreadId(); }
HLE_IMPORT(KERNEL32, GetCurrentProcessId, 0) { return GetCurrentProcessId(); }
HLE_IMPORT(KERNEL32, GetCurrentThread, 0) { return 0xFFFFFFFEu; }
HLE_IMPORT(KERNEL32, GetCurrentProcess, 0) { return 0xFFFFFFFFu; }
HLE_IMPORT(KERNEL32, CreateThread, 6) {
  uint32_t id = 0;
  const uintptr_t h = StartGuestThread(a[2], a[3], a[1] ? a[1] : 0x100000, a[4] & CREATE_SUSPENDED, &id);
  Out(a[5], id);
  return Opened(reinterpret_cast<HANDLE>(h));
}
HLE_IMPORT(KERNEL32, ExitThread, 1) {
  T3R_LOG("guest thread %lu exits (%u)", GetCurrentThreadId(), a[0]);
  ExitThread(a[0]);
}
HLE_IMPORT(KERNEL32, SetThreadPriority, 2) { return SetThreadPriority(H(a[0]), static_cast<int>(a[1])); }
HLE_IMPORT(KERNEL32, SetPriorityClass, 2) { return SetPriorityClass(H(a[0]), a[1]); }
HLE_IMPORT(KERNEL32, Sleep, 1) {
  GuestSleep(a[0]);
  return 0;
}
HLE_IMPORT(KERNEL32, ExitProcess, 1) {
  T3R_LOG("guest ExitProcess(%u)", a[0]);
  log::Close();
  ExitProcess(a[0]);
}
HLE_IMPORT(KERNEL32, TerminateProcess, 2) {
  if (a[0] != 0xFFFFFFFFu && H(a[0]) != GetCurrentProcess()) return TerminateProcess(H(a[0]), a[1]);
  T3R_LOG("guest TerminateProcess(%u)", a[1]);
  log::Close();
  ExitProcess(a[1]);
}
HLE_IMPORT(KERNEL32, CreateProcessA, 10) {
  // The game never starts other programs here (RELAUNCH would run the original).
  T3R_LOG("refused CreateProcessA(%s, %s)", a.str(0) ? a.str(0) : "", a.str(1) ? a.str(1) : "");
  SetLastError(ERROR_ACCESS_DENIED);
  return 0;
}
HLE_IMPORT(KERNEL32, GetProcessWorkingSetSize, 3) {
  Out(a[1], 0x00400000);
  Out(a[2], 0x10000000);
  return 1;
}
HLE_IMPORT(KERNEL32, SetConsoleCtrlHandler, 2) { return 1; }
HLE_IMPORT(KERNEL32, TlsAlloc, 0) {
  std::lock_guard<std::mutex> lock(g_tlsLock);
  for (uint32_t i = 0; i < kTlsSlots; ++i)
    if (!(g_tlsUsed >> i & 1)) {
      g_tlsUsed |= uint64_t{1} << i;
      return i;
    }
  return TLS_OUT_OF_INDEXES;
}
HLE_IMPORT(KERNEL32, TlsFree, 1) {
  std::lock_guard<std::mutex> lock(g_tlsLock);
  if (a[0] >= kTlsSlots) return 0;
  g_tlsUsed &= ~(uint64_t{1} << a[0]);
  return 1;
}
HLE_IMPORT(KERNEL32, TlsSetValue, 2) {
  if (a[0] >= kTlsSlots) return 0;
  W32(CurrentTeb() + kTebTlsSlots + 4 * a[0], a[1]);
  return 1;
}
HLE_IMPORT(KERNEL32, TlsGetValue, 1) {
  if (a[0] >= kTlsSlots) return 0;
  SetLastError(0);
  return R32(CurrentTeb() + kTebTlsSlots + 4 * a[0]);
}
HLE_IMPORT(KERNEL32, GetLastError, 0) { return GetLastError(); }
HLE_IMPORT(KERNEL32, SetLastError, 1) {
  SetLastError(a[0]);
  return 0;
}

// --- errors and debugging --------------------------------------------------
HLE_IMPORT(KERNEL32, OutputDebugStringA, 1) {
  if (a.str(0)) T3R_LOG("guest: %s", a.str(0));
  return 0;
}
HLE_IMPORT(KERNEL32, DebugBreak, 0) { Fatal(c, "the game called DebugBreak"); }
HLE_IMPORT(KERNEL32, RaiseException, 4) { Fatal(c, "the game raised exception %08X", a[0]); }
HLE_IMPORT(KERNEL32, RtlUnwind, 4) { Fatal(c, "the game unwound an exception (RtlUnwind)"); }
HLE_IMPORT(KERNEL32, UnhandledExceptionFilter, 1) { Fatal(c, "unhandled guest exception"); }
HLE_IMPORT(KERNEL32, SetUnhandledExceptionFilter, 1) {
  const uint32_t old = g_unhandledFilter;
  g_unhandledFilter = a[0];
  return old;
}
HLE_IMPORT(KERNEL32, IsDebuggerPresent, 0) { return 0; }
HLE_IMPORT(KERNEL32, IsProcessorFeaturePresent, 1) {
  // The guest sees the CPU the runtime's CPUID describes: x87 only.
  return 0;
}
HLE_IMPORT(KERNEL32, FormatMessageA, 7) {
  char buf[512] = "";
  const DWORD n = FormatMessageA((a[0] & ~FORMAT_MESSAGE_ALLOCATE_BUFFER) | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                 a[2], a[3], buf, sizeof buf, nullptr);
  if (!n) return 0;
  if (a[0] & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
    W32(a[4], GuestString(buf));
  } else {
    if (!a[5]) return 0;
    const uint32_t len = std::min<uint32_t>(n, a[5] - 1);
    std::memcpy(T3R_PTR(a[4]), buf, len);
    W8(a[4] + len, 0);
  }
  return n;
}

// --- modules ---------------------------------------------------------------
HLE_IMPORT(KERNEL32, GetModuleHandleA, 1) {
  if (!a[0]) return Image().base;
  const uint32_t h = ModuleHandle(a.str(0));
  if (!h) SetLastError(ERROR_MOD_NOT_FOUND);
  return h;
}
HLE_IMPORT(KERNEL32, LoadLibraryA, 1) {
  const uint32_t h = ModuleHandle(a.str(0));
  T3R_LOG("LoadLibraryA(%s) -> %08X", a.str(0) ? a.str(0) : "", h);
  if (!h) SetLastError(ERROR_MOD_NOT_FOUND);
  return h;
}
HLE_IMPORT(KERNEL32, FreeLibrary, 1) { return 1; }
HLE_IMPORT(KERNEL32, GetProcAddress, 2) {
  const char* dll = ModuleName(a[0]);
  char ordinal[16];
  const char* name = a[1] < 0x10000 ? (std::snprintf(ordinal, sizeof ordinal, "#%u", a[1]), ordinal) : a.str(1);
  const uint32_t thunk = dll ? ImportThunk(dll, name) : 0;
  if (!thunk) {
    T3R_LOG("GetProcAddress(%s, %s): not implemented", dll ? dll : "?", name);
    SetLastError(ERROR_PROC_NOT_FOUND);
  }
  return thunk;
}
HLE_IMPORT(KERNEL32, GetModuleFileNameA, 3) {
  const std::string path = !a[0] || a[0] == Image().base ? GameExePath() : std::string("C:\\Windows\\System32\\") +
                                                                               (ModuleName(a[0]) ? ModuleName(a[0]) : "");
  if (!a[2]) return 0;
  const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(path.size()), a[2] - 1);
  std::memcpy(T3R_PTR(a[1]), path.data(), n);
  W8(a[1] + n, 0);
  return n;
}

// --- start-up: command line, environment, standard handles ------------------
HLE_IMPORT(KERNEL32, GetCommandLineA, 0) {
  if (!g_cmdLine) g_cmdLine = GuestString(GuestCommandLine());
  return g_cmdLine;
}
HLE_IMPORT(KERNEL32, GetStartupInfoA, 1) {
  std::memset(T3R_PTR(a[0]), 0, 68);
  W32(a[0], 68);
  return 0;
}
HLE_IMPORT(KERNEL32, GetVersionExA, 1) {
  // Windows XP SP2, as the game was made for.
  const uint32_t p = a[0];
  W32(p + 4, 5);
  W32(p + 8, 1);
  W32(p + 12, 2600);
  W32(p + 16, VER_PLATFORM_WIN32_NT);
  std::strcpy(P<char>(p + 20), "Service Pack 2");
  if (R32(p) >= 156) {
    W16(p + 148, 2);
    W16(p + 150, 0);
    W16(p + 152, VER_SUITE_SINGLEUSERTS);
    W8(p + 154, VER_NT_WORKSTATION);
  }
  return 1;
}
HLE_IMPORT(KERNEL32, GetEnvironmentStrings, 0) {
  if (!g_envA) {
    LPCH env = ::GetEnvironmentStrings();
    size_t n = 0;
    while (env[n] || env[n + 1]) ++n;
    g_envA = GuestAlloc(static_cast<uint32_t>(n + 2));
    std::memcpy(T3R_PTR(g_envA), env, n + 2);
    FreeEnvironmentStringsA(env);
  }
  return g_envA;
}
HLE_IMPORT(KERNEL32, GetEnvironmentStringsW, 0) {
  if (!g_envW) {
    auto* env = GetEnvironmentStringsW();
    size_t n = 0;
    while (env[n] || env[n + 1]) ++n;
    g_envW = GuestAlloc(static_cast<uint32_t>((n + 2) * 2));
    std::memcpy(T3R_PTR(g_envW), env, (n + 2) * 2);
    FreeEnvironmentStringsW(env);
  }
  return g_envW;
}
HLE_IMPORT(KERNEL32, FreeEnvironmentStringsA, 1) { return 1; }
HLE_IMPORT(KERNEL32, FreeEnvironmentStringsW, 1) { return 1; }
HLE_IMPORT(KERNEL32, GetEnvironmentVariableA, 3) { return GetEnvironmentVariableA(a.str(0), P<char>(a[1]), a[2]); }
HLE_IMPORT(KERNEL32, SetEnvironmentVariableA, 2) { return SetEnvironmentVariableA(a.str(0), a.str(1)); }
HLE_IMPORT(KERNEL32, GetStdHandle, 1) { return G(GetStdHandle(a[0])); }
HLE_IMPORT(KERNEL32, SetStdHandle, 2) { return SetStdHandle(a[0], H(a[1])); }
HLE_IMPORT(KERNEL32, SetHandleCount, 1) { return a[0]; }
HLE_IMPORT(KERNEL32, GetFileType, 1) { return GetFileType(H(a[0])); }

// --- time ----------------------------------------------------------------------
HLE_IMPORT(KERNEL32, GetTickCount, 0) { return GetTickCount(); }
HLE_IMPORT(KERNEL32, QueryPerformanceCounter, 1) { return QueryPerformanceCounter(P<LARGE_INTEGER>(a[0])); }
HLE_IMPORT(KERNEL32, QueryPerformanceFrequency, 1) { return QueryPerformanceFrequency(P<LARGE_INTEGER>(a[0])); }
HLE_IMPORT(KERNEL32, GetLocalTime, 1) {
  GetLocalTime(P<SYSTEMTIME>(a[0]));
  return 0;
}
HLE_IMPORT(KERNEL32, GetSystemTimeAsFileTime, 1) {
  GetSystemTimeAsFileTime(P<FILETIME>(a[0]));
  return 0;
}
HLE_IMPORT(KERNEL32, FileTimeToSystemTime, 2) { return FileTimeToSystemTime(P<FILETIME>(a[0]), P<SYSTEMTIME>(a[1])); }
HLE_IMPORT(KERNEL32, FileTimeToLocalFileTime, 2) {
  return FileTimeToLocalFileTime(P<FILETIME>(a[0]), P<FILETIME>(a[1]));
}
HLE_IMPORT(KERNEL32, CompareFileTime, 2) {
  return static_cast<uint32_t>(CompareFileTime(P<FILETIME>(a[0]), P<FILETIME>(a[1])));
}
HLE_IMPORT(KERNEL32, GetTimeZoneInformation, 1) { return GetTimeZoneInformation(P<TIME_ZONE_INFORMATION>(a[0])); }
HLE_IMPORT(KERNEL32, GetTimeFormatA, 6) {
  return static_cast<uint32_t>(
      GetTimeFormatA(a[0], a[1], P<SYSTEMTIME>(a[2]), a.str(3), P<char>(a[4]), static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, GetDateFormatA, 6) {
  return static_cast<uint32_t>(
      GetDateFormatA(a[0], a[1], P<SYSTEMTIME>(a[2]), a.str(3), P<char>(a[4]), static_cast<int>(a[5])));
}

// --- files -------------------------------------------------------------------
// Opened to read: a mod's copy, if one has it (mods.cpp).
bool ReadOnly(DWORD access, DWORD disposition) {
  constexpr DWORD kWrite = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES |
                           FILE_WRITE_EA | DELETE | WRITE_DAC | WRITE_OWNER;
  return !(access & kWrite) && disposition == OPEN_EXISTING;
}
HLE_IMPORT(KERNEL32, CreateFileA, 7) {
  std::string mod;
  const char* name = a.str(0);
  if (ReadOnly(a[1], a[4]) && ModPath(name, &mod)) name = mod.c_str();
  return Opened(CreateFileA(name, a[1], a[2], nullptr, a[4], a[5], nullptr));
}
HLE_IMPORT(KERNEL32, CreateFileW, 7) {
  // The guest's UTF-16 name as a host wide string.
  const GWCHAR* guest = P<GWCHAR>(a[0]);
  if (!guest) return 0xFFFFFFFFu;
  std::wstring wide;
  for (; *guest; ++guest) wide += static_cast<wchar_t>(*guest);
  std::string mod;
  if (ReadOnly(a[1], a[4]) && ModPath(Narrow(wide).c_str(), &mod)) wide = Widen(mod.c_str());
  return Opened(CreateFileW(wide.c_str(), a[1], a[2], nullptr, a[4], a[5], nullptr));
}
HLE_IMPORT(KERNEL32, ReadFile, 5) {
  DWORD n = 0;
  const BOOL ok = ReadFile(H(a[0]), P<void>(a[1]), a[2], &n, nullptr);
  Out(a[3], n);
  return ok;
}
HLE_IMPORT(KERNEL32, WriteFile, 5) {
  DWORD n = 0;
  const BOOL ok = WriteFile(H(a[0]), P<void>(a[1]), a[2], &n, nullptr);
  Out(a[3], n);
  return ok;
}
HLE_IMPORT(KERNEL32, SetFilePointer, 4) {
  return SetFilePointer(H(a[0]), static_cast<LONG>(a[1]), P<LONG>(a[2]), a[3]);
}
HLE_IMPORT(KERNEL32, GetFileSize, 2) { return GetFileSize(H(a[0]), P<DWORD>(a[1])); }
HLE_IMPORT(KERNEL32, SetEndOfFile, 1) { return SetEndOfFile(H(a[0])); }
HLE_IMPORT(KERNEL32, FlushFileBuffers, 1) { return FlushFileBuffers(H(a[0])); }
HLE_IMPORT(KERNEL32, GetFileTime, 4) {
  return GetFileTime(H(a[0]), P<FILETIME>(a[1]), P<FILETIME>(a[2]), P<FILETIME>(a[3]));
}
HLE_IMPORT(KERNEL32, GetFileAttributesA, 1) {
  std::string mod;
  return GetFileAttributesA(ModPath(a.str(0), &mod) ? mod.c_str() : a.str(0));
}
HLE_IMPORT(KERNEL32, SetFileAttributesA, 2) { return SetFileAttributesA(a.str(0), a[1]); }
HLE_IMPORT(KERNEL32, CreateDirectoryA, 2) { return CreateDirectoryA(a.str(0), nullptr); }
HLE_IMPORT(KERNEL32, RemoveDirectoryA, 1) { return RemoveDirectoryA(a.str(0)); }
HLE_IMPORT(KERNEL32, DeleteFileA, 1) { return DeleteFileA(a.str(0)); }
HLE_IMPORT(KERNEL32, CopyFileA, 3) { return CopyFileA(a.str(0), a.str(1), a[2]); }
HLE_IMPORT(KERNEL32, MoveFileA, 2) { return MoveFileA(a.str(0), a.str(1)); }
HLE_IMPORT(KERNEL32, GetFullPathNameA, 4) {
  char* part = nullptr;
  const DWORD n = GetFullPathNameA(a.str(0), a[1], P<char>(a[2]), a[3] ? &part : nullptr);
  if (a[3]) W32(a[3], part ? a[2] + static_cast<uint32_t>(part - P<char>(a[2])) : 0);
  return n;
}
HLE_IMPORT(KERNEL32, FindFirstFileA, 2) {
  std::vector<WIN32_FIND_DATAA> items;
  if (ModListing(a.str(0), &items)) {
    // A folder a mod has: the merged listing, handed out from here.
    if (items.empty()) {
      SetLastError(ERROR_FILE_NOT_FOUND);
      return 0xFFFFFFFFu;
    }
    *P<WIN32_FIND_DATAA>(a[1]) = items[0];
    std::lock_guard<std::mutex> lock(g_findLock);
    const uint32_t id = g_nextFind++;
    g_listings[id] = {std::move(items), 1};
    return id;
  }
  HANDLE h = FindFirstFileA(a.str(0), P<WIN32_FIND_DATAA>(a[1]));
  if (h == INVALID_HANDLE_VALUE) return 0xFFFFFFFFu;
  std::lock_guard<std::mutex> lock(g_findLock);
  const uint32_t id = g_nextFind++;
  g_finds[id] = h;
  return id;
}
HLE_IMPORT(KERNEL32, FindNextFileA, 2) {
  HANDLE h;
  {
    std::lock_guard<std::mutex> lock(g_findLock);
    auto merged = g_listings.find(a[0]);
    if (merged != g_listings.end()) {
      Listing& l = merged->second;
      if (l.next >= l.items.size()) {
        SetLastError(ERROR_NO_MORE_FILES);
        return 0;
      }
      *P<WIN32_FIND_DATAA>(a[1]) = l.items[l.next++];
      return 1;
    }
    auto it = g_finds.find(a[0]);
    if (it == g_finds.end()) return 0;
    h = it->second;
  }
  return FindNextFileA(h, P<WIN32_FIND_DATAA>(a[1]));
}
HLE_IMPORT(KERNEL32, FindClose, 1) {
  HANDLE h;
  {
    std::lock_guard<std::mutex> lock(g_findLock);
    if (g_listings.erase(a[0])) return 1;
    auto it = g_finds.find(a[0]);
    if (it == g_finds.end()) return 0;
    h = it->second;
    g_finds.erase(it);
  }
  return FindClose(h);
}
HLE_IMPORT(KERNEL32, GetTempPathA, 2) { return GetTempPathA(a[0], P<char>(a[1])); }
HLE_IMPORT(KERNEL32, GetTempFileNameA, 4) { return GetTempFileNameA(a.str(0), a.str(1), a[2], P<char>(a[3])); }
HLE_IMPORT(KERNEL32, GetDriveTypeA, 1) { return GetDriveTypeA(a.str(0)); }
HLE_IMPORT(KERNEL32, GetDiskFreeSpaceA, 5) {
  return GetDiskFreeSpaceA(a.str(0), P<DWORD>(a[1]), P<DWORD>(a[2]), P<DWORD>(a[3]), P<DWORD>(a[4]));
}
HLE_IMPORT(KERNEL32, GetVolumeInformationA, 8) {
  return GetVolumeInformationA(a.str(0), P<char>(a[1]), a[2], P<DWORD>(a[3]), P<DWORD>(a[4]), P<DWORD>(a[5]),
                               P<char>(a[6]), a[7]);
}
HLE_IMPORT(KERNEL32, OpenFile, 3) {
  constexpr UINT kWrite = OF_WRITE | OF_READWRITE | OF_CREATE | OF_DELETE;
  std::string mod;
  const char* name = a.str(0);
  if (!(a[2] & kWrite) && ModPath(name, &mod)) name = mod.c_str();
  const auto f = OpenFile(name, P<OFSTRUCT>(a[1]), a[2]);
  const HANDLE h = reinterpret_cast<HANDLE>(static_cast<intptr_t>(f));
  return a[2] & (OF_EXIST | OF_DELETE | 0x0100) ? G(h) : Opened(h);  // (OF_PARSE:) no open handle
}
HLE_IMPORT(KERNEL32, SetCurrentDirectoryA, 1) { return SetCurrentDirectoryA(a.str(0)); }
HLE_IMPORT(KERNEL32, GetCurrentDirectoryA, 2) { return GetCurrentDirectoryA(a[0], P<char>(a[1])); }
HLE_IMPORT(KERNEL32, GetWindowsDirectoryA, 2) { return GetWindowsDirectoryA(P<char>(a[0]), a[1]); }
HLE_IMPORT(KERNEL32, GetSystemDirectoryA, 2) { return GetSystemDirectoryA(P<char>(a[0]), a[1]); }
HLE_IMPORT(KERNEL32, GetComputerNameA, 2) { return GetComputerNameA(P<char>(a[0]), P<DWORD>(a[1])); }
HLE_IMPORT(KERNEL32, GetProfileStringA, 5) {
  return GetProfileStringA(a.str(0), a.str(1), a.str(2), P<char>(a[3]), a[4]);
}
HLE_IMPORT(KERNEL32, GlobalAddAtomA, 1) { return GlobalAddAtomA(a.str(0)); }
HLE_IMPORT(KERNEL32, GlobalDeleteAtom, 1) { return GlobalDeleteAtom(static_cast<ATOM>(a[0])); }

// File mappings: a view is a copy of the file in guest memory (read only).
HLE_IMPORT(KERNEL32, CreateFileMappingA, 6) {
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(H(a[0]), &size)) return 0;
  std::lock_guard<std::mutex> lock(g_mapLock);
  const uint32_t h = g_nextMapping++;
  g_mappings[h] = {H(a[0]), a[4] ? a[4] : static_cast<uint32_t>(size.QuadPart)};
  return h;
}
HLE_IMPORT(KERNEL32, MapViewOfFile, 5) {
  Mapping m;
  {
    std::lock_guard<std::mutex> lock(g_mapLock);
    auto it = g_mappings.find(a[0]);
    if (it == g_mappings.end()) return 0;
    m = it->second;
  }
  const uint32_t offset = a[3], size = a[4] ? a[4] : m.size - offset;
  const uint32_t view = VirtualAlloc(0, size, kMemReserve | kMemCommit);
  if (!view) return 0;
  OVERLAPPED ov{};
  ov.Offset = offset;
  DWORD n = 0;
  ReadFile(m.file, P<void>(view), size, &n, &ov);
  std::lock_guard<std::mutex> lock(g_mapLock);
  g_views[view] = size;
  return view;
}
HLE_IMPORT(KERNEL32, UnmapViewOfFile, 1) {
  std::lock_guard<std::mutex> lock(g_mapLock);
  if (!g_views.erase(a[0])) return 0;
  return VirtualFree(a[0], 0, kMemRelease);
}

// --- locale and text -----------------------------------------------------------
HLE_IMPORT(KERNEL32, GetACP, 0) { return GetACP(); }
HLE_IMPORT(KERNEL32, GetOEMCP, 0) { return GetOEMCP(); }
HLE_IMPORT(KERNEL32, GetCPInfo, 2) { return GetCPInfo(a[0], P<CPINFO>(a[1])); }
HLE_IMPORT(KERNEL32, IsValidCodePage, 1) { return IsValidCodePage(a[0]); }
HLE_IMPORT(KERNEL32, IsValidLocale, 2) { return IsValidLocale(a[0], a[1]); }
HLE_IMPORT(KERNEL32, GetUserDefaultLCID, 0) { return GetUserDefaultLCID(); }
HLE_IMPORT(KERNEL32, EnumSystemLocalesA, 2) { return 1; }
HLE_IMPORT(KERNEL32, GetLocaleInfoA, 4) {
  return static_cast<uint32_t>(GetLocaleInfoA(a[0], a[1], P<char>(a[2]), static_cast<int>(a[3])));
}
HLE_IMPORT(KERNEL32, GetLocaleInfoW, 4) {
  return static_cast<uint32_t>(GetLocaleInfoW(a[0], a[1], P<GWCHAR>(a[2]), static_cast<int>(a[3])));
}
HLE_IMPORT(KERNEL32, GetStringTypeA, 5) {
  return GetStringTypeA(a[0], a[1], a.str(2), static_cast<int>(a[3]), P<WORD>(a[4]));
}
HLE_IMPORT(KERNEL32, GetStringTypeW, 4) {
  return GetStringTypeW(a[0], P<GWCHAR>(a[1]), static_cast<int>(a[2]), P<WORD>(a[3]));
}
HLE_IMPORT(KERNEL32, LCMapStringA, 6) {
  return static_cast<uint32_t>(
      LCMapStringA(a[0], a[1], a.str(2), static_cast<int>(a[3]), P<char>(a[4]), static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, LCMapStringW, 6) {
  return static_cast<uint32_t>(LCMapStringW(a[0], a[1], P<GWCHAR>(a[2]), static_cast<int>(a[3]), P<GWCHAR>(a[4]),
                                            static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, CompareStringA, 6) {
  return static_cast<uint32_t>(
      CompareStringA(a[0], a[1], a.str(2), static_cast<int>(a[3]), a.str(4), static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, CompareStringW, 6) {
  return static_cast<uint32_t>(CompareStringW(a[0], a[1], P<GWCHAR>(a[2]), static_cast<int>(a[3]),
                                              P<GWCHAR>(a[4]), static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, MultiByteToWideChar, 6) {
  return static_cast<uint32_t>(MultiByteToWideChar(a[0], a[1], a.str(2), static_cast<int>(a[3]), P<GWCHAR>(a[4]),
                                                   static_cast<int>(a[5])));
}
HLE_IMPORT(KERNEL32, WideCharToMultiByte, 8) {
  return static_cast<uint32_t>(WideCharToMultiByte(a[0], a[1], P<GWCHAR>(a[2]), static_cast<int>(a[3]),
                                                   P<char>(a[4]), static_cast<int>(a[5]), a.str(6), P<BOOL>(a[7])));
}

}  // namespace t3r::hle
