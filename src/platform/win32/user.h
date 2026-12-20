#pragma once
// USER32, GDI32 and the shell for the compatibility layer (see windows.h):
// windows, messages and input over the platform's one window (user.cpp),
// GDI as no-ops.

typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);
typedef INT_PTR (*DLGPROC)(HWND, UINT, WPARAM, LPARAM);
typedef void (*TIMERPROC)(HWND, UINT, UINT_PTR, DWORD);
typedef BOOL (*WNDENUMPROC)(HWND, LPARAM);

typedef struct tagPOINT {
  LONG x, y;
} POINT, *PPOINT, *LPPOINT;
typedef struct tagSIZE {
  LONG cx, cy;
} SIZE, *PSIZE, *LPSIZE;
typedef struct tagRECT {
  LONG left, top, right, bottom;
} RECT, *PRECT, *LPRECT;
typedef const RECT* LPCRECT;
typedef struct tagMSG {
  HWND hwnd;
  UINT message;
  WPARAM wParam;
  LPARAM lParam;
  DWORD time;
  POINT pt;
} MSG, *PMSG, *LPMSG;
typedef struct tagWNDCLASSEXA {
  UINT cbSize, style;
  WNDPROC lpfnWndProc;
  int cbClsExtra, cbWndExtra;
  HINSTANCE hInstance;
  HICON hIcon;
  HCURSOR hCursor;
  HBRUSH hbrBackground;
  LPCSTR lpszMenuName, lpszClassName;
  HICON hIconSm;
} WNDCLASSEXA, *LPWNDCLASSEXA;
typedef struct tagCREATESTRUCTA {
  LPVOID lpCreateParams;
  HINSTANCE hInstance;
  HMENU hMenu;
  HWND hwndParent;
  int cy, cx, y, x;
  LONG style;
  LPCSTR lpszName, lpszClass;
  DWORD dwExStyle;
} CREATESTRUCTA, *LPCREATESTRUCTA;
typedef struct tagWINDOWPOS {
  HWND hwnd, hwndInsertAfter;
  int x, y, cx, cy;
  UINT flags;
} WINDOWPOS, *LPWINDOWPOS, *PWINDOWPOS;
typedef struct tagNCCALCSIZE_PARAMS {
  RECT rgrc[3];
  PWINDOWPOS lppos;
} NCCALCSIZE_PARAMS, *LPNCCALCSIZE_PARAMS;
typedef struct tagMINMAXINFO {
  POINT ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize;
} MINMAXINFO;
typedef struct tagSTYLESTRUCT {
  DWORD styleOld, styleNew;
} STYLESTRUCT;
typedef struct tagPAINTSTRUCT {
  HDC hdc;
  BOOL fErase;
  RECT rcPaint;
  BOOL fRestore, fIncUpdate;
  BYTE rgbReserved[32];
} PAINTSTRUCT, *LPPAINTSTRUCT;
typedef struct tagMONITORINFO {
  DWORD cbSize;
  RECT rcMonitor, rcWork;
  DWORD dwFlags;
} MONITORINFO, *LPMONITORINFO;
typedef struct tagMONITORINFOEXW : tagMONITORINFO {
  WCHAR szDevice[32];
} MONITORINFOEXW, *LPMONITORINFOEXW;
typedef struct tagMONITORINFOEXA : tagMONITORINFO {
  CHAR szDevice[32];
} MONITORINFOEXA;
typedef struct _devicemodeA {
  BYTE dmDeviceName[32];
  WORD dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
  DWORD dmFields;
  POINT dmPosition;
  DWORD dmDisplayOrientation, dmDisplayFixedOutput;
  SHORT dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
  BYTE dmFormName[32];
  WORD dmLogPixels;
  DWORD dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
  DWORD dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth,
      dmPanningHeight;
} DEVMODEA, *LPDEVMODEA;
typedef struct _devicemodeW {
  WCHAR dmDeviceName[32];
  WORD dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
  DWORD dmFields;
  POINT dmPosition;
  DWORD dmDisplayOrientation, dmDisplayFixedOutput;
  SHORT dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
  WCHAR dmFormName[32];
  WORD dmLogPixels;
  DWORD dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
  DWORD dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth,
      dmPanningHeight;
} DEVMODEW, *LPDEVMODEW;
typedef struct tagDRAWTEXTPARAMS {
  UINT cbSize;
  int iTabLength, iLeftMargin, iRightMargin;
  UINT uiLengthDrawn;
} DRAWTEXTPARAMS, *LPDRAWTEXTPARAMS;
typedef struct DLGTEMPLATE {
  DWORD style, dwExtendedStyle;
  WORD cdit;
  short x, y, cx, cy;
} DLGTEMPLATE;
typedef struct _ICONINFO {
  BOOL fIcon;
  DWORD xHotspot, yHotspot;
  HBITMAP hbmMask, hbmColor;
} ICONINFO, *PICONINFO;
typedef struct tagBITMAP {
  LONG bmType, bmWidth, bmHeight, bmWidthBytes;
  WORD bmPlanes, bmBitsPixel;
  LPVOID bmBits;
} BITMAP, *LPBITMAP;
typedef struct tagBITMAPINFOHEADER {
  DWORD biSize;
  LONG biWidth, biHeight;
  WORD biPlanes, biBitCount;
  DWORD biCompression, biSizeImage;
  LONG biXPelsPerMeter, biYPelsPerMeter;
  DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER, *LPBITMAPINFOHEADER;
typedef struct tagRGBQUAD {
  BYTE rgbBlue, rgbGreen, rgbRed, rgbReserved;
} RGBQUAD;
typedef struct tagBITMAPINFO {
  BITMAPINFOHEADER bmiHeader;
  RGBQUAD bmiColors[1];
} BITMAPINFO, *LPBITMAPINFO;
typedef struct {
  DWORD bV5Size;
  LONG bV5Width, bV5Height;
  WORD bV5Planes, bV5BitCount;
  DWORD bV5Compression, bV5SizeImage;
  LONG bV5XPelsPerMeter, bV5YPelsPerMeter;
  DWORD bV5ClrUsed, bV5ClrImportant, bV5RedMask, bV5GreenMask, bV5BlueMask, bV5AlphaMask, bV5CSType;
  BYTE bV5Endpoints[36];
  DWORD bV5GammaRed, bV5GammaGreen, bV5GammaBlue, bV5Intent, bV5ProfileData, bV5ProfileSize, bV5Reserved;
} BITMAPV5HEADER;
typedef struct tagMOUSEINPUT {
  LONG dx, dy;
  DWORD mouseData, dwFlags, time;
  ULONG_PTR dwExtraInfo;
} MOUSEINPUT;
typedef struct tagKEYBDINPUT {
  WORD wVk, wScan;
  DWORD dwFlags, time;
  ULONG_PTR dwExtraInfo;
} KEYBDINPUT;
typedef struct tagINPUT {
  DWORD type;
  union {
    MOUSEINPUT mi;
    KEYBDINPUT ki;
  };
} INPUT, *LPINPUT;
typedef struct mmtime_tag {
  UINT wType;
  union {
    DWORD ms, sample, cb, ticks;
  } u;
} MMTIME, *LPMMTIME;
typedef void* PIDLIST_ABSOLUTE;
typedef const void* PCIDLIST_ABSOLUTE;
typedef UINT MMRESULT;

#define RGB(r, g, b) ((COLORREF)(((BYTE)(r) | ((WORD)((BYTE)(g)) << 8)) | (((DWORD)(BYTE)(b)) << 16)))

// --- window messages ----------------------------------------------------------------------
#define WM_NULL 0x0000
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_ENABLE 0x000A
#define WM_SETTEXT 0x000C
#define WM_GETTEXT 0x000D
#define WM_GETTEXTLENGTH 0x000E
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_SETTINGCHANGE 0x001A
#define WM_ACTIVATEAPP 0x001C
#define WM_CANCELMODE 0x001F
#define WM_SETCURSOR 0x0020
#define WM_MOUSEACTIVATE 0x0021
#define WM_GETMINMAXINFO 0x0024
#define WM_WINDOWPOSCHANGING 0x0046
#define WM_WINDOWPOSCHANGED 0x0047
#define WM_DISPLAYCHANGE 0x007E
#define WM_GETICON 0x007F
#define WM_STYLECHANGING 0x007C
#define WM_STYLECHANGED 0x007D
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCCALCSIZE 0x0083
#define WM_NCHITTEST 0x0084
#define WM_NCPAINT 0x0085
#define WM_NCACTIVATE 0x0086
#define WM_KEYFIRST 0x0100
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_SYSCHAR 0x0106
#define WM_KEYLAST 0x0109
#define WM_INITDIALOG 0x0110
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112
#define WM_TIMER 0x0113
#define WM_MOUSEFIRST 0x0200
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_LBUTTONDBLCLK 0x0203
#define WM_RBUTTONDOWN 0x0204
#define WM_RBUTTONUP 0x0205
#define WM_RBUTTONDBLCLK 0x0206
#define WM_MBUTTONDOWN 0x0207
#define WM_MBUTTONUP 0x0208
#define WM_MOUSEWHEEL 0x020A
#define WM_MOUSELAST 0x020E
#define WM_SIZING 0x0214
#define WM_CAPTURECHANGED 0x0215
#define WM_MOVING 0x0216
#define WM_ENTERSIZEMOVE 0x0231
#define WM_EXITSIZEMOVE 0x0232
#define WM_USER 0x0400
#define WM_APP 0x8000
#define WA_INACTIVE 0
#define WA_ACTIVE 1
#define WA_CLICKACTIVE 2
#define SIZE_RESTORED 0
#define SIZE_MINIMIZED 1
#define SIZE_MAXIMIZED 2
#define HTCLIENT 1
#define HTCAPTION 2
#define MK_LBUTTON 0x0001
#define MK_RBUTTON 0x0002
#define MK_SHIFT 0x0004
#define MK_CONTROL 0x0008
#define MK_MBUTTON 0x0010
#define WHEEL_DELTA 120
#define SC_CLOSE 0xF060
#define SC_KEYMENU 0xF100
#define SC_SCREENSAVE 0xF140
#define SC_MONITORPOWER 0xF170

// --- window styles and positions ------------------------------------------------------------
#define WS_OVERLAPPED 0x00000000L
#define WS_POPUP ((LONG)0x80000000)
#define WS_CHILD 0x40000000L
#define WS_MINIMIZE 0x20000000L
#define WS_VISIBLE 0x10000000L
#define WS_DISABLED 0x08000000L
#define WS_CLIPSIBLINGS 0x04000000L
#define WS_CLIPCHILDREN 0x02000000L
#define WS_MAXIMIZE 0x01000000L
#define WS_CAPTION 0x00C00000L
#define WS_BORDER 0x00800000L
#define WS_DLGFRAME 0x00400000L
#define WS_SYSMENU 0x00080000L
#define WS_THICKFRAME 0x00040000L
#define WS_MINIMIZEBOX 0x00020000L
#define WS_MAXIMIZEBOX 0x00010000L
#define WS_OVERLAPPEDWINDOW \
  (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)
#define WS_EX_DLGMODALFRAME 0x00000001L
#define WS_EX_TOPMOST 0x00000008L
#define WS_EX_WINDOWEDGE 0x00000100L
#define WS_EX_CLIENTEDGE 0x00000200L
#define WS_EX_STATICEDGE 0x00020000L
#define WS_EX_APPWINDOW 0x00040000L
#define CW_USEDEFAULT ((int)0x80000000)
#define GWL_WNDPROC (-4)
#define GWL_HINSTANCE (-6)
#define GWL_HWNDPARENT (-8)
#define GWL_ID (-12)
#define GWL_STYLE (-16)
#define GWL_EXSTYLE (-20)
#define GWL_USERDATA (-21)
#define GWLP_WNDPROC (-4)
#define GWLP_USERDATA (-21)
#define GCLP_HCURSOR (-12)
#define SW_HIDE 0
#define SW_SHOWNORMAL 1
#define SW_SHOWMINIMIZED 2
#define SW_SHOWMAXIMIZED 3
#define SW_MAXIMIZE 3
#define SW_SHOWNOACTIVATE 4
#define SW_SHOW 5
#define SW_MINIMIZE 6
#define SW_SHOWMINNOACTIVE 7
#define SW_SHOWNA 8
#define SW_RESTORE 9
#define SW_SHOWDEFAULT 10
#define SW_FORCEMINIMIZE 11
#define SWP_NOSIZE 0x0001
#define SWP_NOMOVE 0x0002
#define SWP_NOZORDER 0x0004
#define SWP_NOREDRAW 0x0008
#define SWP_NOACTIVATE 0x0010
#define SWP_FRAMECHANGED 0x0020
#define SWP_SHOWWINDOW 0x0040
#define SWP_HIDEWINDOW 0x0080
#define SWP_NOOWNERZORDER 0x0200
#define SWP_NOSENDCHANGING 0x0400
#define HWND_TOP ((HWND)0)
#define HWND_BOTTOM ((HWND)1)
#define HWND_TOPMOST ((HWND)(LONG_PTR)-1)
#define HWND_NOTOPMOST ((HWND)(LONG_PTR)-2)
#define GA_PARENT 1
#define GA_ROOT 2
#define GA_ROOTOWNER 3
#define PM_NOREMOVE 0x0000
#define PM_REMOVE 0x0001
#define PM_NOYIELD 0x0002
#define MONITOR_DEFAULTTONULL 0
#define MONITOR_DEFAULTTOPRIMARY 1
#define MONITOR_DEFAULTTONEAREST 2
#define MONITORINFOF_PRIMARY 1
#define ENUM_CURRENT_SETTINGS ((DWORD)-1)
#define ENUM_REGISTRY_SETTINGS ((DWORD)-2)
#define DM_BITSPERPEL 0x00040000L
#define DM_PELSWIDTH 0x00080000L
#define DM_PELSHEIGHT 0x00100000L
#define DM_DISPLAYFREQUENCY 0x00400000L
#define CDS_FULLSCREEN 0x00000004
#define DISP_CHANGE_SUCCESSFUL 0
#define DISP_CHANGE_FAILED (-1)
#define SM_CXSCREEN 0
#define SM_CYSCREEN 1
#define SM_CXVSCROLL 2
#define SM_CYHSCROLL 3
#define SM_CYCAPTION 4
#define SM_CXBORDER 5
#define SM_CYBORDER 6
#define SM_CXDLGFRAME 7
#define SM_CYDLGFRAME 8
#define SM_CXICON 11
#define SM_CYICON 12
#define SM_CXCURSOR 13
#define SM_CYCURSOR 14
#define SM_CYMENU 15
#define SM_CXFULLSCREEN 16
#define SM_CYFULLSCREEN 17
#define SM_MOUSEPRESENT 19
#define SM_SWAPBUTTON 23
#define SM_CXFRAME 32
#define SM_CYFRAME 33
#define SM_CMOUSEBUTTONS 43
#define SM_CXSMICON 49
#define SM_CYSMICON 50
#define SM_CXVIRTUALSCREEN 78
#define SM_CYVIRTUALSCREEN 79
#define SM_CMONITORS 80
#define IDOK 1
#define IDCANCEL 2
#define IDYES 6
#define IDNO 7
#define MB_OK 0x00000000L
#define MB_OKCANCEL 0x00000001L
#define MB_YESNO 0x00000004L
#define MB_ICONERROR 0x00000010L
#define MB_ICONWARNING 0x00000030L
#define MB_ICONINFORMATION 0x00000040L
#define MB_SETFOREGROUND 0x00010000L
#define MB_TOPMOST 0x00040000L
#define IMAGE_BITMAP 0
#define IMAGE_ICON 1
#define IMAGE_CURSOR 2
#define LR_DEFAULTCOLOR 0x0000
#define LR_MONOCHROME 0x0001
#define LR_LOADFROMFILE 0x0010
#define LR_DEFAULTSIZE 0x0040
#define LR_SHARED 0x8000
#define CF_TEXT 1
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((HANDLE)(LONG_PTR)-4)
#define CS_VREDRAW 0x0001
#define CS_HREDRAW 0x0002
#define CS_DBLCLKS 0x0008
#define CS_OWNDC 0x0020

// --- virtual keys --------------------------------------------------------------------------
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_CANCEL 0x03
#define VK_MBUTTON 0x04
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_SNAPSHOT 0x2C
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_LWIN 0x5B
#define VK_NUMPAD0 0x60
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_NUMLOCK 0x90
#define VK_SCROLL 0x91
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE
#define MAPVK_VK_TO_VSC 0
#define MAPVK_VSC_TO_VK 1
#define MAPVK_VK_TO_CHAR 2
#define INPUT_MOUSE 0
#define INPUT_KEYBOARD 1
#define KEYEVENTF_EXTENDEDKEY 0x0001
#define KEYEVENTF_KEYUP 0x0002
#define KEYEVENTF_SCANCODE 0x0008
#define MOUSEEVENTF_MOVE 0x0001
#define MOUSEEVENTF_LEFTDOWN 0x0002
#define MOUSEEVENTF_LEFTUP 0x0004
#define MOUSEEVENTF_RIGHTDOWN 0x0008
#define MOUSEEVENTF_RIGHTUP 0x0010
#define MOUSEEVENTF_MIDDLEDOWN 0x0020
#define MOUSEEVENTF_MIDDLEUP 0x0040
#define MOUSEEVENTF_WHEEL 0x0800

// --- GDI -------------------------------------------------------------------------------------
#define WHITE_BRUSH 0
#define LTGRAY_BRUSH 1
#define GRAY_BRUSH 2
#define BLACK_BRUSH 4
#define NULL_BRUSH 5
#define WHITE_PEN 6
#define BLACK_PEN 7
#define ANSI_VAR_FONT 12
#define SYSTEM_FONT 13
#define DEFAULT_GUI_FONT 17
#define OBJ_PEN 1
#define OBJ_BRUSH 2
#define OBJ_DC 3
#define OBJ_FONT 6
#define OBJ_BITMAP 7
#define DIB_RGB_COLORS 0
#define CBM_INIT 4
#define BI_RGB 0
#define BI_BITFIELDS 3
#define SRCCOPY 0x00CC0020
#define PATCOPY 0x00F00021
#define BLACKNESS 0x00000042
#define TRANSPARENT 1
#define OPAQUE 2
#define PS_SOLID 0
#define HORZRES 8
#define VERTRES 10
#define BITSPIXEL 12
#define PLANES 14
#define LOGPIXELSX 88
#define LOGPIXELSY 90
#define VREFRESH 116
#define DT_LEFT 0x0000
#define DT_CENTER 0x0001
#define DT_VCENTER 0x0004
#define DT_WORDBREAK 0x0010
#define DT_SINGLELINE 0x0020
#define DT_CALCRECT 0x0400
#define COLOR_WINDOW 5
#define COLOR_BTNFACE 15
#define CSIDL_PERSONAL 0x0005
#define CSIDL_APPDATA 0x001A
#define CSIDL_LOCAL_APPDATA 0x001C
#define CSIDL_COMMON_APPDATA 0x0023
#define TIMERR_NOERROR 0
#define TIME_MS 1

// --- USER32 functions (platform/win32/user.cpp) ----------------------------------------------
ATOM RegisterClassExA(const WNDCLASSEXA* wc);
BOOL GetClassInfoExA(HINSTANCE inst, LPCSTR name, LPWNDCLASSEXA out);
int GetClassNameA(HWND h, LPSTR out, int size);
ULONG_PTR SetClassLongPtrW(HWND h, int index, LONG_PTR value);
HWND CreateWindowExA(DWORD exStyle, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int cx, int cy, HWND parent,
                     HMENU menu, HINSTANCE inst, LPVOID param);
BOOL DestroyWindow(HWND h);
LRESULT DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l);
LRESULT CallWindowProcA(WNDPROC proc, HWND h, UINT m, WPARAM w, LPARAM l);
LRESULT DefMDIChildProcA(HWND h, UINT m, WPARAM w, LPARAM l);
LONG SetWindowLongA(HWND h, int index, LONG value);
LONG GetWindowLongA(HWND h, int index);
LONG_PTR SetWindowLongPtrA(HWND h, int index, LONG_PTR value);
LONG_PTR GetWindowLongPtrA(HWND h, int index);
BOOL GetMessageA(LPMSG msg, HWND h, UINT min, UINT max);
BOOL PeekMessageA(LPMSG msg, HWND h, UINT min, UINT max, UINT remove);
BOOL TranslateMessage(const MSG* msg);
LRESULT DispatchMessageA(const MSG* msg);
int TranslateAcceleratorA(HWND h, HACCEL accel, LPMSG msg);
BOOL PostMessageA(HWND h, UINT m, WPARAM w, LPARAM l);
BOOL PostThreadMessageA(DWORD thread, UINT m, WPARAM w, LPARAM l);
void PostQuitMessage(int code);
LRESULT SendMessageA(HWND h, UINT m, WPARAM w, LPARAM l);
LRESULT SendMessageTimeoutA(HWND h, UINT m, WPARAM w, LPARAM l, UINT flags, UINT timeout, PDWORD_PTR result);
UINT RegisterWindowMessageA(LPCSTR name);
LONG GetMessageTime();
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC proc);
BOOL KillTimer(HWND h, UINT_PTR id);
BOOL ShowWindow(HWND h, int cmd);
BOOL UpdateWindow(HWND h);
BOOL EnableWindow(HWND h, BOOL enable);
BOOL IsWindowEnabled(HWND h);
BOOL IsWindow(HWND h);
BOOL IsWindowVisible(HWND h);
BOOL IsIconic(HWND h);
BOOL IsZoomed(HWND h);
BOOL SetWindowTextA(HWND h, LPCSTR text);
int GetWindowTextA(HWND h, LPSTR out, int size);
BOOL SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags);
BOOL MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL repaint);
BOOL GetWindowRect(HWND h, LPRECT out);
BOOL GetClientRect(HWND h, LPRECT out);
BOOL AdjustWindowRect(LPRECT r, DWORD style, BOOL menu);
BOOL AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD exStyle);
BOOL ClientToScreen(HWND h, LPPOINT p);
BOOL ScreenToClient(HWND h, LPPOINT p);
int MapWindowPoints(HWND from, HWND to, LPPOINT p, UINT n);
HWND WindowFromPoint(POINT p);
BOOL InvalidateRect(HWND h, const RECT* r, BOOL erase);
BOOL ValidateRect(HWND h, const RECT* r);
BOOL GetUpdateRect(HWND h, LPRECT r, BOOL erase);
BOOL SetMenu(HWND h, HMENU menu);
HWND SetParent(HWND h, HWND parent);
HWND GetParent(HWND h);
HWND GetAncestor(HWND h, UINT flags);
HWND GetForegroundWindow();
BOOL SetForegroundWindow(HWND h);
HWND GetActiveWindow();
HWND SetActiveWindow(HWND h);
HWND GetFocus();
HWND SetFocus(HWND h);
HWND GetDesktopWindow();
HWND FindWindowA(LPCSTR cls, LPCSTR name);
HWND FindWindowExA(HWND parent, HWND after, LPCSTR cls, LPCSTR name);
DWORD GetWindowThreadProcessId(HWND h, LPDWORD process);
BOOL EnumChildWindows(HWND parent, WNDENUMPROC fn, LPARAM l);
HANDLE GetPropA(HWND h, LPCSTR name);
BOOL SetPropA(HWND h, LPCSTR name, HANDLE value);
HANDLE RemovePropA(HWND h, LPCSTR name);
int ShowCursor(BOOL show);
HCURSOR SetCursor(HCURSOR c);
BOOL GetCursorPos(LPPOINT p);
BOOL SetCursorPos(int x, int y);
BOOL ClipCursor(const RECT* r);
HWND SetCapture(HWND h);
BOOL ReleaseCapture();
SHORT GetKeyState(int vk);
SHORT GetAsyncKeyState(int vk);
BOOL SetKeyboardState(LPBYTE state);
BOOL GetKeyboardState(LPBYTE state);
UINT MapVirtualKeyW(UINT code, UINT type);
UINT MapVirtualKeyA(UINT code, UINT type);
UINT SendInput(UINT n, LPINPUT inputs, int size);
UINT GetDoubleClickTime();
int GetSystemMetrics(int index);
DWORD GetSysColor(int index);
HMONITOR MonitorFromWindow(HWND h, DWORD flags);
HMONITOR MonitorFromPoint(POINT p, DWORD flags);
BOOL GetMonitorInfoA(HMONITOR m, LPMONITORINFO out);
BOOL GetMonitorInfoW(HMONITOR m, LPMONITORINFO out);
BOOL EnumDisplaySettingsA(LPCSTR device, DWORD mode, LPDEVMODEA out);
BOOL EnumDisplaySettingsW(LPCWSTR device, DWORD mode, LPDEVMODEW out);
LONG ChangeDisplaySettingsExA(LPCSTR device, LPDEVMODEA mode, HWND h, DWORD flags, LPVOID param);
int MessageBoxA(HWND h, LPCSTR text, LPCSTR caption, UINT type);
BOOL OpenClipboard(HWND h);
BOOL EmptyClipboard();
BOOL CloseClipboard();
HANDLE SetClipboardData(UINT format, HANDLE data);
HICON LoadIconA(HINSTANCE inst, LPCSTR name);
HCURSOR LoadCursorA(HINSTANCE inst, LPCSTR name);
HANDLE LoadImageA(HINSTANCE inst, LPCSTR name, UINT type, int cx, int cy, UINT flags);
int LookupIconIdFromDirectoryEx(PBYTE dir, BOOL icon, int cx, int cy, UINT flags);
HICON CreateIconFromResourceEx(PBYTE data, DWORD size, BOOL icon, DWORD version, int cx, int cy, UINT flags);
HICON CreateIconIndirect(PICONINFO info);
BOOL DestroyCursor(HCURSOR c);
INT_PTR DialogBoxIndirectParamA(HINSTANCE inst, const DLGTEMPLATE* t, HWND parent, DLGPROC proc, LPARAM param);
HWND CreateDialogIndirectParamA(HINSTANCE inst, const DLGTEMPLATE* t, HWND parent, DLGPROC proc, LPARAM param);
BOOL EndDialog(HWND h, INT_PTR result);
HWND GetDlgItem(HWND h, int id);
BOOL SetDlgItemTextA(HWND h, int id, LPCSTR text);
BOOL GetScrollRange(HWND h, int bar, LPINT min, LPINT max);
int GetScrollPos(HWND h, int bar);
int SetScrollPos(HWND h, int bar, int pos, BOOL redraw);
BOOL PtInRect(const RECT* r, POINT p);
int MulDiv(int a, int b, int c);
BOOL SetProcessDPIAware();
BOOL SetProcessDpiAwarenessContext(HANDLE context);
void DisableProcessWindowsGhosting();

// --- GDI32 ------------------------------------------------------------------------------------
HDC GetDC(HWND h);
int ReleaseDC(HWND h, HDC dc);
HDC BeginPaint(HWND h, LPPAINTSTRUCT ps);
BOOL EndPaint(HWND h, const PAINTSTRUCT* ps);
int FillRect(HDC dc, const RECT* r, HBRUSH brush);
BOOL DrawFocusRect(HDC dc, const RECT* r);
int DrawTextExA(HDC dc, LPSTR text, int n, LPRECT r, UINT format, LPDRAWTEXTPARAMS params);
HGDIOBJ GetStockObject(int which);
HGDIOBJ SelectObject(HDC dc, HGDIOBJ o);
BOOL DeleteObject(HGDIOBJ o);
int GetObjectA(HGDIOBJ o, int size, LPVOID out);
DWORD GetObjectType(HGDIOBJ o);
HDC CreateCompatibleDC(HDC dc);
BOOL DeleteDC(HDC dc);
HBITMAP CreateBitmap(int cx, int cy, UINT planes, UINT bits, const void* data);
HBITMAP CreateDIBitmap(HDC dc, const BITMAPINFOHEADER* h, DWORD init, const void* bits, const BITMAPINFO* bi,
                       UINT usage);
HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO* bi, UINT usage, void** bits, HANDLE section, DWORD offset);
HBRUSH CreateSolidBrush(COLORREF c);
HBRUSH CreatePatternBrush(HBITMAP b);
HPEN CreatePen(int style, int width, COLORREF c);
int GetDeviceCaps(HDC dc, int index);
BOOL SetDeviceGammaRamp(HDC dc, LPVOID ramp);
BOOL BitBlt(HDC dst, int x, int y, int cx, int cy, HDC src, int sx, int sy, DWORD rop);
BOOL PatBlt(HDC dc, int x, int y, int cx, int cy, DWORD rop);
COLORREF SetTextColor(HDC dc, COLORREF c);
COLORREF SetBkColor(HDC dc, COLORREF c);
int SetBkMode(HDC dc, int mode);
BOOL TextOutA(HDC dc, int x, int y, LPCSTR s, int n);
BOOL ExtTextOutA(HDC dc, int x, int y, UINT options, const RECT* r, LPCSTR s, UINT n, const INT* dx);
BOOL GetTextExtentPoint32A(HDC dc, LPCSTR s, int n, LPSIZE out);
BOOL MoveToEx(HDC dc, int x, int y, LPPOINT old);
BOOL LineTo(HDC dc, int x, int y);

// --- WINMM, VERSION, SHELL32, IMM32, OLE32, more KERNEL32 ------------------------------------------
DWORD timeGetTime();
MMRESULT timeGetSystemTime(LPMMTIME t, UINT size);
MMRESULT timeBeginPeriod(UINT ms);
MMRESULT timeEndPeriod(UINT ms);
DWORD GetFileVersionInfoSizeA(LPCSTR file, LPDWORD handle);
BOOL GetFileVersionInfoA(LPCSTR file, DWORD handle, DWORD size, LPVOID data);
BOOL VerQueryValueA(LPCVOID block, LPCSTR sub, LPVOID* out, PUINT size);
HRESULT SHGetSpecialFolderLocation(HWND h, int folder, PIDLIST_ABSOLUTE* out);
BOOL SHGetPathFromIDListA(PCIDLIST_ABSOLUTE id, LPSTR out);
BOOL SHGetSpecialFolderPathA(HWND h, LPSTR out, int folder, BOOL create);
UINT ILGetSize(PCIDLIST_ABSOLUTE id);
void CoTaskMemFree(LPVOID p);
HINSTANCE ShellExecuteA(HWND h, LPCSTR op, LPCSTR file, LPCSTR params, LPCSTR dir, INT show);
HIMC ImmAssociateContext(HWND h, HIMC imc);
LPWSTR* CommandLineToArgvW(LPCWSTR cmd, int* argc);
LPWSTR GetCommandLineW();
HLOCAL LocalFree(HLOCAL p);
HGLOBAL GlobalAlloc(UINT flags, SIZE_T n);
LPVOID GlobalLock(HGLOBAL h);
BOOL GlobalUnlock(HGLOBAL h);
HGLOBAL GlobalFree(HGLOBAL h);
BOOL GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out);
BOOL GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out);
HANDLE CreateWaitableTimerW(LPSECURITY_ATTRIBUTES sa, BOOL manual, LPCWSTR name);

namespace t3r::win32 {
// The platform's window (the screen): its size in pixels.
void SetScreenSize(int width, int height);
void ScreenSize(int* width, int* height);
// The monitor's, where the platform's window can be smaller than it (a
// desktop): the sizes the game can choose from go up to it.
void SetDesktopSize(int width, int height);
// Whether the game keeps the pointer inside its window (ClipCursor).
bool PointerClipped();
// The game's top-level window (drawn to the platform's window).
HWND MainWindow();
// The platform's window for drawing (Android: its ANativeWindow), null while
// the app has none (in the background). Taking it away (null) waits, for a
// second at most, until the renderer has let go of it (DrawingTo).
void SetNativeWindow(void* window);
void* NativeWindow();
// The window, once there is one (the app started behind the lock screen).
void* WaitNativeWindow();
// The renderer's side: the window it draws to from now on (null: none).
void DrawingTo(void* window);
// Input from the platform, sent to the game's window as Windows would: keys
// by virtual key code, the pointer in screen pixels.
void PostKey(int vk, bool down);
void PostChar(unsigned ch);
// The platform sends all typed text itself (PostChar): key presses then make
// no characters but the control ones.
void SetPlatformText(bool on);
void PostPointer(int x, int y);
void PostMouseButton(int button, bool down);  // 0 left, 1 right, 2 middle
void PostWheel(int delta);
// Relative mouse motion (DirectInput's mouse; the pointer does not move).
void PostMouseMotion(int dx, int dy);
// The app gaining or losing the screen (WM_ACTIVATEAPP and friends).
void PostActivate(bool active);
void PostClose();
// Something drawn over the game (Android's touch controls): triangles, three
// vertices each, in screen pixels, with ARGB colours (alpha blended). The
// source fills up to `max` vertices and returns how many it wrote; the
// renderer asks once a frame.
struct OverlayVertex {
  float x, y;
  uint32_t color;
};
using OverlaySource = size_t (*)(OverlayVertex* out, size_t max);
void SetOverlaySource(OverlaySource source);
size_t Overlay(OverlayVertex* out, size_t max);
// Functions of a statically linked "DLL", for LoadLibrary and GetProcAddress
// (the renderer's d3d8.dll, the sound's dsound.dll).
void RegisterProc(const char* dll, const char* name, void* fn);
}  // namespace t3r::win32
