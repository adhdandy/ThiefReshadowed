// The smaller DLLs for the 64-bit host: GDI32, WINMM, VERSION, SHELL32,
// IMM32, COMCTL32, COMDLG32. Over the 64-bit Windows API; structures with
// pointers are converted, the rest are shared with guest memory.
#include <windows.h>
#include <imm.h>
#include <mmsystem.h>
#include <shlobj.h>

#include "common/log.h"
#include "hle/hle.h"

namespace t3r::hle {
namespace {

template <typename T = HANDLE>
T H(uint32_t h) {
  return reinterpret_cast<T>(static_cast<intptr_t>(static_cast<int32_t>(h)));
}
uint32_t G(const void* h) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h)); }
template <typename T>
T* P(uint32_t a) {
  return a ? reinterpret_cast<T*>(T3R_PTR(a)) : nullptr;
}
HDC Dc(uint32_t h) { return H<HDC>(h); }

// IMalloc for SHGetMalloc: a guest object whose methods are thunks over the
// process heap.
uint32_t GuestMalloc() {
  static const uint32_t object = [] {
    const Handler methods[] = {
        [](Ctx*, Args) -> uint32_t { return 0x80004002u; },                // QueryInterface: E_NOINTERFACE
        [](Ctx*, Args) -> uint32_t { return 1; },                          // AddRef
        [](Ctx*, Args) -> uint32_t { return 1; },                          // Release
        [](Ctx*, Args a) -> uint32_t { return GuestAlloc(a[1]); },         // Alloc
        [](Ctx*, Args a) -> uint32_t { return HeapReAlloc(ProcessHeap(), 0, a[1], a[2]); },  // Realloc
        [](Ctx*, Args a) -> uint32_t { GuestFree(a[1]); return 0; },       // Free
        [](Ctx*, Args a) -> uint32_t { return HeapSize(ProcessHeap(), a[1]); },  // GetSize
        [](Ctx*, Args) -> uint32_t { return static_cast<uint32_t>(-1); },  // DidAlloc
        [](Ctx*, Args) -> uint32_t { return 0; },                          // HeapMinimize
    };
    const int argBytes[] = {12, 4, 4, 8, 12, 8, 8, 8, 4};
    const uint32_t vtable = GuestAlloc(sizeof methods / sizeof *methods * 4);
    for (uint32_t i = 0; i < std::size(methods); ++i)
      W32(vtable + 4 * i, NewThunk("IMalloc", argBytes[i], methods[i]));
    const uint32_t obj = GuestAlloc(4);
    W32(obj, vtable);
    return obj;
  }();
  return object;
}

}  // namespace

// --- GDI32 -------------------------------------------------------------------------
HLE_IMPORT(GDI32, CreateDIBitmap, 6) {
  return G(CreateDIBitmap(Dc(a[0]), P<BITMAPINFOHEADER>(a[1]), a[2], P<void>(a[3]), P<BITMAPINFO>(a[4]), a[5]));
}
HLE_IMPORT(GDI32, CreateBitmap, 5) {
  return G(CreateBitmap(static_cast<int>(a[0]), static_cast<int>(a[1]), a[2], a[3], P<void>(a[4])));
}
HLE_IMPORT(GDI32, CreateCompatibleDC, 1) { return G(CreateCompatibleDC(Dc(a[0]))); }
HLE_IMPORT(GDI32, DeleteDC, 1) { return DeleteDC(Dc(a[0])); }
HLE_IMPORT(GDI32, CreateSolidBrush, 1) { return G(CreateSolidBrush(a[0])); }
HLE_IMPORT(GDI32, CreatePatternBrush, 1) { return G(CreatePatternBrush(H<HBITMAP>(a[0]))); }
HLE_IMPORT(GDI32, CreatePen, 3) { return G(CreatePen(static_cast<int>(a[0]), static_cast<int>(a[1]), a[2])); }
HLE_IMPORT(GDI32, GetStockObject, 1) { return G(GetStockObject(static_cast<int>(a[0]))); }
HLE_IMPORT(GDI32, SelectObject, 2) { return G(SelectObject(Dc(a[0]), H<HGDIOBJ>(a[1]))); }
HLE_IMPORT(GDI32, DeleteObject, 1) { return DeleteObject(H<HGDIOBJ>(a[0])); }
HLE_IMPORT(GDI32, GetObjectA, 3) {
  if (!a[2]) {
    const int n = GetObjectA(H<HGDIOBJ>(a[0]), 0, nullptr);
    return static_cast<uint32_t>(n == sizeof(BITMAP) ? 24 : n);
  }
  if (GetObjectType(H<HGDIOBJ>(a[0])) == OBJ_BITMAP) {
    BITMAP bm{};
    if (!GetObjectA(H<HGDIOBJ>(a[0]), sizeof bm, &bm)) return 0;
    const uint32_t g = a[2];
    W32(g, bm.bmType);
    W32(g + 4, bm.bmWidth);
    W32(g + 8, bm.bmHeight);
    W32(g + 12, bm.bmWidthBytes);
    W16(g + 16, bm.bmPlanes);
    W16(g + 18, bm.bmBitsPixel);
    W32(g + 20, 0);  // bmBits: not in guest memory
    return 24;
  }
  return static_cast<uint32_t>(GetObjectA(H<HGDIOBJ>(a[0]), static_cast<int>(a[1]), P<void>(a[2])));
}
HLE_IMPORT(GDI32, SetBkMode, 2) { return static_cast<uint32_t>(SetBkMode(Dc(a[0]), static_cast<int>(a[1]))); }
HLE_IMPORT(GDI32, SetBkColor, 2) { return SetBkColor(Dc(a[0]), a[1]); }
HLE_IMPORT(GDI32, SetTextColor, 2) { return SetTextColor(Dc(a[0]), a[1]); }
HLE_IMPORT(GDI32, TextOutA, 5) {
  return TextOutA(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), a.str(3), static_cast<int>(a[4]));
}
HLE_IMPORT(GDI32, ExtTextOutA, 8) {
  return ExtTextOutA(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), a[3], P<RECT>(a[4]), a.str(5), a[6],
                     P<INT>(a[7]));
}
HLE_IMPORT(GDI32, GetTextExtentPoint32A, 4) {
  return GetTextExtentPoint32A(Dc(a[0]), a.str(1), static_cast<int>(a[2]), P<SIZE>(a[3]));
}
HLE_IMPORT(GDI32, BitBlt, 9) {
  return BitBlt(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), static_cast<int>(a[3]),
                static_cast<int>(a[4]), Dc(a[5]), static_cast<int>(a[6]), static_cast<int>(a[7]), a[8]);
}
HLE_IMPORT(GDI32, PatBlt, 6) {
  return PatBlt(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), static_cast<int>(a[3]),
                static_cast<int>(a[4]), a[5]);
}
HLE_IMPORT(GDI32, MoveToEx, 4) {
  return MoveToEx(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2]), P<POINT>(a[3]));
}
HLE_IMPORT(GDI32, LineTo, 3) { return LineTo(Dc(a[0]), static_cast<int>(a[1]), static_cast<int>(a[2])); }
HLE_IMPORT(GDI32, GetDeviceCaps, 2) { return static_cast<uint32_t>(GetDeviceCaps(Dc(a[0]), static_cast<int>(a[1]))); }
HLE_IMPORT(GDI32, SetDeviceGammaRamp, 2) { return SetDeviceGammaRamp(Dc(a[0]), P<void>(a[1])); }

// --- WINMM -------------------------------------------------------------------------
HLE_IMPORT(WINMM, timeBeginPeriod, 1) { return timeBeginPeriod(a[0]); }
HLE_IMPORT(WINMM, timeGetTime, 0) { return timeGetTime(); }
HLE_IMPORT(WINMM, timeGetSystemTime, 2) { return timeGetSystemTime(P<MMTIME>(a[0]), a[1]); }

// --- VERSION -----------------------------------------------------------------------
HLE_IMPORT(VERSION, GetFileVersionInfoSizeA, 2) { return GetFileVersionInfoSizeA(a.str(0), P<DWORD>(a[1])); }
HLE_IMPORT(VERSION, GetFileVersionInfoA, 4) { return GetFileVersionInfoA(a.str(0), a[1], a[2], P<void>(a[3])); }
HLE_IMPORT(VERSION, VerQueryValueA, 4) {
  void* out = nullptr;
  UINT len = 0;
  const BOOL ok = VerQueryValueA(P<void>(a[0]), a.str(1), &out, &len);
  // The result points into the block, which is in guest memory.
  if (a[2]) W32(a[2], ok && out ? a[0] + static_cast<uint32_t>(static_cast<uint8_t*>(out) - P<uint8_t>(a[0])) : 0);
  if (a[3]) W32(a[3], len);
  return ok;
}

// --- SHELL32 -----------------------------------------------------------------------
HLE_IMPORT(SHELL32, ShellExecuteA, 6) {
  T3R_LOG("refused ShellExecuteA(%s, %s)", a.str(2) ? a.str(2) : "", a.str(3) ? a.str(3) : "");
  return 2;  // SE_ERR_FNF
}
HLE_IMPORT(SHELL32, ShellExecuteExA, 1) {
  T3R_LOG("refused ShellExecuteExA");
  SetLastError(ERROR_ACCESS_DENIED);
  return 0;
}
HLE_IMPORT(SHELL32, SHGetSpecialFolderPathA, 4) {
  return SHGetSpecialFolderPathA(H<HWND>(a[0]), P<char>(a[1]), static_cast<int>(a[2]), a[3]);
}
HLE_IMPORT(SHELL32, SHGetSpecialFolderLocation, 3) {
  PIDLIST_ABSOLUTE pidl = nullptr;
  const HRESULT hr = SHGetSpecialFolderLocation(H<HWND>(a[0]), static_cast<int>(a[1]), &pidl);
  uint32_t g = 0;
  if (SUCCEEDED(hr) && pidl) {
    const UINT size = ILGetSize(pidl);  // the item IDs hold no pointers
    g = GuestAlloc(size);
    std::memcpy(T3R_PTR(g), pidl, size);
    CoTaskMemFree(pidl);
  }
  W32(a[2], g);
  return static_cast<uint32_t>(hr);
}
HLE_IMPORT(SHELL32, SHGetPathFromIDListA, 2) {
  return SHGetPathFromIDListA(reinterpret_cast<PCIDLIST_ABSOLUTE>(P<void>(a[0])), P<char>(a[1]));
}
HLE_IMPORT(SHELL32, SHGetMalloc, 1) {
  W32(a[0], GuestMalloc());
  return 0;
}

// --- IMM32, COMCTL32, COMDLG32 --------------------------------------------------
HLE_IMPORT(IMM32, ImmAssociateContext, 2) {
  return G(ImmAssociateContext(H<HWND>(a[0]), H<HIMC>(a[1])));
}
HLE_ORDINAL(COMCTL32, 17, 0) { return 0; }  // InitCommonControls: nothing to do
HLE_IMPORT(comdlg32, ChooseColorA, 1) {
  T3R_LOG("ChooseColorA: not supported");
  return 0;
}

}  // namespace t3r::hle
