// Guest threads for the 64-bit host: each host thread that runs guest code
// has a Ctx, a guest stack and a guest TEB (fs:), all in guest memory.
#include <algorithm>
#include <atomic>
#include <mutex>
#include <iterator>
#include <cstdio>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"

#include <windows.h>
#ifdef _WIN32
#include <psapi.h>
#endif

namespace t3r::hle {
namespace {

struct ThreadState {
  Ctx ctx;
  uint32_t teb = 0;
};
thread_local ThreadState* t_state = nullptr;
thread_local HANDLE t_stop = nullptr;  // on a guest thread: its run's stop event

constexpr uint32_t kTebBytes = 0x2000;

uint32_t Peb() {
  static const uint32_t peb = [] {
    const uint32_t p = GuestAlloc(0x1000);
    W32(p + 0x08, Image().base);  // ImageBaseAddress
    W32(p + 0x18, ProcessHeap());
    return p;
  }();
  return peb;
}

void RunTlsCallbacks(uint32_t reason) {
  const GuestImage& im = Image();
  if (!im.tlsCallbacks) return;
  for (uint32_t p = im.tlsCallbacks; R32(p); p += 4) CallGuest(R32(p), {im.base, reason, 0});
}

// A TEB and stack for the calling host thread.
ThreadState* NewState(uint32_t stackBytes) {
  stackBytes = (std::max(stackBytes, 0x40000u) + 0xFFFF) & ~0xFFFFu;
  const uint32_t region = VirtualAlloc(0, kTebBytes + stackBytes, kMemReserve | kMemCommit);
  if (!region) Fatal(nullptr, "out of guest memory for a thread stack");
  auto* ts = new ThreadState{};
  const uint32_t teb = region, stackLo = region + kTebBytes, stackHi = stackLo + stackBytes;
  W32(teb + 0x00, 0xFFFFFFFFu);  // SEH chain: empty
  W32(teb + 0x04, stackHi);
  W32(teb + 0x08, stackLo);
  W32(teb + 0x18, teb);  // Self
  W32(teb + 0x20, GetCurrentProcessId());
  W32(teb + 0x24, GetCurrentThreadId());
  W32(teb + 0x30, Peb());
  // Static TLS: slot 0 holds this thread's copy of the image's template.
  const GuestImage& im = Image();
  const uint32_t tlsArray = GuestAlloc(64 * 4);
  if (im.tlsStart && im.tlsEnd >= im.tlsStart) {
    const uint32_t bytes = im.tlsEnd - im.tlsStart;
    const uint32_t block = GuestAlloc(bytes + im.tlsZeroFill + 16);
    std::memcpy(T3R_PTR(block), T3R_PTR(im.tlsStart), bytes);
    W32(tlsArray, block);
  }
  W32(teb + 0x2C, tlsArray);
  ts->teb = teb;
  ts->ctx.fs_base = teb;
  ts->ctx.fcw = 0x027F;  // x87 default: 53-bit precision, round to nearest
  ts->ctx.esp = stackHi - 64;
  t_state = ts;
  return ts;
}

struct Start {
  uint32_t fn, arg, stackBytes;
  HANDLE stop;
};

// The run's guest threads, and the event that ends them at a restart, in
// their next wait or sleep (GuestWait, GuestSleep).
struct Run {
  std::mutex lock;
  std::vector<HANDLE> threads;
  HANDLE stop = CreateEventA(nullptr, TRUE, FALSE, nullptr);
  bool restart = false;
};
Run& R() {
  static Run r;
  return r;
}

DWORD WINAPI ThreadMain(LPVOID p) {
  const Start s = *static_cast<Start*>(p);
  delete static_cast<Start*>(p);
  t_stop = s.stop;
  NewState(s.stackBytes);
  RunTlsCallbacks(2);  // DLL_THREAD_ATTACH
  return CallGuest(s.fn, {s.arg});
}

}  // namespace

Ctx* Current() {
  if (!t_state) NewState(0x100000);
  return &t_state->ctx;
}

uint32_t CurrentTeb() {
  Current();
  return t_state->teb;
}

uint32_t CallGuest(uint32_t fn, std::initializer_list<uint32_t> args) {
  Ctx* c = Current();
  const uint32_t esp = c->esp;
  for (auto it = std::rbegin(args); it != std::rend(args); ++it) PUSH32(*it);
  PUSH32(0u);  // return address (a recompiled ret only pops it)
  T3RFn f = rt::Lookup(fn);
  if (!f) Fatal(c, "callback to %08X, which is not recompiled code", fn);
  f(c);
  c->esp = esp;
  return c->eax;
}

uintptr_t StartGuestThread(uint32_t fn, uint32_t arg, uint32_t stackBytes, bool suspended, uint32_t* id) {
  DWORD tid = 0;
  // Recompiled code recurses on the host stack as the guest does on its own.
  HANDLE h = CreateThread(nullptr, 16u << 20, &ThreadMain, new Start{fn, arg, stackBytes, R().stop},
                          STACK_SIZE_PARAM_IS_A_RESERVATION | (suspended ? CREATE_SUSPENDED : 0), &tid);
  if (id) *id = tid;
  HANDLE dup = nullptr;
  if (h && DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup, SYNCHRONIZE, FALSE, 0)) {
    std::lock_guard<std::mutex> lock(R().lock);
    R().threads.push_back(dup);
  }
  return reinterpret_cast<uintptr_t>(h);
}

uint32_t GuestWait(uintptr_t handle, uint32_t ms) {
  const HANDLE h = reinterpret_cast<HANDLE>(handle);
  if (!t_stop) return WaitForSingleObject(h, ms);
  const HANDLE both[2] = {h, t_stop};
  const DWORD r = WaitForMultipleObjects(2, both, FALSE, ms);
  if (r == WAIT_OBJECT_0 + 1) ExitThread(0);
  return r;
}

void GuestSleep(uint32_t ms) {
  Sleep(ms);
  if (t_stop && WaitForSingleObject(t_stop, 0) == WAIT_OBJECT_0) ExitThread(0);
}

void RequestRestart() { R().restart = true; }

namespace {

// Ends the run's guest threads; false if some would not.
bool StopGuestThreads() {
  Run& r = R();
  std::vector<HANDLE> threads;
  {
    std::lock_guard<std::mutex> lock(r.lock);
    SetEvent(r.stop);
    threads.swap(r.threads);
  }
  unsigned running = 0;
  for (HANDLE h : threads) {
    if (WaitForSingleObject(h, 2000) == WAIT_TIMEOUT) ++running;
    CloseHandle(h);
  }
  std::lock_guard<std::mutex> lock(r.lock);
  // One that would not end yet keeps its event, set.
  if (running)
    r.stop = CreateEventA(nullptr, TRUE, FALSE, nullptr);
  else
    ResetEvent(r.stop);
  if (running) T3R_LOG("restart: %u guest thread(s) still running; keeping the old run's memory", running);
  return running == 0;
}

}  // namespace

void RunGuestEntry(uint32_t guestStackBytes) {
  ThreadState* ts = NewState(guestStackBytes);
  Ctx* c = &ts->ctx;
  const GuestImage& im = Image();
  T3RFn entry = rt::Lookup(im.entry);
  if (!entry) Fatal(c, "the entry point %08X is not recompiled", im.entry);
  const uint32_t stackHi = c->esp + 64;
  // The image as loaded (imports bound), for the next run to start from.
  std::vector<uint8_t> loaded;
  for (unsigned run = 0;; ++run) {
    if (run) {
      std::memcpy(T3R_PTR(im.base), loaded.data(), loaded.size());
      const uint32_t block = R32(R32(ts->teb + 0x2C));
      if (im.tlsStart && block) {
        const uint32_t bytes = im.tlsEnd - im.tlsStart;
        std::memcpy(T3R_PTR(block), T3R_PTR(im.tlsStart), bytes);
        std::memset(T3R_PTR(block + bytes), 0, im.tlsZeroFill);
      }
      W32(ts->teb + 0x00, 0xFFFFFFFFu);
      *c = Ctx{};
      c->fs_base = ts->teb;
      c->fcw = 0x027F;
      c->esp = stackHi - 64;
    } else {
      loaded.assign(T3R_PTR(im.base), T3R_PTR(im.base) + im.size);
      MarkRunMemory();
    }
    RunTlsCallbacks(1);  // DLL_PROCESS_ATTACH
    PUSH32(0u);
    T3R_LOG("entering guest at %08X (esp %08X)%s", im.entry, c->esp, run ? ", restarted" : "");
    entry(c);
    T3R_LOG("guest entry returned eax=%08X", c->eax);
    if (!R().restart) break;
    R().restart = false;
    // What the process exit would have ended: windows, threads, open movies,
    // COM objects and handles the game never released, and the run's memory.
    KeepGameWindow();
    const bool stopped = StopGuestThreads();
    StopBink();
    ReleaseSoundLeftovers();
    ReleaseInputLeftovers();
    ReleaseGfxLeftovers();
    if (stopped) {
      ResetKernel32();
      ReleaseRunMemory();
    }
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pm{};
    pm.cb = sizeof(pm);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm)))
      T3R_LOG("restart %u: private %zu MB, working set %zu MB", run + 1, pm.PrivateUsage >> 20, pm.WorkingSetSize >> 20);
#endif
  }
}

}  // namespace t3r::hle
