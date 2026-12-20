// USER32 for the 64-bit host, over the 64-bit Windows API.
//
// Windows: the game's classes are registered with HostWndProc, which calls
// the guest window procedure; messages whose lParam points at a structure
// get a guest copy of it (on the guest stack) for the call, copied back
// after. DefWindowProcA from the guest finds the host structure of the
// message being handled. Handles (HWND, HDC, HICON...) fit in 32 bits and
// are sign-extended back. Icons, cursors, bitmaps and dialogs the game loads
// from its own module come from T3Main.exe's resources in guest memory.
#include <windows.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"
#include "render/overlay.h"
#include "runtime/recomp.h"

namespace t3r::hle {
namespace {

// The 32-bit GWL_ indices (the 64-bit headers drop the pointer-sized ones).
constexpr int kGwlWndProc = -4, kGwlHInstance = -6, kGwlHwndParent = -8, kGwlUserData = -21;

template <typename T = HANDLE>
T H(uint32_t h) {
  return reinterpret_cast<T>(static_cast<intptr_t>(static_cast<int32_t>(h)));
}
uint32_t G(const void* h) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h)); }
template <typename T>
T* P(uint32_t a) {
  return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
}
HWND W(uint32_t h) { return H<HWND>(h); }
HINSTANCE Self() { return GetModuleHandleW(nullptr); }
// A guest HINSTANCE: the game's own module stands for this executable.
HINSTANCE Inst(uint32_t h) { return !h || h == Image().base ? Self() : H<HINSTANCE>(h); }

std::string Lower(const char* s) {
  std::string r(s ? s : "");
  for (char& ch : r) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
  return r;
}
// A class name argument: a string or an atom.
std::string ClassKey(uint32_t a) {
  if (a < 0x10000) return "#" + std::to_string(a);
  return Lower(reinterpret_cast<const char*>(T3R_PTR(a)));
}
const char* ClassArg(uint32_t a) {
  return a < 0x10000 ? MAKEINTRESOURCEA(a) : reinterpret_cast<const char*>(T3R_PTR(a));
}

// --- resources in T3Main.exe -------------------------------------------------
uint32_t RsrcRoot() {
  const uint32_t base = Image().base, nt = base + R32(base + 0x3C);
  const uint32_t rva = R32(nt + 24 + 96 + 2 * 8);
  return rva ? base + rva : 0;
}
bool SameName(uint32_t root, uint32_t entryName, uint32_t want) {
  if (want < 0x10000) return !(entryName & 0x80000000u) && entryName == want;
  if (!(entryName & 0x80000000u)) return false;
  const uint32_t s = root + (entryName & 0x7FFFFFFFu);
  const uint16_t len = R16(s);
  const char* name = reinterpret_cast<const char*>(T3R_PTR(want));
  if (name[0] == '#') return false;
  for (uint16_t i = 0; i < len; ++i)
    if (!name[i] || towupper(R16(s + 2 + 2 * i)) != static_cast<wint_t>(toupper(static_cast<unsigned char>(name[i]))))
      return false;
  return !name[len];
}
// The entry of `dir` called `want`; the first if want is UINT32_MAX.
uint32_t Child(uint32_t root, uint32_t dir, uint32_t want) {
  const uint32_t n = R16(dir + 12) + R16(dir + 14);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t e = dir + 16 + i * 8;
    if (want == UINT32_MAX || SameName(root, R32(e), want)) return R32(e + 4);
  }
  return UINT32_MAX;
}
// A resource of the game's module: its guest address and size.
bool FindResource(uint32_t type, uint32_t name, uint32_t* data, uint32_t* size) {
  const uint32_t root = RsrcRoot();
  if (!root) return false;
  uint32_t off = Child(root, root, type);
  if (off == UINT32_MAX || !(off & 0x80000000u)) return false;
  off = Child(root, root + (off & 0x7FFFFFFFu), name);
  if (off == UINT32_MAX || !(off & 0x80000000u)) return false;
  off = Child(root, root + (off & 0x7FFFFFFFu), UINT32_MAX);
  if (off == UINT32_MAX || (off & 0x80000000u)) return false;
  const uint32_t entry = root + off;
  *data = Image().base + R32(entry);
  *size = R32(entry + 4);
  return true;
}
HANDLE LoadGuestIcon(uint32_t name, bool icon, int cx, int cy, UINT flags) {
  uint32_t dir, size;
  if (!FindResource(icon ? 14 : 12, name, &dir, &size)) return nullptr;
  const int id = LookupIconIdFromDirectoryEx(P<BYTE>(dir), icon, cx, cy, flags & LR_MONOCHROME);
  uint32_t data;
  if (!id || !FindResource(icon ? 3 : 1, static_cast<uint32_t>(id), &data, &size)) return nullptr;
  return CreateIconFromResourceEx(P<BYTE>(data), size, icon, 0x00030000, cx, cy, flags & LR_MONOCHROME);
}

// --- windows ---------------------------------------------------------------
std::mutex g_lock;
std::unordered_map<std::string, uint32_t> g_classProcs;  // class -> guest proc
std::unordered_map<HWND, uint32_t> g_procs;              // window -> guest proc (or dialog proc)
std::unordered_map<HWND, bool> g_dialogs;
std::unordered_map<uint64_t, uint32_t> g_timerProcs;     // (hwnd << 32 | id) -> guest TIMERPROC
std::set<std::pair<HWND, UINT_PTR>> g_timers;            // all running ones
thread_local uint32_t t_creatingProc = 0, t_creatingParam = 0;
// Level travel restarts the game in the process (thread.cpp): its window is
// kept through the restart, painted black, and handed to the next run when
// it creates its window again, instead of closing and opening a new one.
HWND g_kept = nullptr;
HWND g_gameWnd = nullptr;  // the game's top-level window
// The game window on the way out of a restarting run, or kept: the shutdown
// leaves fullscreen (a 640x480 windowed device, the window sized to it and
// titled "Viewport"); the next run would only put it back, so none of it is
// done.
bool Frozen(HWND h) { return h && (h == g_kept || (h == g_gameWnd && t3r_restart_pending())); }
thread_local bool t_creatingDialog = false;

LRESULT CALLBACK HostWndProc(HWND, UINT, WPARAM, LPARAM);
INT_PTR CALLBACK HostDlgProc(HWND, UINT, WPARAM, LPARAM);

uint32_t ProcOf(HWND h) {
  std::lock_guard<std::mutex> lock(g_lock);
  auto it = g_procs.find(h);
  return it == g_procs.end() ? 0 : it->second;
}

// A message being handled by guest code, for DefWindowProcA.
struct InFlight {
  HWND hwnd;
  UINT msg;
  uint32_t guest;  // the guest copy of the structure
  LPARAM host;
};
thread_local std::vector<InFlight> t_inFlight;

// Guest copies of the structures messages point at. Guest layouts are the
// 32-bit ones; `ToGuest` fills the copy at g from the host's, `ToHost`
// copies it back.
uint32_t GuestBytes(UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_CREATE:
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTA*>(l);
      const size_t n = 48 + (cs->lpszName && !IS_INTRESOURCE(cs->lpszName) ? strlen(cs->lpszName) + 1 : 0) +
                       (cs->lpszClass && !IS_INTRESOURCE(cs->lpszClass) ? strlen(cs->lpszClass) + 1 : 0);
      return static_cast<uint32_t>(n);
    }
    case WM_GETMINMAXINFO:
      return 40;
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
      return 28;
    case WM_NCCALCSIZE:
      return w ? 52 + 28 : 16;
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
      return 8;
    case WM_SIZING:
    case WM_MOVING:
      return 16;
    case WM_SETTEXT:
    case WM_SETTINGCHANGE:
      return l ? static_cast<uint32_t>(strlen(reinterpret_cast<const char*>(l)) + 1) : 0;
    case WM_GETTEXT:
      return static_cast<uint32_t>(w);
    default:
      return 0;
  }
}
void WinPosToGuest(const WINDOWPOS* p, uint32_t g) {
  W32(g + 0, G(p->hwnd));
  W32(g + 4, G(p->hwndInsertAfter));
  W32(g + 8, p->x);
  W32(g + 12, p->y);
  W32(g + 16, p->cx);
  W32(g + 20, p->cy);
  W32(g + 24, p->flags);
}
void WinPosToHost(uint32_t g, WINDOWPOS* p) {
  p->hwnd = W(R32(g));
  p->hwndInsertAfter = W(R32(g + 4));
  p->x = static_cast<int>(R32(g + 8));
  p->y = static_cast<int>(R32(g + 12));
  p->cx = static_cast<int>(R32(g + 16));
  p->cy = static_cast<int>(R32(g + 20));
  p->flags = R32(g + 24);
}
void ToGuest(UINT m, WPARAM w, LPARAM l, uint32_t g, uint32_t createParam) {
  switch (m) {
    case WM_CREATE:
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTA*>(l);
      W32(g + 0, createParam);
      W32(g + 4, Image().base);
      W32(g + 8, G(cs->hMenu));
      W32(g + 12, G(cs->hwndParent));
      W32(g + 16, cs->cy);
      W32(g + 20, cs->cx);
      W32(g + 24, cs->y);
      W32(g + 28, cs->x);
      W32(g + 32, static_cast<uint32_t>(cs->style));
      W32(g + 44, cs->dwExStyle);
      uint32_t s = g + 48;
      auto str = [&](const char* text, uint32_t field) {
        if (!text || IS_INTRESOURCE(text)) {
          W32(g + field, G(text));
          return;
        }
        const size_t n = strlen(text) + 1;
        std::memcpy(T3R_PTR(s), text, n);
        W32(g + field, s);
        s += static_cast<uint32_t>(n);
      };
      str(cs->lpszName, 36);
      str(cs->lpszClass, 40);
      break;
    }
    case WM_GETMINMAXINFO:
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
    case WM_SIZING:
    case WM_MOVING:
    case WM_SETTEXT:
    case WM_SETTINGCHANGE:
      std::memcpy(T3R_PTR(g), reinterpret_cast<const void*>(l), GuestBytes(m, w, l));
      break;
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
      WinPosToGuest(reinterpret_cast<const WINDOWPOS*>(l), g);
      break;
    case WM_NCCALCSIZE:
      if (w) {
        const auto* p = reinterpret_cast<const NCCALCSIZE_PARAMS*>(l);
        std::memcpy(T3R_PTR(g), p->rgrc, 48);
        W32(g + 48, g + 52);
        WinPosToGuest(p->lppos, g + 52);
      } else {
        std::memcpy(T3R_PTR(g), reinterpret_cast<const void*>(l), 16);
      }
      break;
    case WM_GETTEXT:
      if (w) W8(g, 0);
      break;
  }
}
void ToHost(UINT m, WPARAM w, uint32_t g, LPARAM l) {
  switch (m) {
    case WM_GETMINMAXINFO:
    case WM_STYLECHANGING:
    case WM_SIZING:
    case WM_MOVING:
      std::memcpy(reinterpret_cast<void*>(l), T3R_PTR(g), GuestBytes(m, w, l));
      break;
    case WM_WINDOWPOSCHANGING:
      WinPosToHost(g, reinterpret_cast<WINDOWPOS*>(l));
      break;
    case WM_NCCALCSIZE:
      if (w) {
        auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(l);
        std::memcpy(p->rgrc, T3R_PTR(g), 48);
        WinPosToHost(g + 52, p->lppos);
      } else {
        std::memcpy(reinterpret_cast<void*>(l), T3R_PTR(g), 16);
      }
      break;
    case WM_GETTEXT:
      if (w) std::memcpy(reinterpret_cast<void*>(l), T3R_PTR(g), w);
      break;
  }
}

// Calls a guest window or dialog procedure for a host message.
LRESULT CallGuestProc(uint32_t proc, HWND h, UINT m, WPARAM w, LPARAM l, uint32_t createParam = 0) {
  Ctx* c = Current();
  const uint32_t esp = c->esp;
  uint32_t gl = static_cast<uint32_t>(l);
  const uint32_t bytes = l ? GuestBytes(m, w, l) : 0;
  if (bytes) {
    c->esp = (c->esp - bytes - 16) & ~15u;
    gl = c->esp;
    ToGuest(m, w, l, gl, createParam);
    t_inFlight.push_back({h, m, gl, l});
  }
  const uint32_t r = CallGuest(proc, {G(h), m, static_cast<uint32_t>(w), gl});
  if (bytes) {
    ToHost(m, w, gl, l);
    t_inFlight.pop_back();
  }
  c->esp = esp;
  return static_cast<LRESULT>(static_cast<int32_t>(r));
}

// --- window mode ([Graphics] Borderless / Windowed) --------------------------
// Borderless covers the
// device's monitor; windowed is a framed window whose inside is the back
// buffer, centred in the work area. The game's own moves, restyles and
// display mode changes are overridden, and the mouse is kept to the window
// while it is in front ([Input] CaptureMouse).
constexpr LONG kBorderlessStyle = WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
constexpr LONG kWindowedStyle =
    WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
constexpr LONG kWindowedExStyle = WS_EX_APPWINDOW | WS_EX_WINDOWEDGE;
uint32_t g_bbWidth = 0, g_bbHeight = 0;  // the back buffer: the game's cursor space
HMONITOR g_monitor = nullptr;            // the device's
bool g_ownStyled = false;                // the window has the host's style (a mode left later restores it)
bool g_leftWindow = false;               // fullscreen again after a window: the game would put its window back
bool g_sizeMove = false;                 // in Windows' move/size loop
int g_shownForFrame = 0;                 // ShowCursor counts added over the frame

LONG OwnStyle() { return Display().borderless ? kBorderlessStyle : kWindowedStyle; }

MONITORINFO MonitorOf(HWND h) {
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(g_monitor ? g_monitor : MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
  return mi;
}

RECT TargetRect(HWND h) {
  const MONITORINFO mi = MonitorOf(h);
  if (Display().borderless || !g_bbWidth || !g_bbHeight) return mi.rcMonitor;
  RECT r{0, 0, static_cast<LONG>(g_bbWidth), static_cast<LONG>(g_bbHeight)};
  AdjustWindowRectEx(&r, kWindowedStyle, FALSE, kWindowedExStyle);
  const RECT& wa = mi.rcWork;
  const LONG w = r.right - r.left, ht = r.bottom - r.top;
  const LONG x = wa.left + std::max<LONG>(0, (wa.right - wa.left - w) / 2);
  const LONG y = wa.top + std::max<LONG>(0, (wa.bottom - wa.top - ht) / 2);
  return RECT{x, y, x + w, y + ht};
}

// The mouse clipped to the inside while the game is in front. Not while it
// is on the title bar or border: pulled into the inside under a held button,
// Windows would drag the window after it.
void ApplyClip() {
  const HWND h = g_gameWnd;
  if (!Display().captureMouse || !h || g_kept) return;
  if (GetForegroundWindow() != h || IsIconic(h) || g_sizeMove) {
    ClipCursor(nullptr);
    return;
  }
  RECT rc;
  GetClientRect(h, &rc);
  MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&rc), 2);
  POINT p;
  if (GetCursorPos(&p) && !PtInRect(&rc, p) && WindowFromPoint(p) == h) return;
  ClipCursor(&rc);
}

// The game hides the Windows cursor for all its windows while it has the
// mouse: over a window's own frame it is shown again.
void ShowCursorOverFrame(bool overFrame) {
  if (overFrame) {
    int count = ShowCursor(TRUE);
    if (count > 0) {
      ShowCursor(FALSE);  // shown already
      return;
    }
    for (++g_shownForFrame; count < 0; ++g_shownForFrame) count = ShowCursor(TRUE);
  } else {
    for (; g_shownForFrame > 0; --g_shownForFrame) ShowCursor(FALSE);
  }
}

// Messages to the game window the host answers or acts on first (borderless
// or windowed); true with *r set when the game is not to see it.
bool OwnWindowMessage(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT* r) {
  switch (m) {
    // On losing the focus the game pauses its sound and its main loop sleeps
    // until the next message: right for exclusive fullscreen, but a window
    // would stop drawing whenever another has the focus.
    case WM_ACTIVATEAPP:
      if (w) return false;
      ClipCursor(nullptr);
      *r = DefWindowProcA(h, m, w, l);
      return true;
    // The game answers WM_NCPAINT itself once its viewport is up (no frame
    // in fullscreen), and uxtheme then stops drawing the frame: Windows'.
    case WM_NCPAINT:
      *r = DefWindowProcA(h, m, w, l);
      return true;
    case WM_ENTERSIZEMOVE:
      g_sizeMove = true;
      ClipCursor(nullptr);
      return false;
    case WM_EXITSIZEMOVE:
      g_sizeMove = false;
      return false;
    case WM_SETCURSOR:
      if (reinterpret_cast<HWND>(w) == h) {
        const bool client = LOWORD(l) == HTCLIENT;
        ShowCursorOverFrame(!client);
        if (client && !(GetKeyState(VK_LBUTTON) & 0x8000) && !(GetKeyState(VK_RBUTTON) & 0x8000)) ApplyClip();
      }
      return false;
  }
  return false;
}

LRESULT KeptWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
      EndPaint(h, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_CLOSE:
      return 0;
  }
  return DefWindowProcA(h, m, w, l);
}

LRESULT CALLBACK HostWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (h == g_kept) return KeptWndProc(h, m, w, l);
  uint32_t proc = ProcOf(h);
  uint32_t createParam = 0;
  if (!proc && t_creatingProc) {
    // The first messages of a window CreateWindowExA is making.
    proc = t_creatingProc;
    createParam = t_creatingParam;
    std::lock_guard<std::mutex> lock(g_lock);
    g_procs[h] = proc;
  } else if (m == WM_NCCREATE || m == WM_CREATE) {
    createParam = t_creatingParam;
  }
  if (m == WM_TIMER && !l) {
    std::unique_lock<std::mutex> lock(g_lock);
    auto it = g_timerProcs.find(uint64_t{G(h)} << 32 | static_cast<uint32_t>(w));
    if (it != g_timerProcs.end()) {
      const uint32_t tp = it->second;
      lock.unlock();
      CallGuest(tp, {G(h), WM_TIMER, static_cast<uint32_t>(w), GetTickCount()});
      return 0;
    }
  }
  if (!proc) return DefWindowProcA(h, m, w, l);
  const bool game = h == g_gameWnd;
  // F11 (unbound in the game) shows or hides the performance overlay; the
  // game still gets the key. Not on auto-repeat.
  if (game && m == WM_KEYDOWN && w == VK_F11 && !(l & (1 << 30))) overlay::Toggle();
  if (game && m == WM_DISPLAYCHANGE) DisplayChanged();
  // The game's own answer destroys the window under the frame in progress,
  // which in a level then crashes without its view (UGameEngine::Tick).
  if (game && m == WM_CLOSE) {
    T3R_LOG("window: closed, leaving the game");
    RequestExit();
    return 0;
  }
  if (game && OwnWindow()) {
    LRESULT own;
    if (OwnWindowMessage(h, m, w, l, &own)) return own;
  }
  const LRESULT r = CallGuestProc(proc, h, m, w, l, createParam);
  if (game) {
    switch (m) {
      case WM_ACTIVATE:
      case WM_ACTIVATEAPP:
      case WM_SIZE:
      case WM_MOVE:
      case WM_WINDOWPOSCHANGED:
      case WM_SETFOCUS:
      case WM_EXITSIZEMOVE:
        ApplyClip();
        break;
      case WM_DESTROY:
        PadShutdown();  // no keys left held down
        [[fallthrough]];
      case WM_KILLFOCUS:
        ClipCursor(nullptr);
        break;
    }
  }
  if (m == WM_NCDESTROY) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_procs.erase(h);
  }
  return r;
}

INT_PTR CALLBACK HostDlgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  uint32_t proc = ProcOf(h);
  if (!proc && t_creatingProc && t_creatingDialog) {
    proc = t_creatingProc;
    std::lock_guard<std::mutex> lock(g_lock);
    g_procs[h] = proc;
  }
  if (!proc) return FALSE;
  // WM_INITDIALOG's lParam is the guest's own init parameter.
  if (m == WM_INITDIALOG) return CallGuest(proc, {G(h), m, static_cast<uint32_t>(w), static_cast<uint32_t>(l)});
  const LRESULT r = CallGuestProc(proc, h, m, w, l);
  if (m == WM_NCDESTROY) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_procs.erase(h);
  }
  return r;
}

// MSG: 28 bytes in the guest.
void MsgToGuest(const MSG& m, uint32_t g) {
  W32(g + 0, G(m.hwnd));
  W32(g + 4, m.message);
  W32(g + 8, static_cast<uint32_t>(m.wParam));
  W32(g + 12, static_cast<uint32_t>(m.lParam));
  W32(g + 16, m.time);
  W32(g + 20, m.pt.x);
  W32(g + 24, m.pt.y);
}
MSG MsgToHost(uint32_t g) {
  MSG m{};
  m.hwnd = W(R32(g));
  m.message = R32(g + 4);
  m.wParam = R32(g + 8);
  m.lParam = static_cast<LPARAM>(static_cast<int32_t>(R32(g + 12)));
  m.time = R32(g + 16);
  m.pt.x = static_cast<LONG>(R32(g + 20));
  m.pt.y = static_cast<LONG>(R32(g + 24));
  return m;
}

uint32_t Dialog(uint32_t inst, uint32_t tmpl, bool indirect, uint32_t parent, uint32_t proc, uint32_t param,
                bool modal) {
  uint32_t data = tmpl, size = 0;
  if (!indirect && (Inst(inst) != Self() || !FindResource(5, tmpl, &data, &size))) {
    T3R_LOG("dialog %08X: template not found", tmpl);
    return modal ? static_cast<uint32_t>(-1) : 0;
  }
  t_creatingProc = proc;
  t_creatingDialog = true;
  uint32_t r;
  if (modal)
    r = static_cast<uint32_t>(
        DialogBoxIndirectParamA(Self(), P<DLGTEMPLATE>(data), W(parent), &HostDlgProc, static_cast<LPARAM>(param)));
  else
    r = G(CreateDialogIndirectParamA(Self(), P<DLGTEMPLATE>(data), W(parent), &HostDlgProc,
                                     static_cast<LPARAM>(param)));
  t_creatingProc = 0;
  t_creatingDialog = false;
  return r;
}

// wsprintfA's formatting over guest varargs (no floating point, as wsprintf).
std::string Format(const char* f, uint32_t args) {
  std::string out;
  while (*f) {
    if (*f != '%') {
      out += *f++;
      continue;
    }
    const char* start = f++;
    if (*f == '%') {
      out += *f++;
      continue;
    }
    while (*f == '-' || *f == '#' || *f == '0' || *f == ' ' || *f == '+') ++f;
    while (isdigit(static_cast<unsigned char>(*f))) ++f;
    if (*f == '.') {
      ++f;
      while (isdigit(static_cast<unsigned char>(*f))) ++f;
    }
    bool wide = false;
    if (*f == 'l' || *f == 'h') ++f;
    else if (*f == 'w') { wide = true; ++f; }
    const char conv = *f ? *f++ : 0;
    std::string spec(start, f);
    char buf[512];
    const uint32_t v = R32(args);
    args += 4;
    switch (conv) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'c': {
        std::string s = spec;
        if (s.size() >= 2 && (s[s.size() - 2] == 'l' || s[s.size() - 2] == 'h')) s.erase(s.size() - 2, 1);
        std::snprintf(buf, sizeof buf, s.c_str(), conv == 'c' ? static_cast<int>(v & 0xFF) : static_cast<int>(v));
        out += buf;
        break;
      }
      case 's': case 'S': {
        std::string s = spec;
        s.erase(std::remove(s.begin(), s.end(), 'l'), s.end());
        s.erase(std::remove(s.begin(), s.end(), 'h'), s.end());
        s.erase(std::remove(s.begin(), s.end(), 'w'), s.end());
        if (wide || conv == 'S') {
          std::string narrow;
          for (uint32_t p = v; p && R16(p); p += 2) narrow += static_cast<char>(R16(p));
          s.back() = 's';
          std::snprintf(buf, sizeof buf, s.c_str(), narrow.c_str());
        } else {
          s.back() = 's';
          std::snprintf(buf, sizeof buf, s.c_str(), v ? reinterpret_cast<const char*>(T3R_PTR(v)) : "(null)");
        }
        out += buf;
        break;
      }
      default:
        out += spec;
        break;
    }
  }
  return out;
}

bool g_menuCursorVisible = false;
uint32_t g_cursorState = 0;  // the game's input state (front-end cursor X at +0x818, Y at +0x814)

bool ClientRect(RECT* rc) {
  return g_gameWnd && g_bbWidth && g_bbHeight && GetClientRect(g_gameWnd, rc) && rc->right > 0 && rc->bottom > 0;
}

}  // namespace

void SetBackBufferSize(uint32_t width, uint32_t height) {
  g_bbWidth = width;
  g_bbHeight = height;
}
void SetMenuCursorVisible(bool visible) { g_menuCursorVisible = visible; }
bool MenuCursorVisible() { return g_menuCursorVisible; }

bool PointerInBackBuffer(int32_t* x, int32_t* y) {
  RECT rc;
  POINT p;
  const HWND fg = GetForegroundWindow();
  if (!ClientRect(&rc) || (fg != g_gameWnd && GetAncestor(g_gameWnd, GA_ROOT) != fg) || !GetCursorPos(&p) ||
      !ScreenToClient(g_gameWnd, &p))
    return false;
  *x = std::clamp<int32_t>(MulDiv(p.x, static_cast<int>(g_bbWidth), rc.right), 0, static_cast<int32_t>(g_bbWidth) - 1);
  *y = std::clamp<int32_t>(MulDiv(p.y, static_cast<int>(g_bbHeight), rc.bottom), 0, static_cast<int32_t>(g_bbHeight) - 1);
  return true;
}

bool BackBufferToScreen(int32_t x, int32_t y, int32_t* sx, int32_t* sy) {
  RECT rc;
  if (!ClientRect(&rc)) return false;
  POINT p{MulDiv(x, rc.right, static_cast<int>(g_bbWidth)), MulDiv(y, rc.bottom, static_cast<int>(g_bbHeight))};
  if (!ClientToScreen(g_gameWnd, &p)) return false;
  *sx = p.x;
  *sy = p.y;
  return true;
}

bool KeepPointerOnRecentre() {
  constexpr uint32_t kInputManager = 0x10F39880;  // its state pointer at +0x678
  const uint32_t state = g_cursorState ? g_cursorState : R32(kInputManager + 0x678);
  int32_t x, y;
  if (!state || !PointerInBackBuffer(&x, &y)) return false;
  W32(state + 0x818, static_cast<uint32_t>(x));
  W32(state + 0x814, static_cast<uint32_t>(y));
  return true;
}

void NoteCursorState(uint32_t state) { g_cursorState = state; }

bool GameWindowActive() {
  if (!g_gameWnd || g_kept) return false;
  const HWND fg = GetForegroundWindow();
  return fg == g_gameWnd || GetAncestor(g_gameWnd, GA_ROOT) == fg;
}

void MoveMenuPointer(float dx, float dy) {
  static float fx = 0, fy = 0;  // what is left of a pixel
  int32_t x, y;
  if (!g_bbWidth || !g_bbHeight || !PointerInBackBuffer(&x, &y)) return;
  fx += dx * static_cast<float>(g_bbHeight);
  fy += dy * static_cast<float>(g_bbHeight);
  const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
  fx -= static_cast<float>(ix);
  fy -= static_cast<float>(iy);
  if (!ix && !iy) return;
  SetMenuPointer(x + ix, y + iy);
}

void SetMenuPointer(int32_t x, int32_t y) {
  x = std::clamp<int32_t>(x, 0, static_cast<int32_t>(g_bbWidth) - 1);
  y = std::clamp<int32_t>(y, 0, static_cast<int32_t>(g_bbHeight) - 1);
  int32_t sx, sy;
  if (BackBufferToScreen(x, y, &sx, &sy)) SetCursorPos(sx, sy);
  // The game hit-tests against its own copy of the position.
  constexpr uint32_t kInputManager = 0x10F39880;  // its state pointer at +0x678
  const uint32_t state = g_cursorState ? g_cursorState : R32(kInputManager + 0x678);
  if (state) {
    W32(state + 0x818, static_cast<uint32_t>(x));
    W32(state + 0x814, static_cast<uint32_t>(y));
  }
}

void* GameMonitor() {
  if (g_monitor) return g_monitor;
  return MonitorFromWindow(g_gameWnd, MONITOR_DEFAULTTOPRIMARY);
}

// Between runs: nothing reaches the old run's window code any more. Its game
// window is kept for the next one, its other windows and timers go.
void KeepGameWindow() {
  PadShutdown();
  g_cursorState = 0;  // the run's input state, freed with its memory
  g_menuCursorVisible = false;
  ClipCursor(nullptr);
  ReleaseCapture();
  std::unordered_map<HWND, uint32_t> windows;
  std::set<std::pair<HWND, UINT_PTR>> timers;
  {
    std::lock_guard<std::mutex> lock(g_lock);
    windows.swap(g_procs);
    timers.swap(g_timers);
    g_timerProcs.clear();
    g_dialogs.clear();
  }
  for (const auto& [h, id] : timers) KillTimer(h, id);
  for (const auto& [h, proc] : windows)
    if (h != g_gameWnd && IsWindow(h)) DestroyWindow(h);
  MSG m;
  while (PeekMessageA(&m, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE)) {
  }
  if (!g_gameWnd || !IsWindow(g_gameWnd)) return;
  g_kept = g_gameWnd;
  InvalidateRect(g_kept, nullptr, TRUE);
  T3R_LOG("window: game window %p kept for the restart, %zu other(s) closed, %zu timer(s)", g_kept, windows.size() - 1,
          timers.size());
}

void PlaceGameWindow(void* monitor) {
  if (monitor) g_monitor = static_cast<HMONITOR>(monitor);
  const HWND h = g_gameWnd;
  if (!h || g_kept || t3r_restart_pending()) return;
  if (!OwnWindow()) {
    // Back to fullscreen from the options screen: a popup over the monitor,
    // as the game made it. The game would move it back to where the window
    // was: its moves are overridden from now on (SetWindowPos, MoveWindow).
    if (g_ownStyled) {
      g_ownStyled = false;
      g_leftWindow = true;
      const RECT m = MonitorOf(h).rcMonitor;
      SetWindowLongA(h, GWL_STYLE, kBorderlessStyle | (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE));
      SetWindowLongA(h, GWL_EXSTYLE, GetWindowLongA(h, GWL_EXSTYLE) & ~(kWindowedExStyle | WS_EX_DLGMODALFRAME));
      SetWindowPos(h, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top,
                   SWP_FRAMECHANGED | SWP_NOACTIVATE);
      T3R_LOG("window: fullscreen again");
    }
  } else {
    g_ownStyled = true;
    g_leftWindow = false;
    const RECT t = TargetRect(h);
    const bool windowed = Display().windowed;
    SetWindowLongA(h, GWL_STYLE, OwnStyle() | (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE));
    LONG ex = GetWindowLongA(h, GWL_EXSTYLE) &
              ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE | WS_EX_TOPMOST);
    if (windowed) ex |= kWindowedExStyle;
    SetWindowLongA(h, GWL_EXSTYLE, ex);
    SetWindowPos(h, windowed ? HWND_NOTOPMOST : HWND_TOP, t.left, t.top, t.right - t.left, t.bottom - t.top,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE);
    RECT c{};
    GetClientRect(h, &c);
    T3R_LOG("window: %s at %ld,%ld, inside %ldx%ld", windowed ? "windowed" : "borderless", t.left, t.top, c.right,
            c.bottom);
  }
  ApplyClip();
}

// --- classes and windows ------------------------------------------------------
HLE_IMPORT(USER32, RegisterClassExA, 1) {
  const uint32_t w = a[0];
  WNDCLASSEXA wc{};
  wc.cbSize = sizeof wc;
  wc.style = R32(w + 4);
  wc.lpfnWndProc = &HostWndProc;
  wc.cbClsExtra = static_cast<int>(R32(w + 12));
  wc.cbWndExtra = static_cast<int>(R32(w + 16));
  wc.hInstance = Self();
  wc.hIcon = H<HICON>(R32(w + 24));
  wc.hCursor = H<HCURSOR>(R32(w + 28));
  wc.hbrBackground = H<HBRUSH>(R32(w + 32));
  wc.lpszMenuName = ClassArg(R32(w + 36));
  wc.lpszClassName = ClassArg(R32(w + 40));
  wc.hIconSm = H<HICON>(R32(w + 44));
  if (R32(w + 36) && R32(w + 36) >= 0x10000) wc.lpszMenuName = nullptr;  // menus: not used
  ATOM atom = RegisterClassExA(&wc);
  if (!atom && GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
    // A restarted run's: the class outlives the run that registered it (the
    // kept window has it); same window procedure, as the image is the same.
    WNDCLASSEXA existing{sizeof(existing)};
    atom = static_cast<ATOM>(GetClassInfoExA(wc.hInstance, wc.lpszClassName, &existing));
  }
  if (atom) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_classProcs[ClassKey(R32(w + 40))] = R32(w + 8);
    g_classProcs["#" + std::to_string(atom)] = R32(w + 8);
  }
  return atom;
}
HLE_IMPORT(USER32, GetClassInfoExA, 3) {
  WNDCLASSEXA wc{};
  wc.cbSize = sizeof wc;
  if (!GetClassInfoExA(Inst(a[0]), ClassArg(a[1]), &wc)) return 0;
  uint32_t proc = 0;
  {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_classProcs.find(ClassKey(a[1]));
    if (it != g_classProcs.end()) proc = it->second;
  }
  const uint32_t w = a[2];
  W32(w + 0, 48);
  W32(w + 4, wc.style);
  W32(w + 8, proc);
  W32(w + 12, static_cast<uint32_t>(wc.cbClsExtra));
  W32(w + 16, static_cast<uint32_t>(wc.cbWndExtra));
  W32(w + 20, wc.hInstance == Self() ? Image().base : G(wc.hInstance));
  W32(w + 24, G(wc.hIcon));
  W32(w + 28, G(wc.hCursor));
  W32(w + 32, G(wc.hbrBackground));
  W32(w + 36, 0);
  W32(w + 40, a[1]);
  W32(w + 44, G(wc.hIconSm));
  return 1;
}
HLE_IMPORT(USER32, CreateWindowExA, 12) {
  uint32_t proc = 0;
  {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_classProcs.find(ClassKey(a[1]));
    if (it != g_classProcs.end()) proc = it->second;
  }
  if (g_kept && proc && !a[8] && IsWindow(g_kept)) {
    char name[256] = {};
    GetClassNameA(g_kept, name, sizeof name);
    if (Lower(name) == ClassKey(a[1])) {
      // The next run makes its game window: hand it the kept one, with the
      // messages creating a window sends, so the game's window code binds to it.
      const HWND h = g_kept;
      {
        std::lock_guard<std::mutex> lock(g_lock);
        g_procs[h] = proc;
      }
      // Direct3D (DXVK) subclasses its device window; the old run's devices
      // are gone, so the window goes back to its class procedure.
      const auto current = reinterpret_cast<WNDPROC>(GetWindowLongPtrA(h, GWLP_WNDPROC));
      if (current != &HostWndProc) {
        T3R_LOG("window: kept window procedure was %p; reset", reinterpret_cast<void*>(current));
        SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HostWndProc));
      }
      g_kept = nullptr;
      if (a.str(2)) SetWindowTextA(h, a.str(2));
      CREATESTRUCTA cs{nullptr, Inst(a[10]), H<HMENU>(a[9]), nullptr, static_cast<int>(a[7]), static_cast<int>(a[6]),
                       static_cast<int>(a[5]), static_cast<int>(a[4]), static_cast<LONG>(a[3]), a.str(2),
                       ClassArg(a[1]), a[0]};
      const LPARAM l = reinterpret_cast<LPARAM>(&cs);
      if (CallGuestProc(proc, h, WM_NCCREATE, 0, l, a[11]) && CallGuestProc(proc, h, WM_CREATE, 0, l, a[11]) != -1) {
        RECT rc{}, wr{};
        GetClientRect(h, &rc);
        GetWindowRect(h, &wr);
        CallGuestProc(proc, h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(rc.right, rc.bottom));
        CallGuestProc(proc, h, WM_MOVE, 0, MAKELPARAM(wr.left, wr.top));
        // A new window would be activated and given the focus as it is shown;
        // the kept one already has both, so tell the restarted game (from its
        // own message loop), or it leaves its input devices unacquired.
        if (GetForegroundWindow() == h) {
          PostMessageA(h, WM_ACTIVATEAPP, TRUE, 0);
          PostMessageA(h, WM_ACTIVATE, WA_ACTIVE, 0);
          PostMessageA(h, WM_SETFOCUS, 0, 0);
        }
        g_gameWnd = h;
        T3R_LOG("window: kept window %p handed to the restarted game", h);
        return G(h);
      }
      T3R_LOG("window: the game refused the kept window; making a new one");
      {
        std::lock_guard<std::mutex> lock(g_lock);
        g_procs.erase(h);
      }
      DestroyWindow(h);
    }
  }
  t_creatingProc = proc;
  t_creatingParam = a[11];
  t_creatingDialog = false;
  HWND h = CreateWindowExA(a[0], ClassArg(a[1]), a.str(2), a[3], static_cast<int>(a[4]), static_cast<int>(a[5]),
                           static_cast<int>(a[6]), static_cast<int>(a[7]), W(a[8]), H<HMENU>(a[9]), Inst(a[10]),
                           nullptr);
  t_creatingProc = 0;
  t_creatingParam = 0;
  if (h && proc && !a[8]) g_gameWnd = h;
  T3R_LOG("CreateWindowExA(%s, \"%s\") -> %p", ClassKey(a[1]).c_str(), a.str(2) ? a.str(2) : "", h);
  return G(h);
}
// The game window stays through a restart.
HLE_IMPORT(USER32, DestroyWindow, 1) { return Frozen(W(a[0])) ? 1 : DestroyWindow(W(a[0])); }
HLE_IMPORT(USER32, DefWindowProcA, 4) {
  const HWND h = W(a[0]);
  const UINT m = a[1];
  if (m == WM_SETTEXT && Frozen(h)) return 1;
  for (auto it = t_inFlight.rbegin(); it != t_inFlight.rend(); ++it) {
    if (it->hwnd == h && it->msg == m && it->guest == a[3]) {
      // The guest passes on the message it is handling: the host structure,
      // with the guest's changes.
      ToHost(m, a[2], a[3], it->host);
      const LRESULT r = DefWindowProcA(h, m, a[2], it->host);
      const uint32_t createParam = (m == WM_CREATE || m == WM_NCCREATE) ? R32(a[3]) : 0;
      ToGuest(m, a[2], it->host, a[3], createParam);
      return static_cast<uint32_t>(r);
    }
  }
  LPARAM l = static_cast<LPARAM>(static_cast<int32_t>(a[3]));
  if ((m == WM_SETTEXT || m == WM_GETTEXT) && a[3]) l = reinterpret_cast<LPARAM>(T3R_PTR(a[3]));
  return static_cast<uint32_t>(DefWindowProcA(h, m, a[2], l));
}
HLE_IMPORT(USER32, CallWindowProcA, 5) {
  if (rt::Lookup(a[0])) {
    Ctx* cc = Current();
    (void)cc;
    return CallGuest(a[0], {a[1], a[2], a[3], a[4]});
  }
  T3R_LOG("CallWindowProcA(%08X): not a guest procedure", a[0]);
  return static_cast<uint32_t>(DefWindowProcA(W(a[1]), a[2], a[3], static_cast<LPARAM>(static_cast<int32_t>(a[4]))));
}
HLE_IMPORT(USER32, DefMDIChildProcA, 4) {
  return static_cast<uint32_t>(DefMDIChildProcA(W(a[0]), a[1], a[2], static_cast<LPARAM>(static_cast<int32_t>(a[3]))));
}
HLE_IMPORT(USER32, SetWindowLongA, 3) {
  const int index = static_cast<int>(a[1]);
  if (g_kept && W(a[0]) == g_kept)  // no run's to change
    return index == kGwlWndProc ? 0u : static_cast<uint32_t>(GetWindowLongA(g_kept, index));
  if (Frozen(W(a[0])) && (index == GWL_STYLE || index == GWL_EXSTYLE))
    return static_cast<uint32_t>(GetWindowLongA(W(a[0]), index));
  uint32_t value = a[2];
  if (W(a[0]) == g_gameWnd && OwnWindow()) {
    if (index == GWL_STYLE) value = static_cast<uint32_t>(OwnStyle()) | (value & WS_VISIBLE);
    if (index == GWL_EXSTYLE && Display().windowed) value = (value & ~static_cast<uint32_t>(WS_EX_TOPMOST)) | kWindowedExStyle;
  }
  if (index == kGwlWndProc) {
    std::lock_guard<std::mutex> lock(g_lock);
    uint32_t& p = g_procs[W(a[0])];
    const uint32_t old = p;
    p = a[2];
    return old;
  }
  if (index == kGwlUserData)
    return static_cast<uint32_t>(SetWindowLongPtrA(W(a[0]), index, static_cast<LONG_PTR>(static_cast<int32_t>(a[2]))));
  if (index == kGwlHwndParent)
    return static_cast<uint32_t>(SetWindowLongPtrA(W(a[0]), index, reinterpret_cast<LONG_PTR>(W(a[2]))));
  return static_cast<uint32_t>(SetWindowLongA(W(a[0]), index, static_cast<LONG>(value)));
}
HLE_IMPORT(USER32, GetWindowLongA, 2) {
  const int index = static_cast<int>(a[1]);
  if (index == kGwlWndProc) return ProcOf(W(a[0]));
  if (index == kGwlHInstance) return Image().base;
  if (index == kGwlUserData || index == kGwlHwndParent)
    return static_cast<uint32_t>(GetWindowLongPtrA(W(a[0]), index));
  return static_cast<uint32_t>(GetWindowLongA(W(a[0]), index));
}

// --- messages ------------------------------------------------------------------
HLE_IMPORT(USER32, GetMessageA, 4) {
  MSG m;
  const BOOL r = GetMessageA(&m, W(a[1]), a[2], a[3]);
  if (r != -1) MsgToGuest(m, a[0]);
  return static_cast<uint32_t>(r);
}
HLE_IMPORT(USER32, PeekMessageA, 5) {
  MSG m;
  const BOOL r = PeekMessageA(&m, W(a[1]), a[2], a[3], a[4]);
  if (r) MsgToGuest(m, a[0]);
  return r;
}
HLE_IMPORT(USER32, TranslateMessage, 1) {
  const MSG m = MsgToHost(a[0]);
  return TranslateMessage(&m);
}
HLE_IMPORT(USER32, DispatchMessageA, 1) {
  const MSG m = MsgToHost(a[0]);
  if (m.message == WM_TIMER && !m.hwnd) {
    std::unique_lock<std::mutex> lock(g_lock);
    auto it = g_timerProcs.find(static_cast<uint32_t>(m.wParam));
    if (it != g_timerProcs.end()) {
      const uint32_t tp = it->second;
      lock.unlock();
      return CallGuest(tp, {0, WM_TIMER, static_cast<uint32_t>(m.wParam), m.time});
    }
  }
  return static_cast<uint32_t>(DispatchMessageA(&m));
}
HLE_IMPORT(USER32, TranslateAcceleratorA, 3) {
  MSG m = MsgToHost(a[2]);
  return static_cast<uint32_t>(TranslateAcceleratorA(W(a[0]), H<HACCEL>(a[1]), &m));
}
HLE_IMPORT(USER32, PostMessageA, 4) {
  return PostMessageA(W(a[0]), a[1], a[2], static_cast<LPARAM>(static_cast<int32_t>(a[3])));
}
HLE_IMPORT(USER32, PostThreadMessageA, 4) {
  return PostThreadMessageA(a[0], a[1], a[2], static_cast<LPARAM>(static_cast<int32_t>(a[3])));
}
HLE_IMPORT(USER32, PostQuitMessage, 1) {
  PostQuitMessage(static_cast<int>(a[0]));
  return 0;
}
HLE_IMPORT(USER32, SendMessageA, 4) {
  const HWND h = W(a[0]);
  const UINT m = a[1];
  if (m == WM_SETTEXT && Frozen(h)) return 1;
  // To one of the game's own windows: straight to its procedure, so pointer
  // arguments stay guest pointers.
  if (const uint32_t proc = ProcOf(h); proc && GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId())
    return CallGuest(proc, {a[0], m, a[2], a[3]});
  LPARAM l = static_cast<LPARAM>(static_cast<int32_t>(a[3]));
  if ((m == WM_SETTEXT || m == WM_GETTEXT) && a[3]) l = reinterpret_cast<LPARAM>(T3R_PTR(a[3]));
  return static_cast<uint32_t>(SendMessageA(h, m, a[2], l));
}
HLE_IMPORT(USER32, SendMessageTimeoutA, 7) {
  DWORD_PTR result = 0;
  const LRESULT r = SendMessageTimeoutA(W(a[0]), a[1], a[2], static_cast<LPARAM>(static_cast<int32_t>(a[3])), a[4],
                                        a[5], &result);
  if (a[6]) W32(a[6], static_cast<uint32_t>(result));
  return static_cast<uint32_t>(r);
}
HLE_IMPORT(USER32, RegisterWindowMessageA, 1) { return RegisterWindowMessageA(a.str(0)); }
HLE_IMPORT(USER32, GetMessageTime, 0) { return static_cast<uint32_t>(GetMessageTime()); }
HLE_IMPORT(USER32, SetTimer, 4) {
  const UINT_PTR id = SetTimer(W(a[0]), a[1], a[2], nullptr);
  std::lock_guard<std::mutex> lock(g_lock);
  if (id) g_timers.emplace(W(a[0]), a[0] ? a[1] : id);
  if (a[3])
    g_timerProcs[a[0] ? (uint64_t{a[0]} << 32 | a[1]) : static_cast<uint32_t>(id)] = a[3];
  return static_cast<uint32_t>(id);
}
HLE_IMPORT(USER32, KillTimer, 2) {
  {
    std::lock_guard<std::mutex> lock(g_lock);
    g_timerProcs.erase(a[0] ? (uint64_t{a[0]} << 32 | a[1]) : a[1]);
    g_timers.erase({W(a[0]), a[1]});
  }
  return KillTimer(W(a[0]), a[1]);
}

// --- window state ----------------------------------------------------------------
HLE_IMPORT(USER32, ShowWindow, 2) {
  const HWND h = W(a[0]);
  const int cmd = static_cast<int>(a[1]);
  // Neither hidden nor minimised on the way out of a restarting run.
  if (h && (h == g_kept || (!GetParent(h) && t3r_restart_pending())) &&
      (cmd == SW_HIDE || cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_FORCEMINIMIZE))
    return IsWindowVisible(h);
  return ShowWindow(h, cmd);
}
HLE_IMPORT(USER32, UpdateWindow, 1) { return UpdateWindow(W(a[0])); }
HLE_IMPORT(USER32, EnableWindow, 2) { return EnableWindow(W(a[0]), a[1]); }
HLE_IMPORT(USER32, IsWindowEnabled, 1) { return IsWindowEnabled(W(a[0])); }
HLE_IMPORT(USER32, IsWindow, 1) { return IsWindow(W(a[0])); }
HLE_IMPORT(USER32, IsIconic, 1) { return IsIconic(W(a[0])); }
HLE_IMPORT(USER32, IsZoomed, 1) { return IsZoomed(W(a[0])); }
HLE_IMPORT(USER32, SetWindowTextA, 2) {
  if (Frozen(W(a[0]))) return 1;
  return SetWindowTextA(W(a[0]), a.str(1));
}
// Borderless or windowed, the game window stays where the host put it: a
// window offset or sized otherwise makes the image and the cursor disagree.
HLE_IMPORT(USER32, SetWindowPos, 7) {
  const HWND h = W(a[0]);
  if (Frozen(h)) return 1;
  HWND after = W(a[1]);
  int x = static_cast<int>(a[2]), y = static_cast<int>(a[3]), w = static_cast<int>(a[4]), ht = static_cast<int>(a[5]);
  UINT flags = a[6];
  if (h && h == g_gameWnd && OwnWindow() && (flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
    const RECT t = TargetRect(h);
    if (Display().windowed && after == HWND_TOPMOST) after = HWND_NOTOPMOST;
    x = t.left, y = t.top, w = t.right - t.left, ht = t.bottom - t.top;
    flags &= ~static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE);
  } else if (h && h == g_gameWnd && g_leftWindow && (flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
    const RECT m = MonitorOf(h).rcMonitor;
    x = m.left, y = m.top, w = m.right - m.left, ht = m.bottom - m.top;
    flags &= ~static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE);
  }
  return SetWindowPos(h, after, x, y, w, ht, flags);
}
HLE_IMPORT(USER32, MoveWindow, 6) {
  const HWND h = W(a[0]);
  if (Frozen(h)) return 1;
  int x = static_cast<int>(a[1]), y = static_cast<int>(a[2]), w = static_cast<int>(a[3]), ht = static_cast<int>(a[4]);
  if (h && h == g_gameWnd && OwnWindow()) {
    const RECT t = TargetRect(h);
    x = t.left, y = t.top, w = t.right - t.left, ht = t.bottom - t.top;
  } else if (h && h == g_gameWnd && g_leftWindow) {
    const RECT m = MonitorOf(h).rcMonitor;
    x = m.left, y = m.top, w = m.right - m.left, ht = m.bottom - m.top;
  }
  return MoveWindow(h, x, y, w, ht, a[5]);
}
HLE_IMPORT(USER32, GetWindowRect, 2) { return GetWindowRect(W(a[0]), P<RECT>(a[1])); }
HLE_IMPORT(USER32, GetClientRect, 2) { return GetClientRect(W(a[0]), P<RECT>(a[1])); }
HLE_IMPORT(USER32, AdjustWindowRect, 3) { return AdjustWindowRect(P<RECT>(a[0]), a[1], a[2]); }
HLE_IMPORT(USER32, ClientToScreen, 2) { return ClientToScreen(W(a[0]), P<POINT>(a[1])); }
HLE_IMPORT(USER32, ScreenToClient, 2) { return ScreenToClient(W(a[0]), P<POINT>(a[1])); }
HLE_IMPORT(USER32, MapWindowPoints, 4) {
  return static_cast<uint32_t>(MapWindowPoints(W(a[0]), W(a[1]), P<POINT>(a[2]), a[3]));
}
HLE_IMPORT(USER32, InvalidateRect, 3) { return InvalidateRect(W(a[0]), P<RECT>(a[1]), a[2]); }
HLE_IMPORT(USER32, ValidateRect, 2) { return ValidateRect(W(a[0]), P<RECT>(a[1])); }
HLE_IMPORT(USER32, GetUpdateRect, 3) { return GetUpdateRect(W(a[0]), P<RECT>(a[1]), a[2]); }
HLE_IMPORT(USER32, SetMenu, 2) { return SetMenu(W(a[0]), H<HMENU>(a[1])); }
HLE_IMPORT(USER32, SetParent, 2) { return G(SetParent(W(a[0]), W(a[1]))); }
HLE_IMPORT(USER32, GetForegroundWindow, 0) { return G(GetForegroundWindow()); }
HLE_IMPORT(USER32, SetForegroundWindow, 1) { return SetForegroundWindow(W(a[0])); }
HLE_IMPORT(USER32, GetActiveWindow, 0) { return G(GetActiveWindow()); }
HLE_IMPORT(USER32, SetActiveWindow, 1) { return G(SetActiveWindow(W(a[0]))); }
HLE_IMPORT(USER32, GetFocus, 0) { return G(GetFocus()); }
HLE_IMPORT(USER32, SetFocus, 1) { return G(SetFocus(W(a[0]))); }
HLE_IMPORT(USER32, GetDesktopWindow, 0) { return G(GetDesktopWindow()); }
HLE_IMPORT(USER32, FindWindowA, 2) { return G(FindWindowA(a.str(0), a.str(1))); }
HLE_IMPORT(USER32, FindWindowExA, 4) { return G(FindWindowExA(W(a[0]), W(a[1]), ClassArg(a[2]), a.str(3))); }
HLE_IMPORT(USER32, GetWindowThreadProcessId, 2) { return GetWindowThreadProcessId(W(a[0]), P<DWORD>(a[1])); }
HLE_IMPORT(USER32, EnumChildWindows, 3) {
  struct Ctx2 {
    uint32_t proc, param;
  } e{a[1], a[2]};
  return EnumChildWindows(
      W(a[0]),
      [](HWND h, LPARAM p) -> BOOL {
        const auto* e = reinterpret_cast<const Ctx2*>(p);
        return CallGuest(e->proc, {G(h), e->param}) != 0;
      },
      reinterpret_cast<LPARAM>(&e));
}
HLE_IMPORT(USER32, GetPropA, 2) { return G(GetPropA(W(a[0]), ClassArg(a[1]))); }
HLE_IMPORT(USER32, RemovePropA, 2) { return G(RemovePropA(W(a[0]), ClassArg(a[1]))); }

// --- input and cursor ------------------------------------------------------------
HLE_IMPORT(USER32, ShowCursor, 1) { return static_cast<uint32_t>(ShowCursor(a[0])); }
HLE_IMPORT(USER32, SetCursor, 1) { return G(SetCursor(H<HCURSOR>(a[0]))); }
HLE_IMPORT(USER32, GetCursorPos, 1) { return GetCursorPos(P<POINT>(a[0])); }
HLE_IMPORT(USER32, ClipCursor, 1) { return ClipCursor(P<RECT>(a[0])); }
HLE_IMPORT(USER32, SetCapture, 1) { return G(SetCapture(W(a[0]))); }
HLE_IMPORT(USER32, ReleaseCapture, 0) { return ReleaseCapture(); }
HLE_IMPORT(USER32, GetKeyState, 1) { return static_cast<uint32_t>(static_cast<int32_t>(GetKeyState(static_cast<int>(a[0])))); }
HLE_IMPORT(USER32, SetKeyboardState, 1) { return SetKeyboardState(P<BYTE>(a[0])); }
HLE_IMPORT(USER32, GetDoubleClickTime, 0) { return GetDoubleClickTime(); }

// --- system ----------------------------------------------------------------------
HLE_IMPORT(USER32, GetSystemMetrics, 1) { return static_cast<uint32_t>(GetSystemMetrics(static_cast<int>(a[0]))); }
HLE_IMPORT(USER32, GetSysColor, 1) { return GetSysColor(static_cast<int>(a[0])); }
HLE_IMPORT(USER32, GetMonitorInfoA, 2) { return GetMonitorInfoA(H<HMONITOR>(a[0]), P<MONITORINFO>(a[1])); }
HLE_IMPORT(USER32, EnumDisplaySettingsA, 3) { return EnumDisplaySettingsA(a.str(0), a[1], P<DEVMODEA>(a[2])); }
HLE_IMPORT(USER32, ChangeDisplaySettingsExA, 5) {
  if (t3r_restart_pending() || g_kept) return DISP_CHANGE_SUCCESSFUL;  // the next run keeps the mode
  if (OwnWindow()) return DISP_CHANGE_SUCCESSFUL;                     // a window keeps the desktop's
  return static_cast<uint32_t>(ChangeDisplaySettingsExA(a.str(0), P<DEVMODEA>(a[1]), nullptr, a[3], nullptr));
}
HLE_IMPORT(USER32, MessageBoxA, 4) {
  T3R_LOG("MessageBoxA(\"%s\", \"%s\")", a.str(2) ? a.str(2) : "", a.str(1) ? a.str(1) : "");
  return static_cast<uint32_t>(MessageBoxA(W(a[0]), a.str(1), a.str(2), a[3]));
}
HLE_CDECL(USER32, wsprintfA) {
  const std::string s = Format(a.str(1), a.esp + 12);
  std::memcpy(T3R_PTR(a[0]), s.c_str(), std::min<size_t>(s.size() + 1, 1024));
  W8(a[0] + 1023, 0);
  return static_cast<uint32_t>(std::min<size_t>(s.size(), 1023));
}

// --- clipboard: data from guest memory is copied to a host global --------------
HLE_IMPORT(USER32, OpenClipboard, 1) { return OpenClipboard(W(a[0])); }
HLE_IMPORT(USER32, EmptyClipboard, 0) { return EmptyClipboard(); }
HLE_IMPORT(USER32, CloseClipboard, 0) { return CloseClipboard(); }
HLE_IMPORT(USER32, SetClipboardData, 2) {
  const uint32_t size = HeapSize(ProcessHeap(), a[1]);
  if (size == UINT32_MAX) return 0;
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size);
  std::memcpy(GlobalLock(g), T3R_PTR(a[1]), size);
  GlobalUnlock(g);
  return SetClipboardData(a[0], g) ? a[1] : 0;
}

// --- resources -------------------------------------------------------------------
HLE_IMPORT(USER32, LoadIconA, 2) {
  if (Inst(a[0]) == Self() && a[0]) {
    if (HANDLE h = LoadGuestIcon(a[1], true, 0, 0, LR_DEFAULTSIZE)) return G(h);
  }
  return G(LoadIconA(a[0] ? Self() : nullptr, ClassArg(a[1])));
}
HLE_IMPORT(USER32, LoadCursorA, 2) {
  if (Inst(a[0]) == Self() && a[0]) {
    if (HANDLE h = LoadGuestIcon(a[1], false, 0, 0, LR_DEFAULTSIZE)) return G(h);
  }
  return G(LoadCursorA(a[0] ? Self() : nullptr, ClassArg(a[1])));
}
HLE_IMPORT(USER32, LoadImageA, 6) {
  const UINT type = a[2], flags = a[5];
  if (flags & LR_LOADFROMFILE)
    return G(LoadImageA(nullptr, a.str(1), type, static_cast<int>(a[3]), static_cast<int>(a[4]), flags));
  if (a[0] && Inst(a[0]) == Self()) {
    if (type == IMAGE_ICON || type == IMAGE_CURSOR)
      return G(LoadGuestIcon(a[1], type == IMAGE_ICON, static_cast<int>(a[3]), static_cast<int>(a[4]), flags));
    uint32_t data, size;
    if (type == IMAGE_BITMAP && FindResource(2, a[1], &data, &size)) {
      const auto* bi = P<BITMAPINFO>(data);
      const uint32_t colors = bi->bmiHeader.biClrUsed ? bi->bmiHeader.biClrUsed
                              : bi->bmiHeader.biBitCount <= 8 ? 1u << bi->bmiHeader.biBitCount
                                                              : 0u;
      const BYTE* bits = P<BYTE>(data) + bi->bmiHeader.biSize + colors * 4;
      HDC dc = GetDC(nullptr);
      HBITMAP bm = CreateDIBitmap(dc, &bi->bmiHeader, CBM_INIT, bits, bi, DIB_RGB_COLORS);
      ReleaseDC(nullptr, dc);
      return G(bm);
    }
    T3R_LOG("LoadImageA: resource %08X (type %u) not found", a[1], type);
    return 0;
  }
  return G(LoadImageA(nullptr, ClassArg(a[1]), type, static_cast<int>(a[3]), static_cast<int>(a[4]), flags));
}

// --- dialogs ---------------------------------------------------------------------
HLE_IMPORT(USER32, DialogBoxParamA, 5) { return Dialog(a[0], a[1], false, a[2], a[3], a[4], true); }
HLE_IMPORT(USER32, DialogBoxIndirectParamA, 5) { return Dialog(a[0], a[1], true, a[2], a[3], a[4], true); }
HLE_IMPORT(USER32, CreateDialogParamA, 5) { return Dialog(a[0], a[1], false, a[2], a[3], a[4], false); }
HLE_IMPORT(USER32, EndDialog, 2) { return EndDialog(W(a[0]), static_cast<INT_PTR>(static_cast<int32_t>(a[1]))); }
HLE_IMPORT(USER32, GetDlgItem, 2) { return G(GetDlgItem(W(a[0]), static_cast<int>(a[1]))); }
HLE_IMPORT(USER32, SetDlgItemTextA, 3) { return SetDlgItemTextA(W(a[0]), static_cast<int>(a[1]), a.str(2)); }
HLE_IMPORT(USER32, GetScrollRange, 4) {
  return GetScrollRange(W(a[0]), static_cast<int>(a[1]), P<int>(a[2]), P<int>(a[3]));
}
HLE_IMPORT(USER32, GetScrollPos, 2) { return static_cast<uint32_t>(GetScrollPos(W(a[0]), static_cast<int>(a[1]))); }
HLE_IMPORT(USER32, SetScrollPos, 4) {
  return static_cast<uint32_t>(SetScrollPos(W(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), a[3]));
}

// --- painting ----------------------------------------------------------------------
HLE_IMPORT(USER32, GetDC, 1) { return G(GetDC(W(a[0]))); }
HLE_IMPORT(USER32, ReleaseDC, 2) { return static_cast<uint32_t>(ReleaseDC(W(a[0]), H<HDC>(a[1]))); }
HLE_IMPORT(USER32, BeginPaint, 2) {
  // PAINTSTRUCT: 64 bytes in the guest; the host's is kept for EndPaint.
  static thread_local std::unordered_map<HWND, PAINTSTRUCT> paints;
  PAINTSTRUCT& ps = paints[W(a[0])];
  HDC dc = BeginPaint(W(a[0]), &ps);
  const uint32_t g = a[1];
  W32(g, G(dc));
  W32(g + 4, ps.fErase);
  std::memcpy(T3R_PTR(g + 8), &ps.rcPaint, 16);
  W32(g + 24, ps.fRestore);
  W32(g + 28, ps.fIncUpdate);
  return G(dc);
}
HLE_IMPORT(USER32, EndPaint, 2) {
  PAINTSTRUCT ps{};
  ps.hdc = H<HDC>(R32(a[1]));
  ps.fErase = R32(a[1] + 4);
  std::memcpy(&ps.rcPaint, T3R_PTR(a[1] + 8), 16);
  return EndPaint(W(a[0]), &ps);
}
HLE_IMPORT(USER32, FillRect, 3) { return static_cast<uint32_t>(FillRect(H<HDC>(a[0]), P<RECT>(a[1]), H<HBRUSH>(a[2]))); }
HLE_IMPORT(USER32, DrawFocusRect, 2) { return DrawFocusRect(H<HDC>(a[0]), P<RECT>(a[1])); }
HLE_IMPORT(USER32, DrawTextExA, 6) {
  DRAWTEXTPARAMS dtp{}, *pp = nullptr;
  if (a[5]) {
    std::memcpy(&dtp, T3R_PTR(a[5]), sizeof dtp);
    pp = &dtp;
  }
  const int r = DrawTextExA(H<HDC>(a[0]), P<char>(a[1]), static_cast<int>(a[2]), P<RECT>(a[3]), a[4], pp);
  if (a[5]) std::memcpy(T3R_PTR(a[5]), &dtp, sizeof dtp);
  return static_cast<uint32_t>(r);
}

}  // namespace t3r::hle
