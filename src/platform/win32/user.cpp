// USER32, GDI32 and small pieces of other DLLs for the compatibility layer
// (windows.h in this folder).
//
// Windows: there is one screen, the platform's window (SetScreenSize). Every
// window is a record here; a top-level window covers the screen whatever
// size it asks for, since the game draws fullscreen. Messages go through
// per-thread queues as in Windows: posted ones are queued, sent ones run on
// the window's thread (directly when it is the sender's). Input from the
// platform (PostKey etc.) is posted to the game's window and kept as key
// and button state for GetKeyState and GetAsyncKeyState. GDI draws nothing.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "platform/win32/platform.h"

namespace {

std::recursive_mutex g_lock;  // windows, classes and queues
std::condition_variable_any g_wake;

struct Class {
  WNDPROC proc = nullptr;
  UINT style = 0;
  HCURSOR cursor = nullptr;
  HINSTANCE inst = nullptr;
};
std::map<std::string, Class> g_classes;  // lower-case name, or "#atom"

struct Window {
  HWND h = nullptr;
  std::string cls, text;
  WNDPROC proc = nullptr;
  LONG style = 0, exStyle = 0;
  RECT rect{};
  HWND parent = nullptr;
  LONG_PTR userData = 0, id = 0;
  HINSTANCE inst = nullptr;
  bool visible = false, enabled = true, destroyed = false, minimized = false;
  bool dirty = false;  // invalidated: WM_PAINT due until BeginPaint or ValidateRect
  DWORD thread = 0;
  std::map<std::string, HANDLE> props;
};
std::unordered_map<uintptr_t, std::shared_ptr<Window>> g_windows;
uintptr_t g_nextWindow = 0x10020;
constexpr uintptr_t kDesktop = 0x10010;
HWND g_main = nullptr, g_focus = nullptr, g_active = nullptr, g_capture = nullptr;
bool g_appActive = true;

int g_screenW = 1280, g_screenH = 720;
int g_desktopW = 0, g_desktopH = 0;  // the monitor's size (0: the screen's)
bool g_platformText = false;

struct Timer {
  HWND h;
  UINT_PTR id;
  UINT ms;
  TIMERPROC proc;
  std::chrono::steady_clock::time_point next;
  DWORD thread;
};
std::vector<Timer> g_timers;

// A message sent to another thread's window: run by that thread, which then
// sets done.
struct Sent {
  MSG msg;
  LRESULT result = 0;
  bool done = false;
};
struct Queue {
  std::deque<MSG> posted;
  std::deque<std::shared_ptr<Sent>> sent;
  bool quit = false;
  int quitCode = 0;
};
std::unordered_map<DWORD, Queue> g_queues;
thread_local LONG t_messageTime = 0;

uint8_t g_keys[256];  // bit 7: down, bit 0: toggled
POINT g_cursor{};
// Whether the cursor has been put anywhere yet (a pointer event or
// SetCursorPos). Until then it sits in the middle of the screen: at (0,0) the
// main menu's hit test lands on the menu screen itself, which then draws in
// its highlight colour, a white sheet over everything.
bool g_cursorPlaced = false;
int g_cursorCount = 0;
RECT g_clip{};
bool g_clipped = false;

std::shared_ptr<Window> Find(HWND h) {
  auto it = g_windows.find(reinterpret_cast<uintptr_t>(h));
  return it == g_windows.end() || it->second->destroyed ? nullptr : it->second;
}

std::string Lower(const char* s) {
  std::string r(s ? s : "");
  for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return r;
}
std::string ClassKey(LPCSTR name) {
  if (IS_INTRESOURCE(name)) return "#" + std::to_string(reinterpret_cast<uintptr_t>(name));
  return Lower(name);
}

DWORD Now() { return GetTickCount(); }

LRESULT CallProc(const std::shared_ptr<Window>& w, UINT m, WPARAM wp, LPARAM lp) {
  WNDPROC proc = w->proc;
  return proc ? proc(w->h, m, wp, lp) : DefWindowProcA(w->h, m, wp, lp);
}

// Runs the messages other threads sent to this one.
void RunSent(DWORD self) {
  for (;;) {
    std::shared_ptr<Sent> s;
    {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      auto& q = g_queues[self].sent;
      if (q.empty()) return;
      s = q.front();
      q.pop_front();
    }
    auto w = Find(s->msg.hwnd);
    const LRESULT r = w ? CallProc(w, s->msg.message, s->msg.wParam, s->msg.lParam) : 0;
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    s->result = r;
    s->done = true;
    g_wake.notify_all();
  }
}

bool InFilter(const MSG& m, HWND h, UINT min, UINT max) {
  if (h && m.hwnd != h) return false;
  if (min == 0 && max == 0) return true;
  return m.message >= min && m.message <= max;
}

// A window of this thread waits for WM_PAINT. Under g_lock.
bool NeedsPaint(DWORD thread) {
  for (auto& [k, w] : g_windows)
    if (!w->destroyed && w->dirty && w->visible && w->thread == thread) return true;
  return false;
}

// Takes (or looks at) the next message for this thread; false if none.
bool NextMessage(LPMSG out, HWND h, UINT min, UINT max, bool remove) {
  const DWORD self = GetCurrentThreadId();
  RunSent(self);
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  Queue& q = g_queues[self];
  for (auto it = q.posted.begin(); it != q.posted.end(); ++it) {
    if (!InFilter(*it, h, min, max)) continue;
    *out = *it;
    if (remove) q.posted.erase(it);
    return true;
  }
  if (q.quit && (!min || (WM_QUIT >= min && WM_QUIT <= max))) {
    *out = MSG{nullptr, WM_QUIT, static_cast<WPARAM>(q.quitCode), 0, Now(), g_cursor};
    if (remove) q.quit = false;
    return true;
  }
  // WM_PAINT for a window that needs it (left queued until it is painted).
  for (auto& [k, w] : g_windows) {
    if (w->destroyed || !w->dirty || !w->visible || w->thread != self) continue;
    MSG m{w->h, WM_PAINT, 0, 0, Now(), g_cursor};
    if (!InFilter(m, h, min, max)) continue;
    *out = m;
    return true;
  }
  // Timers that are due.
  const auto now = std::chrono::steady_clock::now();
  for (Timer& t : g_timers) {
    if (t.thread != self || now < t.next) continue;
    MSG m{t.h, WM_TIMER, t.id, reinterpret_cast<LPARAM>(t.proc), Now(), g_cursor};
    if (!InFilter(m, h, min, max)) continue;
    if (remove) t.next = now + std::chrono::milliseconds(std::max<UINT>(t.ms, 1));
    *out = m;
    return true;
  }
  return false;
}

void Post(DWORD thread, const MSG& m) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  g_queues[thread].posted.push_back(m);
  g_wake.notify_all();
}

BOOL PostTo(HWND h, UINT m, WPARAM w, LPARAM l) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto win = Find(h);
  if (!win) return FALSE;
  Post(win->thread, MSG{h, m, w, l, Now(), g_cursor});
  return TRUE;
}

void SendPosChanged(const std::shared_ptr<Window>& w, UINT flags) {
  WINDOWPOS p{w->h, nullptr, w->rect.left, w->rect.top, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top,
              flags};
  CallProc(w, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&p));
  if (!(flags & SWP_NOSIZE))
    CallProc(w, WM_SIZE, SIZE_RESTORED, MAKELPARAM(w->rect.right - w->rect.left, w->rect.bottom - w->rect.top));
  if (!(flags & SWP_NOMOVE)) CallProc(w, WM_MOVE, 0, MAKELPARAM(w->rect.left, w->rect.top));
}

// A top-level window covers the screen.
RECT ScreenRect() { return RECT{0, 0, g_screenW, g_screenH}; }
bool TopLevel(const Window& w) { return !(w.style & WS_CHILD); }

void Activate(const std::shared_ptr<Window>& w, bool active) {
  CallProc(w, WM_ACTIVATEAPP, active, 0);
  CallProc(w, WM_NCACTIVATE, active, 0);
  CallProc(w, WM_ACTIVATE, active ? WA_ACTIVE : WA_INACTIVE, 0);
  if (active) {
    g_focus = w->h;
    CallProc(w, WM_SETFOCUS, 0, 0);
  } else {
    CallProc(w, WM_KILLFOCUS, 0, 0);
  }
}

// --- "DLLs" linked in ----------------------------------------------------------------------------
// Function-local, so registering from another file's static initialiser works.
struct Procs {
  std::mutex lock;
  std::map<std::string, std::map<std::string, void*>> byDll;  // dll -> name -> function
  std::map<uintptr_t, std::string> modules;                    // fake module handle -> dll
};
Procs& TheProcs() {
  static Procs p;
  return p;
}
std::string DllName(const std::string& path) {
  std::string n = Lower(path.c_str());
  const size_t slash = n.find_last_of("\\/");
  if (slash != std::string::npos) n = n.substr(slash + 1);
  if (n.find('.') == std::string::npos) n += ".dll";
  return n;
}

}  // namespace

namespace {
uint8_t ScanOf(UINT vk);
// DirectInput's key code: the scan code, +0x80 for the extended keys.
int DikOf(int vk) {
  switch (vk) {
    case VK_RCONTROL: return 0x9D;
    case VK_RMENU: return 0xB8;
    case VK_DIVIDE: return 0xB5;
    case VK_HOME: return 0xC7;
    case VK_UP: return 0xC8;
    case VK_PRIOR: return 0xC9;
    case VK_LEFT: return 0xCB;
    case VK_RIGHT: return 0xCD;
    case VK_END: return 0xCF;
    case VK_DOWN: return 0xD0;
    case VK_NEXT: return 0xD1;
    case VK_INSERT: return 0xD2;
    case VK_DELETE: return 0xD3;
    case VK_LWIN: return 0xDB;
    default: return ScanOf(static_cast<UINT>(vk));
  }
}
}  // namespace

// --- the platform's side -------------------------------------------------------------------------
namespace t3r::win32 {

Desktop g_desktop;

void SetDesktopSize(int width, int height) {
  g_desktopW = width;
  g_desktopH = height;
}
bool PointerClipped() { return g_clipped; }
void SetPlatformText(bool on) { g_platformText = on; }

void SetScreenSize(int width, int height) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  g_screenW = width;
  g_screenH = height;
  if (!g_cursorPlaced) g_cursor = {width / 2, height / 2};
  for (auto& [k, w] : g_windows)
    if (!w->destroyed && TopLevel(*w)) {
      w->rect = ScreenRect();
      w->dirty = true;
    }
  g_wake.notify_all();
}
void ScreenSize(int* width, int* height) {
  *width = g_screenW;
  *height = g_screenH;
}
HWND MainWindow() { return g_main; }
namespace {
std::atomic<void*> g_nativeWindow{nullptr};
}
std::mutex g_drawingLock;
std::condition_variable g_drawingChanged;
void* g_drawingTo = nullptr;  // the window the renderer has (under g_drawingLock)

void SetNativeWindow(void* window) {
  std::unique_lock<std::mutex> lock(g_drawingLock);
  const void* old = g_nativeWindow.exchange(window);
  g_drawingChanged.notify_all();
  if (window || !old) return;
  g_drawingChanged.wait_for(lock, std::chrono::seconds(1), [&] { return g_drawingTo != old; });
}
void* NativeWindow() { return g_nativeWindow; }
void* WaitNativeWindow() {
  std::unique_lock<std::mutex> lock(g_drawingLock);
  g_drawingChanged.wait(lock, [] { return g_nativeWindow.load() != nullptr; });
  return g_nativeWindow;
}
void DrawingTo(void* window) {
  {
    std::lock_guard<std::mutex> lock(g_drawingLock);
    g_drawingTo = window;
  }
  g_drawingChanged.notify_all();
}

namespace {
void PostInput(UINT m, WPARAM w, LPARAM l) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  HWND h = g_focus ? g_focus : g_main;
  if (!h) return;
  PostTo(h, m, w, l);
}
WPARAM MouseKeys() {
  WPARAM k = 0;
  if (g_keys[VK_LBUTTON] & 0x80) k |= MK_LBUTTON;
  if (g_keys[VK_RBUTTON] & 0x80) k |= MK_RBUTTON;
  if (g_keys[VK_MBUTTON] & 0x80) k |= MK_MBUTTON;
  if (g_keys[VK_SHIFT] & 0x80) k |= MK_SHIFT;
  if (g_keys[VK_CONTROL] & 0x80) k |= MK_CONTROL;
  return k;
}
}  // namespace

void PostKey(int vk, bool down) {
  vk &= 0xFF;
  const bool was = g_keys[vk] & 0x80;
  if (down) {
    if (!was) g_keys[vk] ^= 1;
    g_keys[vk] |= 0x80;
  } else {
    g_keys[vk] &= ~0x80;
  }
  for (int side : {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU})
    if (vk == side) {
      const int generic = side <= VK_RSHIFT ? VK_SHIFT : side <= VK_RCONTROL ? VK_CONTROL : VK_MENU;
      g_keys[generic] = (g_keys[side - (side & 1)] | g_keys[side | 1]) & 0x80;
    }
  const UINT scan = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
  if (down != was) {
    // DirectInput sees changes only (no auto-repeat); the generic modifiers as their left keys.
    const int k = vk == VK_SHIFT ? VK_LSHIFT : vk == VK_CONTROL ? VK_LCONTROL : vk == VK_MENU ? VK_LMENU : vk;
    DirectInputKey(DikOf(k), down);
  }
  LPARAM l = 1 | static_cast<LPARAM>(scan) << 16;
  if (was) l |= 1 << 30;
  if (!down) l |= static_cast<LPARAM>(3u) << 30;
  const bool alt = (g_keys[VK_MENU] & 0x80) && vk != VK_MENU;
  PostInput(down ? (alt ? WM_SYSKEYDOWN : WM_KEYDOWN) : (alt ? WM_SYSKEYUP : WM_KEYUP), static_cast<WPARAM>(vk), l);
}
void PostChar(unsigned ch) { PostInput(WM_CHAR, ch, 1); }
void PostPointer(int x, int y) {
  if (g_clipped) {
    x = std::clamp<int>(x, g_clip.left, g_clip.right - 1);
    y = std::clamp<int>(y, g_clip.top, g_clip.bottom - 1);
  }
  g_cursor = {x, y};
  g_cursorPlaced = true;
  PostInput(WM_MOUSEMOVE, MouseKeys(), MAKELPARAM(x, y));
}
void PostMouseButton(int button, bool down) {
  static const int vk[3] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON};
  static const UINT msg[3][2] = {{WM_LBUTTONUP, WM_LBUTTONDOWN}, {WM_RBUTTONUP, WM_RBUTTONDOWN},
                                 {WM_MBUTTONUP, WM_MBUTTONDOWN}};
  if (button < 0 || button > 2) return;
  if (down) g_keys[vk[button]] |= 0x80;
  else g_keys[vk[button]] &= ~0x80;
  DirectInputButton(button, down);
  PostInput(msg[button][down], MouseKeys(), MAKELPARAM(g_cursor.x, g_cursor.y));
}
void PostMouseMotion(int dx, int dy) { DirectInputMouse(dx, dy, 0); }
std::atomic<OverlaySource> g_overlay{nullptr};
void SetOverlaySource(OverlaySource source) { g_overlay = source; }
size_t Overlay(OverlayVertex* out, size_t max) {
  const OverlaySource source = g_overlay;
  return source ? source(out, max) : 0;
}
void PostWheel(int delta) {
  DirectInputMouse(0, 0, delta);
  PostInput(WM_MOUSEWHEEL, MAKEWPARAM(MouseKeys(), delta), MAKELPARAM(g_cursor.x, g_cursor.y));
}
void PostActivate(bool active) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  g_appActive = active;
  if (!g_main) return;
  if (active && !g_focus) g_focus = g_main;
  PostTo(g_main, WM_ACTIVATEAPP, active, 0);
  PostTo(g_main, WM_ACTIVATE, active ? WA_ACTIVE : WA_INACTIVE, 0);
  PostTo(g_main, active ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0);
}
void PostClose() {
  if (g_main) PostTo(g_main, WM_CLOSE, 0, 0);
}

void RegisterProc(const char* dll, const char* name, void* fn) {
  Procs& p = TheProcs();
  std::lock_guard<std::mutex> lock(p.lock);
  p.byDll[DllName(dll)][name] = fn;
}

}  // namespace t3r::win32

// --- classes and windows ---------------------------------------------------------------------
ATOM RegisterClassExA(const WNDCLASSEXA* wc) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  const std::string key = ClassKey(wc->lpszClassName);
  if (g_classes.count(key)) {
    SetLastError(ERROR_CLASS_ALREADY_EXISTS);
    return 0;
  }
  g_classes[key] = Class{wc->lpfnWndProc, wc->style, wc->hCursor, wc->hInstance};
  static ATOM next = 0xC100;
  return next++;
}
BOOL GetClassInfoExA(HINSTANCE, LPCSTR name, LPWNDCLASSEXA out) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto it = g_classes.find(ClassKey(name));
  if (it == g_classes.end()) return FALSE;
  std::memset(out, 0, sizeof *out);
  out->cbSize = sizeof *out;
  out->lpfnWndProc = it->second.proc;
  out->style = it->second.style;
  out->hCursor = it->second.cursor;
  out->hInstance = it->second.inst;
  out->lpszClassName = name;
  return TRUE;
}
int GetClassNameA(HWND h, LPSTR out, int size) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w || size <= 0) return 0;
  return std::snprintf(out, static_cast<size_t>(size), "%s", w->cls.c_str());
}
ULONG_PTR SetClassLongPtrW(HWND, int, LONG_PTR) { return 0; }

HWND CreateWindowExA(DWORD exStyle, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int cx, int cy, HWND parent,
                     HMENU menu, HINSTANCE inst, LPVOID param) {
  auto w = std::make_shared<Window>();
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto it = g_classes.find(ClassKey(cls));
    if (it == g_classes.end()) {
      SetLastError(1407);  // ERROR_CANNOT_FIND_WND_CLASS
      return nullptr;
    }
    w->h = reinterpret_cast<HWND>(g_nextWindow);
    g_nextWindow += 2;
    w->cls = IS_INTRESOURCE(cls) ? ClassKey(cls) : cls;
    w->text = name ? name : "";
    w->proc = it->second.proc;
    w->style = static_cast<LONG>(style);
    w->exStyle = static_cast<LONG>(exStyle);
    w->parent = parent;
    w->inst = inst;
    w->id = reinterpret_cast<LONG_PTR>(menu);
    w->thread = GetCurrentThreadId();
    if (x == CW_USEDEFAULT) x = y = 0;
    if (cx == CW_USEDEFAULT) cx = g_screenW, cy = g_screenH;
    w->rect = TopLevel(*w) ? ScreenRect() : RECT{x, y, x + cx, y + cy};
    g_windows[reinterpret_cast<uintptr_t>(w->h)] = w;
    if (TopLevel(*w) && !g_main) g_main = w->h;
  }
  CREATESTRUCTA cs{param, inst, menu, parent, cy, cx, y, x, static_cast<LONG>(style), name, cls, exStyle};
  MINMAXINFO mmi{};
  mmi.ptMaxSize = mmi.ptMaxTrackSize = {g_screenW, g_screenH};
  CallProc(w, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&mmi));
  if (!CallProc(w, WM_NCCREATE, 0, reinterpret_cast<LPARAM>(&cs))) {
    DestroyWindow(w->h);
    return nullptr;
  }
  RECT client = w->rect;
  CallProc(w, WM_NCCALCSIZE, FALSE, reinterpret_cast<LPARAM>(&client));
  if (CallProc(w, WM_CREATE, 0, reinterpret_cast<LPARAM>(&cs)) == -1) {
    DestroyWindow(w->h);
    return nullptr;
  }
  SendPosChanged(w, SWP_NOZORDER | SWP_NOACTIVATE);
  if (style & WS_VISIBLE) {
    w->style &= ~WS_VISIBLE;
    ShowWindow(w->h, SW_SHOW);
  }
  return w->h;
}

BOOL DestroyWindow(HWND h) {
  std::shared_ptr<Window> w;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(h);
    if (!w) return FALSE;
  }
  // Children first.
  std::vector<HWND> children;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    for (auto& [k, c] : g_windows)
      if (!c->destroyed && c->parent == h) children.push_back(c->h);
  }
  for (HWND c : children) DestroyWindow(c);
  if (w->visible) CallProc(w, WM_SHOWWINDOW, FALSE, 0);
  CallProc(w, WM_DESTROY, 0, 0);
  CallProc(w, WM_NCDESTROY, 0, 0);
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  w->destroyed = true;
  g_timers.erase(std::remove_if(g_timers.begin(), g_timers.end(), [&](const Timer& t) { return t.h == h; }),
                 g_timers.end());
  if (g_main == h) g_main = nullptr;
  if (g_focus == h) g_focus = nullptr;
  if (g_active == h) g_active = nullptr;
  if (g_capture == h) g_capture = nullptr;
  g_windows.erase(reinterpret_cast<uintptr_t>(h));
  return TRUE;
}

LRESULT DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTA*>(l);
      if (cs && cs->lpszName && !IS_INTRESOURCE(cs->lpszName)) {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        if (auto win = Find(h)) win->text = cs->lpszName;
      }
      return TRUE;
    }
    case WM_CLOSE:
      DestroyWindow(h);
      return 0;
    case WM_ERASEBKGND:
    case WM_NCACTIVATE:
      return 1;
    case WM_SETTEXT: {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      if (auto win = Find(h)) win->text = l ? reinterpret_cast<const char*>(l) : "";
      return TRUE;
    }
    case WM_GETTEXT: {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      auto win = Find(h);
      if (!win || !w) return 0;
      return std::snprintf(reinterpret_cast<char*>(l), w, "%s", win->text.c_str());
    }
    case WM_GETTEXTLENGTH: {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      auto win = Find(h);
      return win ? static_cast<LRESULT>(win->text.size()) : 0;
    }
    case WM_NCHITTEST:
      return HTCLIENT;
    case WM_MOUSEACTIVATE:
      return 1;  // MA_ACTIVATE
    case WM_SYSCOMMAND:
      if ((w & 0xFFF0) == SC_CLOSE) PostMessageA(h, WM_CLOSE, 0, 0);
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(h, &ps);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_SETCURSOR:
      return 0;
    default:
      return 0;
  }
}
LRESULT CallWindowProcA(WNDPROC proc, HWND h, UINT m, WPARAM w, LPARAM l) {
  return proc ? proc(h, m, w, l) : DefWindowProcA(h, m, w, l);
}
LRESULT DefMDIChildProcA(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

LONG_PTR SetWindowLongPtrA(HWND h, int index, LONG_PTR value) {
  std::shared_ptr<Window> w;
  LONG_PTR old = 0;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(h);
    if (!w) return 0;
    switch (index) {
      case GWL_WNDPROC:
        old = reinterpret_cast<LONG_PTR>(w->proc);
        w->proc = reinterpret_cast<WNDPROC>(value);
        return old;
      case GWL_USERDATA:
        old = w->userData;
        w->userData = value;
        return old;
      case GWL_ID:
        old = w->id;
        w->id = value;
        return old;
      case GWL_HWNDPARENT:
        old = reinterpret_cast<LONG_PTR>(w->parent);
        w->parent = reinterpret_cast<HWND>(value);
        return old;
      case GWL_STYLE:
        old = w->style;
        break;
      case GWL_EXSTYLE:
        old = w->exStyle;
        break;
      default:
        return 0;
    }
  }
  STYLESTRUCT ss{static_cast<DWORD>(old), static_cast<DWORD>(value)};
  CallProc(w, WM_STYLECHANGING, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(&ss));
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    if (index == GWL_STYLE) w->style = static_cast<LONG>(ss.styleNew);
    else w->exStyle = static_cast<LONG>(ss.styleNew);
  }
  CallProc(w, WM_STYLECHANGED, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(&ss));
  return old;
}
LONG_PTR GetWindowLongPtrA(HWND h, int index) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return 0;
  switch (index) {
    case GWL_WNDPROC: return reinterpret_cast<LONG_PTR>(w->proc);
    case GWL_USERDATA: return w->userData;
    case GWL_ID: return w->id;
    case GWL_HWNDPARENT: return reinterpret_cast<LONG_PTR>(w->parent);
    case GWL_HINSTANCE: return reinterpret_cast<LONG_PTR>(w->inst);
    case GWL_STYLE: return w->style | (w->visible ? WS_VISIBLE : 0) | (w->minimized ? WS_MINIMIZE : 0);
    case GWL_EXSTYLE: return w->exStyle;
    default: return 0;
  }
}
LONG SetWindowLongA(HWND h, int index, LONG value) { return static_cast<LONG>(SetWindowLongPtrA(h, index, value)); }
LONG GetWindowLongA(HWND h, int index) { return static_cast<LONG>(GetWindowLongPtrA(h, index)); }

// --- messages ---------------------------------------------------------------------------------------
BOOL PeekMessageA(LPMSG msg, HWND h, UINT min, UINT max, UINT remove) {
  if (!NextMessage(msg, h, min, max, remove & PM_REMOVE)) return FALSE;
  t_messageTime = static_cast<LONG>(msg->time);
  return TRUE;
}
BOOL GetMessageA(LPMSG msg, HWND h, UINT min, UINT max) {
  const DWORD self = GetCurrentThreadId();
  for (;;) {
    if (NextMessage(msg, h, min, max, true)) {
      t_messageTime = static_cast<LONG>(msg->time);
      return msg->message != WM_QUIT;
    }
    std::unique_lock<std::recursive_mutex> lock(g_lock);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    for (const Timer& t : g_timers)
      if (t.thread == self) deadline = std::min(deadline, t.next);
    Queue& q = g_queues[self];
    if (q.posted.empty() && q.sent.empty() && !q.quit && !NeedsPaint(self)) g_wake.wait_until(lock, deadline);
  }
}
BOOL TranslateMessage(const MSG* msg) {
  if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN) return FALSE;
  const UINT ch = MapVirtualKeyW(static_cast<UINT>(msg->wParam), MAPVK_VK_TO_CHAR);
  if (!ch || (g_platformText && ch >= 0x20)) return FALSE;
  const bool shift = g_keys[VK_SHIFT] & 0x80;
  UINT c = ch;
  if (c >= 'A' && c <= 'Z' && !shift != !(g_keys[VK_CAPITAL] & 1)) c = c;
  else if (c >= 'A' && c <= 'Z') c = c + 32;
  else if (shift) {
    static const char kFrom[] = "1234567890-=[]\\;',./`", kTo[] = "!@#$%^&*()_+{}|:\"<>?~";
    if (const char* p = std::strchr(kFrom, static_cast<int>(c))) c = static_cast<unsigned char>(kTo[p - kFrom]);
  }
  PostTo(msg->hwnd, msg->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR, c, msg->lParam);
  return TRUE;
}
LRESULT DispatchMessageA(const MSG* msg) {
  if (msg->message == WM_TIMER && msg->lParam) {
    reinterpret_cast<TIMERPROC>(msg->lParam)(msg->hwnd, WM_TIMER, msg->wParam, Now());
    return 0;
  }
  std::shared_ptr<Window> w;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(msg->hwnd);
  }
  return w ? CallProc(w, msg->message, msg->wParam, msg->lParam) : 0;
}
int TranslateAcceleratorA(HWND, HACCEL, LPMSG) { return 0; }
BOOL PostMessageA(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (!h) return PostThreadMessageA(GetCurrentThreadId(), m, w, l);
  return PostTo(h, m, w, l);
}
BOOL PostThreadMessageA(DWORD thread, UINT m, WPARAM w, LPARAM l) {
  Post(thread, MSG{nullptr, m, w, l, Now(), g_cursor});
  return TRUE;
}
void PostQuitMessage(int code) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  Queue& q = g_queues[GetCurrentThreadId()];
  q.quit = true;
  q.quitCode = code;
  g_wake.notify_all();
}
LRESULT SendMessageA(HWND h, UINT m, WPARAM w, LPARAM l) {
  std::shared_ptr<Window> win;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    win = Find(h);
  }
  if (!win) return 0;
  const DWORD self = GetCurrentThreadId();
  if (win->thread == self) return CallProc(win, m, w, l);
  auto s = std::make_shared<Sent>();
  s->msg = MSG{h, m, w, l, Now(), g_cursor};
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_queues[win->thread].sent.push_back(s);
    g_wake.notify_all();
  }
  // Wait, running what is sent to this thread meanwhile (no deadlock between two senders).
  for (;;) {
    RunSent(self);
    std::unique_lock<std::recursive_mutex> lock(g_lock);
    if (s->done) return s->result;
    if (!Find(h)) return 0;
    g_wake.wait_for(lock, std::chrono::milliseconds(50));
  }
}
LRESULT SendMessageTimeoutA(HWND h, UINT m, WPARAM w, LPARAM l, UINT, UINT, PDWORD_PTR result) {
  const LRESULT r = SendMessageA(h, m, w, l);
  if (result) *result = static_cast<DWORD_PTR>(r);
  return 1;
}
UINT RegisterWindowMessageA(LPCSTR name) {
  static std::map<std::string, UINT> names;
  static UINT next = 0xC000;
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto it = names.find(Lower(name));
  return it != names.end() ? it->second : (names[Lower(name)] = next++);
}
LONG GetMessageTime() { return t_messageTime; }
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC proc) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  static UINT_PTR nextId = 0x7000;
  if (!h) id = nextId++;
  for (Timer& t : g_timers)
    if (t.h == h && t.id == id) {
      t.ms = ms;
      t.proc = proc;
      t.next = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
      return id ? id : 1;
    }
  DWORD thread = GetCurrentThreadId();
  if (auto w = Find(h)) thread = w->thread;
  g_timers.push_back({h, id, ms, proc, std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), thread});
  g_wake.notify_all();
  return id ? id : 1;
}
BOOL KillTimer(HWND h, UINT_PTR id) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  const size_t n = g_timers.size();
  g_timers.erase(std::remove_if(g_timers.begin(), g_timers.end(), [&](const Timer& t) { return t.h == h && t.id == id; }),
                 g_timers.end());
  return g_timers.size() != n;
}

// --- window state --------------------------------------------------------------------------------
BOOL ShowWindow(HWND h, int cmd) {
  std::shared_ptr<Window> w;
  bool was;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(h);
    if (!w) return FALSE;
    was = w->visible;
  }
  const bool show = cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINIMIZED && cmd != SW_FORCEMINIMIZE &&
                    cmd != SW_SHOWMINNOACTIVE;
  w->minimized = cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_FORCEMINIMIZE || cmd == SW_SHOWMINNOACTIVE;
  if (show != was) {
    CallProc(w, WM_SHOWWINDOW, show, 0);
    w->visible = show;
    if (show && !was) w->dirty = true;
    SendPosChanged(w, (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW) | SWP_NOMOVE | SWP_NOSIZE);
  }
  if (show && TopLevel(*w) && g_active != h && cmd != SW_SHOWNA && cmd != SW_SHOWNOACTIVATE) {
    g_active = h;
    // Without the focus nothing is sent, as on Windows: PostActivate does once it
    // comes. (The game crashes on an inactive message inside CreateWindowExA.)
    if (g_appActive) Activate(w, true);
  }
  return was;
}
BOOL UpdateWindow(HWND h) {
  bool paint;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    auto w = Find(h);
    if (!w) return FALSE;
    paint = w->dirty && w->visible;
  }
  if (paint) SendMessageA(h, WM_PAINT, 0, 0);
  return TRUE;
}
BOOL EnableWindow(HWND h, BOOL enable) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return FALSE;
  const bool was = !w->enabled;
  w->enabled = enable;
  return was;
}
BOOL IsWindowEnabled(HWND h) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  return w && w->enabled;
}
BOOL IsWindow(HWND h) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  return Find(h) != nullptr || reinterpret_cast<uintptr_t>(h) == kDesktop;
}
BOOL IsWindowVisible(HWND h) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  return w && w->visible;
}
BOOL IsIconic(HWND h) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  return w && w->minimized;
}
BOOL IsZoomed(HWND) { return FALSE; }
BOOL SetWindowTextA(HWND h, LPCSTR text) { return static_cast<BOOL>(SendMessageA(h, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text))); }
int GetWindowTextA(HWND h, LPSTR out, int size) {
  return static_cast<int>(SendMessageA(h, WM_GETTEXT, static_cast<WPARAM>(size), reinterpret_cast<LPARAM>(out)));
}
BOOL SetWindowPos(HWND h, HWND, int x, int y, int cx, int cy, UINT flags) {
  std::shared_ptr<Window> w;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(h);
    if (!w) return FALSE;
  }
  WINDOWPOS p{h, nullptr, x, y, cx, cy, flags};
  if (flags & SWP_NOMOVE) p.x = w->rect.left, p.y = w->rect.top;
  if (flags & SWP_NOSIZE) p.cx = w->rect.right - w->rect.left, p.cy = w->rect.bottom - w->rect.top;
  if (!(flags & SWP_NOSENDCHANGING)) CallProc(w, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&p));
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    // A top-level window stays on the whole screen.
    w->rect = TopLevel(*w) ? ScreenRect() : RECT{p.x, p.y, p.x + p.cx, p.y + p.cy};
  }
  if (flags & SWP_SHOWWINDOW) ShowWindow(h, SW_SHOWNA);
  if (flags & SWP_HIDEWINDOW) ShowWindow(h, SW_HIDE);
  SendPosChanged(w, flags);
  return TRUE;
}
BOOL MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL) {
  return SetWindowPos(h, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
}
BOOL GetWindowRect(HWND h, LPRECT out) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  if (reinterpret_cast<uintptr_t>(h) == kDesktop) {
    *out = ScreenRect();
    return TRUE;
  }
  auto w = Find(h);
  if (!w) return FALSE;
  *out = w->rect;
  return TRUE;
}
BOOL GetClientRect(HWND h, LPRECT out) {
  RECT r;
  if (!GetWindowRect(h, &r)) return FALSE;
  *out = RECT{0, 0, r.right - r.left, r.bottom - r.top};
  return TRUE;
}
BOOL AdjustWindowRect(LPRECT, DWORD, BOOL) { return TRUE; }  // no frames
BOOL AdjustWindowRectEx(LPRECT, DWORD, BOOL, DWORD) { return TRUE; }
BOOL ClientToScreen(HWND h, LPPOINT p) {
  RECT r;
  if (!GetWindowRect(h, &r)) return FALSE;
  p->x += r.left;
  p->y += r.top;
  return TRUE;
}
BOOL ScreenToClient(HWND h, LPPOINT p) {
  RECT r;
  if (!GetWindowRect(h, &r)) return FALSE;
  p->x -= r.left;
  p->y -= r.top;
  return TRUE;
}
int MapWindowPoints(HWND from, HWND to, LPPOINT p, UINT n) {
  RECT a{}, b{};
  if (from) GetWindowRect(from, &a);
  if (to) GetWindowRect(to, &b);
  const LONG dx = a.left - b.left, dy = a.top - b.top;
  for (UINT i = 0; i < n; ++i) {
    p[i].x += dx;
    p[i].y += dy;
  }
  return MAKELONG(dx, dy);
}
HWND WindowFromPoint(POINT) { return g_main; }
// The whole window is invalidated or validated (the rectangle is not kept).
BOOL InvalidateRect(HWND h, const RECT*, BOOL) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  if (!h) {
    for (auto& [k, w] : g_windows) w->dirty = true;
  } else {
    auto w = Find(h);
    if (!w) return FALSE;
    w->dirty = true;
  }
  g_wake.notify_all();
  return TRUE;
}
BOOL ValidateRect(HWND h, const RECT*) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  if (auto w = Find(h)) w->dirty = false;
  return TRUE;
}
BOOL GetUpdateRect(HWND, LPRECT r, BOOL) {
  if (r) *r = RECT{};
  return FALSE;
}
BOOL SetMenu(HWND, HMENU) { return TRUE; }
HWND SetParent(HWND h, HWND parent) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return nullptr;
  HWND old = w->parent;
  w->parent = parent;
  return old;
}
HWND GetParent(HWND h) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  return w ? w->parent : nullptr;
}
HWND GetAncestor(HWND h, UINT flags) {
  if (flags == GA_PARENT) return GetParent(h);
  for (HWND p = GetParent(h); p; p = GetParent(h)) h = p;
  return h;
}
HWND GetForegroundWindow() { return g_appActive ? g_active : nullptr; }
BOOL SetForegroundWindow(HWND h) {
  SetActiveWindow(h);
  return TRUE;
}
HWND GetActiveWindow() { return g_active; }
HWND SetActiveWindow(HWND h) {
  HWND old = g_active;
  if (old == h) return old;
  std::shared_ptr<Window> w, o;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    w = Find(h);
    o = Find(old);
  }
  if (!w) return old;
  if (o) Activate(o, false);
  g_active = h;
  if (g_appActive) Activate(w, true);
  return old;
}
HWND GetFocus() { return g_focus; }
HWND SetFocus(HWND h) {
  HWND old = g_focus;
  g_focus = h;
  return old;
}
HWND GetDesktopWindow() { return reinterpret_cast<HWND>(kDesktop); }
HWND FindWindowExA(HWND parent, HWND after, LPCSTR cls, LPCSTR name) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  bool past = !after;
  for (auto& [k, w] : g_windows) {
    if (w->destroyed) continue;
    if (!past) {
      past = w->h == after;
      continue;
    }
    if (parent && w->parent != parent) continue;
    if (cls && Lower(w->cls.c_str()) != ClassKey(cls)) continue;
    if (name && w->text != name) continue;
    return w->h;
  }
  return nullptr;
}
HWND FindWindowA(LPCSTR cls, LPCSTR name) { return FindWindowExA(nullptr, nullptr, cls, name); }
DWORD GetWindowThreadProcessId(HWND h, LPDWORD process) {
  if (process) *process = GetCurrentProcessId();
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  return w ? w->thread : 0;
}
BOOL EnumChildWindows(HWND parent, WNDENUMPROC fn, LPARAM l) {
  std::vector<HWND> list;
  {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    for (auto& [k, w] : g_windows)
      if (!w->destroyed && w->parent == parent) list.push_back(w->h);
  }
  for (HWND h : list)
    if (!fn(h, l)) break;
  return TRUE;
}
HANDLE GetPropA(HWND h, LPCSTR name) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return nullptr;
  auto it = w->props.find(ClassKey(name));
  return it == w->props.end() ? nullptr : it->second;
}
BOOL SetPropA(HWND h, LPCSTR name, HANDLE value) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return FALSE;
  w->props[ClassKey(name)] = value;
  return TRUE;
}
HANDLE RemovePropA(HWND h, LPCSTR name) {
  std::lock_guard<std::recursive_mutex> lock(g_lock);
  auto w = Find(h);
  if (!w) return nullptr;
  auto it = w->props.find(ClassKey(name));
  if (it == w->props.end()) return nullptr;
  HANDLE v = it->second;
  w->props.erase(it);
  return v;
}

// --- the cursor and keys --------------------------------------------------------------------------
int ShowCursor(BOOL show) { return show ? ++g_cursorCount : --g_cursorCount; }
HCURSOR SetCursor(HCURSOR c) {
  static HCURSOR current = nullptr;
  HCURSOR old = current;
  current = c;
  if (c != old && t3r::win32::g_desktop.setCursor) t3r::win32::g_desktop.setCursor(reinterpret_cast<uintptr_t>(c));
  return old;
}
BOOL GetCursorPos(LPPOINT p) {
  *p = g_cursor;
  return TRUE;
}
BOOL SetCursorPos(int x, int y) {
  g_cursor = {std::clamp(x, 0, g_screenW - 1), std::clamp(y, 0, g_screenH - 1)};
  g_cursorPlaced = true;
  if (t3r::win32::g_desktop.movePointer) t3r::win32::g_desktop.movePointer(g_cursor.x, g_cursor.y);
  return TRUE;
}
BOOL ClipCursor(const RECT* r) {
  g_clipped = r != nullptr;
  if (r) g_clip = *r;
  return TRUE;
}
HWND SetCapture(HWND h) {
  HWND old = g_capture;
  g_capture = h;
  return old;
}
BOOL ReleaseCapture() {
  g_capture = nullptr;
  return TRUE;
}
SHORT GetKeyState(int vk) {
  const uint8_t k = g_keys[vk & 0xFF];
  return static_cast<SHORT>((k & 0x80 ? 0x8000 : 0) | (k & 1));
}
SHORT GetAsyncKeyState(int vk) { return static_cast<SHORT>(g_keys[vk & 0xFF] & 0x80 ? 0x8000 : 0); }
BOOL SetKeyboardState(LPBYTE state) {
  std::memcpy(g_keys, state, 256);
  return TRUE;
}
BOOL GetKeyboardState(LPBYTE state) {
  std::memcpy(state, g_keys, 256);
  return TRUE;
}

namespace {
// US layout: virtual key -> set 1 scan code.
uint8_t ScanOf(UINT vk) {
  static const uint8_t kLetters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                       0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
  if (vk >= 'A' && vk <= 'Z') return kLetters[vk - 'A'];
  if (vk >= '1' && vk <= '9') return static_cast<uint8_t>(0x02 + vk - '1');
  if (vk == '0') return 0x0B;
  if (vk >= VK_F1 && vk <= VK_F1 + 9) return static_cast<uint8_t>(0x3B + vk - VK_F1);
  switch (vk) {
    case VK_ESCAPE: return 0x01;
    case VK_OEM_MINUS: return 0x0C;
    case VK_OEM_PLUS: return 0x0D;
    case VK_BACK: return 0x0E;
    case VK_TAB: return 0x0F;
    case VK_OEM_4: return 0x1A;
    case VK_OEM_6: return 0x1B;
    case VK_RETURN: return 0x1C;
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL: return 0x1D;
    case VK_OEM_1: return 0x27;
    case VK_OEM_7: return 0x28;
    case VK_OEM_3: return 0x29;
    case VK_SHIFT:
    case VK_LSHIFT: return 0x2A;
    case VK_OEM_5: return 0x2B;
    case VK_OEM_COMMA: return 0x33;
    case VK_OEM_PERIOD: return 0x34;
    case VK_OEM_2: return 0x35;
    case VK_RSHIFT: return 0x36;
    case VK_MULTIPLY: return 0x37;
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU: return 0x38;
    case VK_SPACE: return 0x39;
    case VK_CAPITAL: return 0x3A;
    case VK_F11: return 0x57;
    case VK_F12: return 0x58;
    case VK_HOME: return 0x47;
    case VK_UP: return 0x48;
    case VK_PRIOR: return 0x49;
    case VK_LEFT: return 0x4B;
    case VK_RIGHT: return 0x4D;
    case VK_END: return 0x4F;
    case VK_DOWN: return 0x50;
    case VK_NEXT: return 0x51;
    case VK_INSERT: return 0x52;
    case VK_DELETE: return 0x53;
    case VK_PAUSE: return 0x45;
    default: return 0;
  }
}
}  // namespace
UINT MapVirtualKeyW(UINT code, UINT type) {
  switch (type) {
    case MAPVK_VK_TO_VSC: return ScanOf(code);
    case MAPVK_VSC_TO_VK:
      for (UINT vk = 1; vk < 256; ++vk)
        if (ScanOf(vk) == code) return vk;
      return 0;
    case MAPVK_VK_TO_CHAR: {
      if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return code;
      static const struct {
        UINT vk;
        char c;
      } kMap[] = {{VK_SPACE, ' '},     {VK_RETURN, '\r'},     {VK_BACK, '\b'},      {VK_TAB, '\t'},
                  {VK_ESCAPE, 0x1B},   {VK_OEM_MINUS, '-'},   {VK_OEM_PLUS, '='},   {VK_OEM_4, '['},
                  {VK_OEM_6, ']'},     {VK_OEM_5, '\\'},      {VK_OEM_1, ';'},      {VK_OEM_7, '\''},
                  {VK_OEM_COMMA, ','}, {VK_OEM_PERIOD, '.'},  {VK_OEM_2, '/'},      {VK_OEM_3, '`'}};
      for (const auto& m : kMap)
        if (m.vk == code) return static_cast<unsigned char>(m.c);
      return 0;
    }
    default: return 0;
  }
}
UINT MapVirtualKeyA(UINT code, UINT type) { return MapVirtualKeyW(code, type); }
UINT SendInput(UINT n, LPINPUT inputs, int) {
  for (UINT i = 0; i < n; ++i) {
    const INPUT& in = inputs[i];
    if (in.type == INPUT_KEYBOARD) {
      UINT vk = in.ki.wVk;
      if (!vk && (in.ki.dwFlags & KEYEVENTF_SCANCODE)) vk = MapVirtualKeyW(in.ki.wScan, MAPVK_VSC_TO_VK);
      t3r::win32::PostKey(static_cast<int>(vk), !(in.ki.dwFlags & KEYEVENTF_KEYUP));
    } else if (in.type == INPUT_MOUSE) {
      const DWORD f = in.mi.dwFlags;
      if (f & MOUSEEVENTF_MOVE) t3r::win32::PostPointer(g_cursor.x + in.mi.dx, g_cursor.y + in.mi.dy);
      if (f & MOUSEEVENTF_LEFTDOWN) t3r::win32::PostMouseButton(0, true);
      if (f & MOUSEEVENTF_LEFTUP) t3r::win32::PostMouseButton(0, false);
      if (f & MOUSEEVENTF_RIGHTDOWN) t3r::win32::PostMouseButton(1, true);
      if (f & MOUSEEVENTF_RIGHTUP) t3r::win32::PostMouseButton(1, false);
      if (f & MOUSEEVENTF_MIDDLEDOWN) t3r::win32::PostMouseButton(2, true);
      if (f & MOUSEEVENTF_MIDDLEUP) t3r::win32::PostMouseButton(2, false);
      if (f & MOUSEEVENTF_WHEEL) t3r::win32::PostWheel(static_cast<int>(static_cast<int32_t>(in.mi.mouseData)));
    }
  }
  return n;
}
UINT GetDoubleClickTime() { return 500; }
int GetSystemMetrics(int index) {
  switch (index) {
    case SM_CXSCREEN:
    case SM_CXFULLSCREEN:
    case SM_CXVIRTUALSCREEN: return g_screenW;
    case SM_CYSCREEN:
    case SM_CYFULLSCREEN:
    case SM_CYVIRTUALSCREEN: return g_screenH;
    case SM_CXICON:
    case SM_CYICON:
    case SM_CXCURSOR:
    case SM_CYCURSOR: return 32;
    case SM_CXSMICON:
    case SM_CYSMICON: return 16;
    case SM_MOUSEPRESENT: return 1;
    case SM_CMOUSEBUTTONS: return 3;
    case SM_CMONITORS: return 1;
    case SM_CYCAPTION: return 23;
    case SM_CXFRAME:
    case SM_CYFRAME: return 4;
    case SM_CXBORDER:
    case SM_CYBORDER: return 1;
    default: return 0;
  }
}
DWORD GetSysColor(int) { return RGB(192, 192, 192); }

// --- the display ----------------------------------------------------------------------------------
HMONITOR MonitorFromWindow(HWND, DWORD) { return reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x10001)); }
HMONITOR MonitorFromPoint(POINT, DWORD) { return MonitorFromWindow(nullptr, 0); }
BOOL GetMonitorInfoA(HMONITOR, LPMONITORINFO out) {
  out->rcMonitor = out->rcWork = ScreenRect();
  out->dwFlags = MONITORINFOF_PRIMARY;
  if (out->cbSize >= sizeof(MONITORINFOEXA)) std::strcpy(static_cast<MONITORINFOEXA*>(out)->szDevice, "\\\\.\\DISPLAY1");
  return TRUE;
}
BOOL GetMonitorInfoW(HMONITOR m, LPMONITORINFO out) {
  const DWORD size = out->cbSize;
  out->cbSize = sizeof(MONITORINFO);
  GetMonitorInfoA(m, out);
  out->cbSize = size;
  if (size >= sizeof(MONITORINFOEXW)) {
    const char* name = "\\\\.\\DISPLAY1";
    for (int i = 0; i < 13; ++i) static_cast<MONITORINFOEXW*>(out)->szDevice[i] = static_cast<WCHAR>(name[i]);
  }
  return TRUE;
}
namespace {
// The screen's size, and the usual sizes up to it with the same shape
// (the game's resolution list).
bool Mode(DWORD i, DWORD* w, DWORD* h) {
  const int fw = g_desktopW ? g_desktopW : g_screenW, fh = g_desktopH ? g_desktopH : g_screenH;
  const int sw = std::max(fw, fh), sh = std::min(fw, fh);
  if (i == ENUM_CURRENT_SETTINGS || i == ENUM_REGISTRY_SETTINGS) {
    *w = static_cast<DWORD>(sw);
    *h = static_cast<DWORD>(sh);
    return true;
  }
  static const int kHeights[] = {480, 540, 600, 720, 768, 900, 1080, 1200, 1440, 1600, 2160};
  std::vector<std::pair<int, int>> modes;
  for (int ht : kHeights)
    if (ht < sh) modes.push_back({(ht * sw / sh + 1) & ~1, ht});
  modes.push_back({sw, sh});
  if (i >= modes.size()) return false;
  *w = static_cast<DWORD>(modes[i].first);
  *h = static_cast<DWORD>(modes[i].second);
  return true;
}
template <typename D>
BOOL FillMode(DWORD i, D* out) {
  DWORD w, h;
  if (!Mode(i, &w, &h)) return FALSE;
  out->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
  out->dmBitsPerPel = 32;
  out->dmPelsWidth = w;
  out->dmPelsHeight = h;
  out->dmDisplayFrequency = 60;
  return TRUE;
}
}  // namespace
BOOL EnumDisplaySettingsA(LPCSTR, DWORD mode, LPDEVMODEA out) { return FillMode(mode, out); }
BOOL EnumDisplaySettingsW(LPCWSTR, DWORD mode, LPDEVMODEW out) { return FillMode(mode, out); }
LONG ChangeDisplaySettingsExA(LPCSTR, LPDEVMODEA, HWND, DWORD, LPVOID) { return DISP_CHANGE_SUCCESSFUL; }
int MessageBoxA(HWND, LPCSTR text, LPCSTR caption, UINT) {
  T3R_LOG("message box \"%s\": %s", caption ? caption : "", text ? text : "");
  if (t3r::win32::g_desktop.messageBox) t3r::win32::g_desktop.messageBox(caption ? caption : "", text ? text : "");
  return IDOK;
}
BOOL OpenClipboard(HWND) { return TRUE; }
BOOL EmptyClipboard() { return TRUE; }
BOOL CloseClipboard() { return TRUE; }
HANDLE SetClipboardData(UINT, HANDLE data) { return data; }

// --- icons, cursors, dialogs: nothing to show -----------------------------------------------------
namespace {
std::atomic<uintptr_t> g_nextObject{0x20000};
HANDLE NewObject() { return reinterpret_cast<HANDLE>(g_nextObject += 2); }
}  // namespace
HICON LoadIconA(HINSTANCE, LPCSTR) { return static_cast<HICON>(NewObject()); }
HCURSOR LoadCursorA(HINSTANCE, LPCSTR) { return static_cast<HCURSOR>(NewObject()); }
HANDLE LoadImageA(HINSTANCE, LPCSTR, UINT, int, int, UINT) { return NewObject(); }
int LookupIconIdFromDirectoryEx(PBYTE dir, BOOL, int, int, UINT) {
  // The first entry's id (GRPICONDIRENTRY: 14 bytes after a 6-byte header, id at +12).
  return dir ? dir[6 + 12] | dir[6 + 13] << 8 : 0;
}
HICON CreateIconFromResourceEx(PBYTE, DWORD, BOOL, DWORD, int, int, UINT) { return static_cast<HICON>(NewObject()); }
namespace {
// The pixels of 32-bit DIB sections, for the cursors made from them.
struct Dib {
  int w, h;
  bool topDown;
  uint32_t* bits;
};
std::mutex g_dibLock;
std::map<uintptr_t, Dib> g_dibs;
}  // namespace
HICON CreateIconIndirect(PICONINFO info) {
  const HANDLE icon = NewObject();
  if (t3r::win32::g_desktop.makeCursor && info && !info->fIcon) {
    std::lock_guard<std::mutex> lock(g_dibLock);
    const auto it = g_dibs.find(reinterpret_cast<uintptr_t>(info->hbmColor));
    if (it != g_dibs.end()) {
      const Dib& d = it->second;
      std::vector<uint32_t> rows(static_cast<size_t>(d.w) * static_cast<size_t>(d.h));
      for (int y = 0; y < d.h; ++y)
        std::memcpy(&rows[static_cast<size_t>(y) * d.w], d.bits + static_cast<size_t>(d.topDown ? y : d.h - 1 - y) * d.w,
                    static_cast<size_t>(d.w) * 4);
      t3r::win32::g_desktop.makeCursor(reinterpret_cast<uintptr_t>(icon), rows.data(), d.w, d.h,
                                       static_cast<int>(info->xHotspot), static_cast<int>(info->yHotspot));
    }
  }
  return static_cast<HICON>(icon);
}
BOOL DestroyCursor(HCURSOR c) {
  if (t3r::win32::g_desktop.destroyCursor) t3r::win32::g_desktop.destroyCursor(reinterpret_cast<uintptr_t>(c));
  return TRUE;
}
INT_PTR DialogBoxIndirectParamA(HINSTANCE, const DLGTEMPLATE*, HWND, DLGPROC, LPARAM) {
  T3R_LOG("dialog boxes are not shown on this platform");
  return -1;
}
HWND CreateDialogIndirectParamA(HINSTANCE, const DLGTEMPLATE*, HWND, DLGPROC, LPARAM) { return nullptr; }
BOOL EndDialog(HWND, INT_PTR) { return TRUE; }
HWND GetDlgItem(HWND, int) { return nullptr; }
BOOL SetDlgItemTextA(HWND, int, LPCSTR) { return FALSE; }
BOOL GetScrollRange(HWND, int, LPINT min, LPINT max) {
  *min = *max = 0;
  return TRUE;
}
int GetScrollPos(HWND, int) { return 0; }
int SetScrollPos(HWND, int, int, BOOL) { return 0; }
BOOL PtInRect(const RECT* r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
int MulDiv(int a, int b, int c) {
  if (!c) return -1;
  const int64_t v = static_cast<int64_t>(a) * b;
  return static_cast<int>((v + (((v < 0) != (c < 0)) ? -c / 2 : c / 2)) / c);
}
BOOL SetProcessDPIAware() { return TRUE; }
BOOL SetProcessDpiAwarenessContext(HANDLE) { return TRUE; }
void DisableProcessWindowsGhosting() {}

// --- GDI: draws nothing ----------------------------------------------------------------------------
HDC GetDC(HWND) { return reinterpret_cast<HDC>(static_cast<uintptr_t>(0x30001)); }
int ReleaseDC(HWND, HDC) { return 1; }
HDC BeginPaint(HWND h, LPPAINTSTRUCT ps) {
  ValidateRect(h, nullptr);
  std::memset(ps, 0, sizeof *ps);
  ps->hdc = GetDC(h);
  GetClientRect(h, &ps->rcPaint);
  return ps->hdc;
}
BOOL EndPaint(HWND, const PAINTSTRUCT*) { return TRUE; }
int FillRect(HDC, const RECT*, HBRUSH) { return 1; }
BOOL DrawFocusRect(HDC, const RECT*) { return TRUE; }
int DrawTextExA(HDC, LPSTR, int, LPRECT, UINT, LPDRAWTEXTPARAMS) { return 16; }
HGDIOBJ GetStockObject(int which) { return reinterpret_cast<HGDIOBJ>(static_cast<uintptr_t>(0x31000 + which * 2)); }
HGDIOBJ SelectObject(HDC, HGDIOBJ o) { return o; }
BOOL DeleteObject(HGDIOBJ o) {
  std::lock_guard<std::mutex> lock(g_dibLock);
  const auto it = g_dibs.find(reinterpret_cast<uintptr_t>(o));
  if (it != g_dibs.end()) {
    std::free(it->second.bits);
    g_dibs.erase(it);
  }
  return TRUE;
}
int GetObjectA(HGDIOBJ, int size, LPVOID out) {
  if (out && size > 0) std::memset(out, 0, static_cast<size_t>(size));
  return size;
}
DWORD GetObjectType(HGDIOBJ) { return OBJ_BITMAP; }
HDC CreateCompatibleDC(HDC) { return reinterpret_cast<HDC>(NewObject()); }
BOOL DeleteDC(HDC) { return TRUE; }
HBITMAP CreateBitmap(int, int, UINT, UINT, const void*) { return static_cast<HBITMAP>(NewObject()); }
HBITMAP CreateDIBitmap(HDC, const BITMAPINFOHEADER*, DWORD, const void*, const BITMAPINFO*, UINT) {
  return static_cast<HBITMAP>(NewObject());
}
HBITMAP CreateDIBSection(HDC, const BITMAPINFO* bi, UINT, void** bits, HANDLE, DWORD) {
  // Pixels nobody shows: memory for the caller to write.
  const size_t n = static_cast<size_t>(std::abs(bi->bmiHeader.biWidth) * std::abs(bi->bmiHeader.biHeight)) *
                   std::max<WORD>(bi->bmiHeader.biBitCount, 8) / 8;
  const HANDLE bitmap = NewObject();
  void* const p = bits ? std::calloc(n + 16, 1) : nullptr;
  if (bits) *bits = p;
  if (p && bi->bmiHeader.biBitCount == 32) {
    std::lock_guard<std::mutex> lock(g_dibLock);
    g_dibs[reinterpret_cast<uintptr_t>(bitmap)] = {static_cast<int>(std::abs(bi->bmiHeader.biWidth)), static_cast<int>(std::abs(bi->bmiHeader.biHeight)),
                                                   bi->bmiHeader.biHeight < 0, static_cast<uint32_t*>(p)};
  }
  return static_cast<HBITMAP>(bitmap);
}
HBRUSH CreateSolidBrush(COLORREF) { return static_cast<HBRUSH>(NewObject()); }
HBRUSH CreatePatternBrush(HBITMAP) { return static_cast<HBRUSH>(NewObject()); }
HPEN CreatePen(int, int, COLORREF) { return static_cast<HPEN>(NewObject()); }
int GetDeviceCaps(HDC, int index) {
  switch (index) {
    case HORZRES: return g_screenW;
    case VERTRES: return g_screenH;
    case BITSPIXEL: return 32;
    case PLANES: return 1;
    case LOGPIXELSX:
    case LOGPIXELSY: return 96;
    case VREFRESH: return 60;
    default: return 0;
  }
}
BOOL SetDeviceGammaRamp(HDC, LPVOID) { return TRUE; }
BOOL BitBlt(HDC, int, int, int, int, HDC, int, int, DWORD) { return TRUE; }
BOOL PatBlt(HDC, int, int, int, int, DWORD) { return TRUE; }
COLORREF SetTextColor(HDC, COLORREF c) { return c; }
COLORREF SetBkColor(HDC, COLORREF c) { return c; }
int SetBkMode(HDC, int mode) { return mode; }
BOOL TextOutA(HDC, int, int, LPCSTR, int) { return TRUE; }
BOOL ExtTextOutA(HDC, int, int, UINT, const RECT*, LPCSTR, UINT, const INT*) { return TRUE; }
BOOL GetTextExtentPoint32A(HDC, LPCSTR, int n, LPSIZE out) {
  out->cx = 8 * n;
  out->cy = 16;
  return TRUE;
}
BOOL MoveToEx(HDC, int, int, LPPOINT old) {
  if (old) *old = POINT{};
  return TRUE;
}
BOOL LineTo(HDC, int, int) { return TRUE; }

// --- WINMM, VERSION, SHELL32, IMM32, OLE32 ------------------------------------------------------------
DWORD timeGetTime() { return GetTickCount(); }
MMRESULT timeGetSystemTime(LPMMTIME t, UINT) {
  t->wType = TIME_MS;
  t->u.ms = timeGetTime();
  return TIMERR_NOERROR;
}
MMRESULT timeBeginPeriod(UINT) { return TIMERR_NOERROR; }
MMRESULT timeEndPeriod(UINT) { return TIMERR_NOERROR; }
DWORD GetFileVersionInfoSizeA(LPCSTR, LPDWORD handle) {
  if (handle) *handle = 0;
  return 0;
}
BOOL GetFileVersionInfoA(LPCSTR, DWORD, DWORD, LPVOID) { return FALSE; }
BOOL VerQueryValueA(LPCVOID, LPCSTR, LPVOID*, PUINT) { return FALSE; }
// An item ID list of one item holding the CSIDL (2 bytes), then the terminator.
HRESULT SHGetSpecialFolderLocation(HWND, int folder, PIDLIST_ABSOLUTE* out) {
  auto* p = static_cast<uint8_t*>(std::calloc(6, 1));
  p[0] = 4;  // cb
  p[2] = static_cast<uint8_t>(folder);
  p[3] = static_cast<uint8_t>(folder >> 8);
  *out = p;
  return S_OK;
}
BOOL SHGetPathFromIDListA(PCIDLIST_ABSOLUTE id, LPSTR out) {
  const auto* p = static_cast<const uint8_t*>(id);
  const int folder = p && p[0] == 4 ? p[2] | p[3] << 8 : CSIDL_PERSONAL;
  return SHGetSpecialFolderPathA(nullptr, out, folder, FALSE);
}
BOOL SHGetSpecialFolderPathA(HWND, LPSTR out, int folder, BOOL create) {
  // Under the data folder (paths outside the game's root are kept there).
  std::strcpy(out, (folder & 0xFF) == CSIDL_PERSONAL ? "C:\\Users\\Player\\Documents" : "C:\\Users\\Player\\AppData");
  if (create) CreateDirectoryA(out, nullptr);
  return TRUE;
}
UINT ILGetSize(PCIDLIST_ABSOLUTE id) {
  const auto* p = static_cast<const uint8_t*>(id);
  if (!p) return 0;
  UINT n = 0;
  while (p[n] | p[n + 1] << 8) n += p[n] | p[n + 1] << 8;
  return n + 2;
}
void CoTaskMemFree(LPVOID p) { std::free(p); }
HINSTANCE ShellExecuteA(HWND, LPCSTR, LPCSTR file, LPCSTR, LPCSTR, INT) {
  T3R_LOG("ShellExecute(%s): not on this platform", file ? file : "");
  return reinterpret_cast<HINSTANCE>(static_cast<uintptr_t>(2));
}
HIMC ImmAssociateContext(HWND, HIMC) { return nullptr; }
namespace {
std::wstring g_commandLine = L"ThiefReshadowed";
}  // namespace
void t3r::win32::SetCommandLine(const wchar_t* commandLine) { g_commandLine = commandLine; }
LPWSTR GetCommandLineW() { return g_commandLine.data(); }
// Windows' rules, simplified: blanks split, quotes group (no backslash escapes).
// One allocation, freed with LocalFree: the pointers, then the strings.
LPWSTR* CommandLineToArgvW(LPCWSTR cmd, int* argc) {
  std::vector<std::wstring> args;
  std::wstring cur;
  bool quoted = false, any = false;
  for (const wchar_t* p = cmd; p && *p; ++p) {
    if (*p == L'"') {
      quoted = !quoted;
      any = true;
    } else if ((*p == L' ' || *p == L'\t') && !quoted) {
      if (any) args.push_back(cur);
      cur.clear();
      any = false;
    } else {
      cur += *p;
      any = true;
    }
  }
  if (any) args.push_back(cur);
  size_t bytes = (args.size() + 1) * sizeof(LPWSTR);
  for (const auto& a : args) bytes += (a.size() + 1) * sizeof(wchar_t);
  auto** out = static_cast<LPWSTR*>(std::malloc(bytes));
  auto* text = reinterpret_cast<wchar_t*>(out + args.size() + 1);
  for (size_t i = 0; i < args.size(); ++i) {
    out[i] = text;
    std::wmemcpy(text, args[i].c_str(), args[i].size() + 1);
    text += args[i].size() + 1;
  }
  out[args.size()] = nullptr;
  *argc = static_cast<int>(args.size());
  return out;
}
HLOCAL LocalFree(HLOCAL p) {
  std::free(p);
  return nullptr;
}
HGLOBAL GlobalAlloc(UINT flags, SIZE_T n) { return (flags & GMEM_ZEROINIT) ? std::calloc(n, 1) : std::malloc(n); }
LPVOID GlobalLock(HGLOBAL h) { return h; }
BOOL GlobalUnlock(HGLOBAL) { return TRUE; }
HGLOBAL GlobalFree(HGLOBAL h) {
  std::free(h);
  return nullptr;
}
BOOL GetModuleHandleExA(DWORD, LPCSTR, HMODULE* out) {
  *out = GetModuleHandleA(nullptr);
  return TRUE;
}
BOOL GetModuleHandleExW(DWORD, LPCWSTR, HMODULE* out) {
  *out = GetModuleHandleA(nullptr);
  return TRUE;
}
HANDLE CreateWaitableTimerW(LPSECURITY_ATTRIBUTES sa, BOOL, LPCWSTR name) {
  return CreateWaitableTimerExW(sa, name, 0, 0);
}

// --- the "DLLs" linked in ------------------------------------------------------------------------------
HMODULE LoadLibraryA(LPCSTR name) {
  const std::string dll = DllName(name ? name : "");
  Procs& p = TheProcs();
  std::lock_guard<std::mutex> lock(p.lock);
  if (!p.byDll.count(dll)) {
    SetLastError(ERROR_MOD_NOT_FOUND);
    return nullptr;
  }
  for (auto& [h, n] : p.modules)
    if (n == dll) return reinterpret_cast<HMODULE>(h);
  const uintptr_t h = 0x50000 + p.modules.size() * 0x1000;
  p.modules[h] = dll;
  return reinterpret_cast<HMODULE>(h);
}
HMODULE LoadLibraryW(LPCWSTR name) {
  std::string n;
  for (; name && *name; ++name) n += static_cast<char>(*name);
  return LoadLibraryA(n.c_str());
}
HMODULE LoadLibraryExW(LPCWSTR name, HANDLE, DWORD) { return LoadLibraryW(name); }
BOOL FreeLibrary(HMODULE) { return TRUE; }
FARPROC GetProcAddress(HMODULE m, LPCSTR name) {
  Procs& p = TheProcs();
  std::lock_guard<std::mutex> lock(p.lock);
  auto mod = p.modules.find(reinterpret_cast<uintptr_t>(m));
  if (mod == p.modules.end() || IS_INTRESOURCE(name)) return nullptr;
  auto& procs = p.byDll[mod->second];
  auto it = procs.find(name);
  return it == procs.end() ? nullptr : reinterpret_cast<FARPROC>(it->second);
}
