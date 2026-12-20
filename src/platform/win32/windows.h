#pragma once
// The part of the Windows API the 64-bit host (src/hle) uses, for platforms
// that are not Windows (Android first): types, constants and the functions,
// implemented in src/platform/win32/*.cpp over POSIX and the platform's own
// APIs. This folder is on the include path only there, so the host's
// `#include <windows.h>` (and <dsound.h>, <dinput.h>, ...) finds these.
//
// Types keep Windows' sizes on an LP64 platform: LONG and DWORD are 32 bits.
// wchar_t is 32 bits here, so the host's own wide strings (paths, t3r.ini)
// are wchar_t as on Windows, but the guest's UTF-16 is WCHAR16 (char16_t).
#define T3R_WIN32_COMPAT 1

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <strings.h>

#define WINAPI
#define APIENTRY
#define CALLBACK
#define STDMETHODCALLTYPE
#define __stdcall
#define __cdecl
#define FAR
#define NEAR
#define CONST const
#define IN
#define OUT
#define OPTIONAL
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif

typedef int BOOL;
typedef unsigned char BYTE, UCHAR, BOOLEAN;
typedef uint16_t WORD, USHORT, ATOM, LANGID;
typedef int16_t SHORT;
typedef uint32_t DWORD, UINT, ULONG, LCID, COLORREF, LCTYPE, CALID;
typedef int32_t LONG, INT, HRESULT, LSTATUS;
typedef uint64_t DWORDLONG, ULONGLONG, DWORD64, QWORD;
typedef int64_t LONGLONG;
typedef float FLOAT;
typedef char CHAR;
typedef wchar_t WCHAR;
typedef char16_t WCHAR16;
typedef intptr_t INT_PTR, LONG_PTR, LPARAM, LRESULT;
typedef uintptr_t UINT_PTR, ULONG_PTR, DWORD_PTR, WPARAM, SIZE_T;
typedef DWORD_PTR* PDWORD_PTR;
typedef intptr_t SSIZE_T;
typedef void VOID;
typedef void *PVOID, *LPVOID, *HANDLE;
typedef const void* LPCVOID;
typedef char *LPSTR, *PSTR, *LPCH, *PCH;
typedef const char *LPCSTR, *PCSTR;
typedef wchar_t *LPWSTR, *PWSTR, *LPWCH;
typedef const wchar_t *LPCWSTR, *PCWSTR;
typedef BYTE *LPBYTE, *PBYTE;
typedef DWORD *LPDWORD, *PDWORD;
typedef LONG *LPLONG, *PLONG;
typedef BOOL *LPBOOL, *PBOOL;
typedef WORD *LPWORD, *PWORD;
typedef UINT* PUINT;
typedef int* LPINT;
typedef HANDLE *PHANDLE, *LPHANDLE;
typedef HANDLE HMODULE, HINSTANCE, HWND, HDC, HGDIOBJ, HBITMAP, HBRUSH, HPEN, HFONT, HICON, HCURSOR, HMENU,
    HACCEL, HGLOBAL, HLOCAL, HKEY, HMONITOR, HIMC, HRGN, HPALETTE, HRSRC, HDROP, HKL, HDESK;
typedef HKEY* PHKEY;
typedef LONG_PTR (*FARPROC)();
typedef DWORD ACCESS_MASK, REGSAM;

#define MAKEWORD(a, b) ((WORD)(((BYTE)((a) & 0xff)) | ((WORD)((BYTE)((b) & 0xff))) << 8))
#define MAKELONG(a, b) ((LONG)(((WORD)((a) & 0xffff)) | ((DWORD)((WORD)((b) & 0xffff))) << 16))
#define LOWORD(l) ((WORD)(((DWORD_PTR)(l)) & 0xffff))
#define HIWORD(l) ((WORD)((((DWORD_PTR)(l)) >> 16) & 0xffff))
#define LOBYTE(w) ((BYTE)(((DWORD_PTR)(w)) & 0xff))
#define HIBYTE(w) ((BYTE)((((DWORD_PTR)(w)) >> 8) & 0xff))
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#define MAKELPARAM(l, h) ((LPARAM)(DWORD)MAKELONG(l, h))
#define MAKEWPARAM(l, h) ((WPARAM)(DWORD)MAKELONG(l, h))
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MAX_PATH 260
#define INFINITE 0xFFFFFFFFu
#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)
#define IS_INTRESOURCE(r) ((((ULONG_PTR)(r)) >> 16) == 0)
#define MAKEINTRESOURCEA(i) ((LPSTR)((ULONG_PTR)((WORD)(i))))
#define MAKEINTRESOURCEW(i) ((LPWSTR)((ULONG_PTR)((WORD)(i))))
#define UNREFERENCED_PARAMETER(p) (void)(p)
#define YieldProcessor() ((void)0)
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#define MAKE_HRESULT(sev, fac, code) \
  ((HRESULT)(((unsigned long)(sev) << 31) | ((unsigned long)(fac) << 16) | ((unsigned long)(code))))
#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define CLASS_E_NOAGGREGATION ((HRESULT)0x80040110)

inline int _stricmp(const char* a, const char* b) { return strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a, b, n); }
#define stricmp _stricmp
#define strnicmp _strnicmp
#define lstrlenA(s) ((int)strlen(s))
#define lstrcpyA strcpy
#define lstrcmpiA _stricmp
#define wsprintfA sprintf

// --- structures ----------------------------------------------------------------
typedef union _LARGE_INTEGER {
  struct {
    DWORD LowPart;
    LONG HighPart;
  };
  struct {
    DWORD LowPart;
    LONG HighPart;
  } u;
  LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;
typedef union _ULARGE_INTEGER {
  struct {
    DWORD LowPart;
    DWORD HighPart;
  };
  ULONGLONG QuadPart;
} ULARGE_INTEGER, *PULARGE_INTEGER;
typedef struct _FILETIME {
  DWORD dwLowDateTime, dwHighDateTime;
} FILETIME, *PFILETIME, *LPFILETIME;
typedef struct _SYSTEMTIME {
  WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
} SYSTEMTIME, *PSYSTEMTIME, *LPSYSTEMTIME;
typedef struct _TIME_ZONE_INFORMATION {
  LONG Bias;
  WCHAR16 StandardName[32];
  SYSTEMTIME StandardDate;
  LONG StandardBias;
  WCHAR16 DaylightName[32];
  SYSTEMTIME DaylightDate;
  LONG DaylightBias;
} TIME_ZONE_INFORMATION, *LPTIME_ZONE_INFORMATION;
typedef struct _WIN32_FIND_DATAA {
  DWORD dwFileAttributes;
  FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
  DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1;
  CHAR cFileName[MAX_PATH];
  CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA, *LPWIN32_FIND_DATAA;
static_assert(sizeof(WIN32_FIND_DATAA) == 320, "guest layout");
typedef struct _OVERLAPPED {
  ULONG_PTR Internal, InternalHigh;
  DWORD Offset, OffsetHigh;
  HANDLE hEvent;
} OVERLAPPED, *LPOVERLAPPED;
typedef struct _SECURITY_ATTRIBUTES {
  DWORD nLength;
  LPVOID lpSecurityDescriptor;
  BOOL bInheritHandle;
} SECURITY_ATTRIBUTES, *LPSECURITY_ATTRIBUTES;
typedef struct _OFSTRUCT {
  BYTE cBytes, fFixedDisk;
  WORD nErrCode, Reserved1, Reserved2;
  CHAR szPathName[128];
} OFSTRUCT, *LPOFSTRUCT;
typedef struct _CPINFO {
  UINT MaxCharSize;
  BYTE DefaultChar[2];
  BYTE LeadByte[12];
} CPINFO, *LPCPINFO;
typedef struct _MEMORYSTATUS {
  DWORD dwLength, dwMemoryLoad;
  SIZE_T dwTotalPhys, dwAvailPhys, dwTotalPageFile, dwAvailPageFile, dwTotalVirtual, dwAvailVirtual;
} MEMORYSTATUS;
typedef struct _MEMORYSTATUSEX {
  DWORD dwLength, dwMemoryLoad;
  DWORDLONG ullTotalPhys, ullAvailPhys, ullTotalPageFile, ullAvailPageFile, ullTotalVirtual, ullAvailVirtual,
      ullAvailExtendedVirtual;
} MEMORYSTATUSEX, *LPMEMORYSTATUSEX;
typedef struct _SYSTEM_INFO {
  WORD wProcessorArchitecture, wReserved;
  DWORD dwPageSize;
  LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
  DWORD_PTR dwActiveProcessorMask;
  DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
  WORD wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;
// The host's critical sections: not the guest's 24-byte layout (kernel32.cpp
// keeps a pointer to one of these in the guest's).
struct T3rCriticalSection;
typedef struct _CRITICAL_SECTION {
  T3rCriticalSection* impl;
} CRITICAL_SECTION, *LPCRITICAL_SECTION;
typedef struct _GUID {
  uint32_t Data1;
  uint16_t Data2, Data3;
  uint8_t Data4[8];
} GUID, IID, CLSID, *LPGUID;
typedef const GUID *LPCGUID, *REFGUID_PTR;
typedef const GUID& REFGUID;
typedef const GUID& REFIID;
typedef const GUID& REFCLSID;
inline bool operator==(const GUID& a, const GUID& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
inline bool operator!=(const GUID& a, const GUID& b) { return !(a == b); }
#define IsEqualGUID(a, b) ((a) == (b))
#define IsEqualIID(a, b) ((a) == (b))
#define DEFINE_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
  inline constexpr GUID name = {l, w1, w2, {b1, b2, b3, b4, b5, b6, b7, b8}}

// COM's base interface (the vtable layout matches Windows': pure virtuals,
// single inheritance).
struct IUnknown {
  virtual HRESULT QueryInterface(REFIID iid, void** out) = 0;
  virtual ULONG AddRef() = 0;
  virtual ULONG Release() = 0;
};
typedef IUnknown* LPUNKNOWN;
DEFINE_GUID(IID_IUnknown, 0x00000000, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
#define STDMETHOD(m) virtual HRESULT m
#define STDMETHOD_(t, m) virtual t m
#define PURE = 0

// --- constants: errors -------------------------------------------------------------
#define ERROR_SUCCESS 0L
#define NO_ERROR 0L
#define ERROR_INVALID_FUNCTION 1L
#define ERROR_FILE_NOT_FOUND 2L
#define ERROR_PATH_NOT_FOUND 3L
#define ERROR_TOO_MANY_OPEN_FILES 4L
#define ERROR_ACCESS_DENIED 5L
#define ERROR_INVALID_HANDLE 6L
#define ERROR_NOT_ENOUGH_MEMORY 8L
#define ERROR_NO_MORE_FILES 18L
#define ERROR_HANDLE_EOF 38L
#define ERROR_NOT_SUPPORTED 50L
#define ERROR_FILE_EXISTS 80L
#define ERROR_INVALID_PARAMETER 87L
#define ERROR_INSUFFICIENT_BUFFER 122L
#define ERROR_MOD_NOT_FOUND 126L
#define ERROR_PROC_NOT_FOUND 127L
#define ERROR_DIR_NOT_EMPTY 145L
#define ERROR_ALREADY_EXISTS 183L
#define ERROR_MORE_DATA 234L
#define ERROR_NO_MORE_ITEMS 259L
#define ERROR_CLASS_ALREADY_EXISTS 1410L
#define ERROR_TIMEOUT 1460L

// --- constants: files ----------------------------------------------------------------
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define GENERIC_EXECUTE 0x20000000u
#define GENERIC_ALL 0x10000000u
#define DELETE 0x00010000u
#define WRITE_DAC 0x00040000u
#define WRITE_OWNER 0x00080000u
#define SYNCHRONIZE 0x00100000u
#define FILE_READ_DATA 0x0001u
#define FILE_WRITE_DATA 0x0002u
#define FILE_APPEND_DATA 0x0004u
#define FILE_WRITE_EA 0x0010u
#define FILE_WRITE_ATTRIBUTES 0x0100u
#define FILE_SHARE_READ 1u
#define FILE_SHARE_WRITE 2u
#define FILE_SHARE_DELETE 4u
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define FILE_ATTRIBUTE_READONLY 0x01u
#define FILE_ATTRIBUTE_HIDDEN 0x02u
#define FILE_ATTRIBUTE_SYSTEM 0x04u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_ARCHIVE 0x20u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define INVALID_FILE_SIZE 0xFFFFFFFFu
#define INVALID_SET_FILE_POINTER 0xFFFFFFFFu
#define FILE_BEGIN 0
#define FILE_CURRENT 1
#define FILE_END 2
#define FILE_TYPE_UNKNOWN 0
#define FILE_TYPE_DISK 1
#define FILE_TYPE_CHAR 2
#define FILE_FLAG_SEQUENTIAL_SCAN 0x08000000u
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#define DRIVE_UNKNOWN 0
#define DRIVE_FIXED 3
#define DRIVE_CDROM 5
#define OF_READ 0x0000
#define OF_WRITE 0x0001
#define OF_READWRITE 0x0002
#define OF_CREATE 0x1000
#define OF_DELETE 0x0200
#define OF_EXIST 0x4000
#define HFILE_ERROR ((int)-1)
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE_READWRITE 0x40
#define FILE_MAP_READ 4

// --- constants: memory, process, threads ------------------------------------------------
#define GMEM_FIXED 0x0000
#define GMEM_MOVEABLE 0x0002
#define GMEM_ZEROINIT 0x0040
#define GHND (GMEM_MOVEABLE | GMEM_ZEROINIT)
#define LMEM_ZEROINIT 0x0040
#define CREATE_SUSPENDED 0x00000004u
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x00010000u
#define TLS_OUT_OF_INDEXES 0xFFFFFFFFu
#define WAIT_OBJECT_0 0u
#define WAIT_ABANDONED 0x80u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED 0xFFFFFFFFu
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ERROR_RETURN 0x7FFFFFFF
#define NORMAL_PRIORITY_CLASS 0x20
#define DUPLICATE_SAME_ACCESS 2
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#define TIMER_ALL_ACCESS 0x1F0003
#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x100
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200
#define FORMAT_MESSAGE_FROM_SYSTEM 0x1000
#define VER_PLATFORM_WIN32_NT 2
#define VER_NT_WORKSTATION 1
#define VER_SUITE_SINGLEUSERTS 0x100
#define LOAD_WITH_ALTERED_SEARCH_PATH 0x8
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 2
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4

// --- constants: text ------------------------------------------------------------------
#define CP_ACP 0
#define CP_OEMCP 1
#define CP_UTF8 65001
#define LOCALE_USER_DEFAULT 0x0400
#define LOCALE_SYSTEM_DEFAULT 0x0800
#define CT_CTYPE1 1
#define C1_UPPER 0x0001
#define C1_LOWER 0x0002
#define C1_DIGIT 0x0004
#define C1_SPACE 0x0008
#define C1_PUNCT 0x0010
#define C1_CNTRL 0x0020
#define C1_BLANK 0x0040
#define C1_XDIGIT 0x0080
#define C1_ALPHA 0x0100
#define LCMAP_LOWERCASE 0x100
#define LCMAP_UPPERCASE 0x200
#define NORM_IGNORECASE 1
#define CSTR_LESS_THAN 1
#define CSTR_EQUAL 2
#define CSTR_GREATER_THAN 3

// --- constants: registry --------------------------------------------------------------
#define HKEY_CLASSES_ROOT ((HKEY)(ULONG_PTR)((LONG)0x80000000))
#define HKEY_CURRENT_USER ((HKEY)(ULONG_PTR)((LONG)0x80000001))
#define HKEY_LOCAL_MACHINE ((HKEY)(ULONG_PTR)((LONG)0x80000002))
#define HKEY_USERS ((HKEY)(ULONG_PTR)((LONG)0x80000003))
#define KEY_QUERY_VALUE 0x0001
#define KEY_READ 0x20019
#define KEY_WRITE 0x20006
#define KEY_ALL_ACCESS 0xF003F
#define KEY_WOW64_32KEY 0x0200
#define REG_NONE 0
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4

// --- kernel functions (platform/win32/kernel.cpp) -----------------------------------------------
DWORD GetLastError();
void SetLastError(DWORD e);
DWORD GetCurrentThreadId();
DWORD GetCurrentProcessId();
HANDLE GetCurrentProcess();
HANDLE GetCurrentThread();
[[noreturn]] void ExitProcess(UINT code);
[[noreturn]] void ExitThread(DWORD code);
BOOL TerminateProcess(HANDLE process, UINT code);
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID);
HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD flags,
                    LPDWORD id);
DWORD ResumeThread(HANDLE thread);
BOOL SetThreadPriority(HANDLE thread, int priority);
BOOL SetPriorityClass(HANDLE process, DWORD cls);
void Sleep(DWORD ms);
BOOL CloseHandle(HANDLE h);
BOOL DuplicateHandle(HANDLE sourceProcess, HANDLE source, HANDLE targetProcess, LPHANDLE target, DWORD access,
                     BOOL inherit, DWORD options);
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manualReset, BOOL initialState, LPCSTR name);
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL manualReset, BOOL initialState, LPCWSTR name);
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL initialOwner, LPCSTR name);
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES, LONG initial, LONG maximum, LPCSTR name);
BOOL SetEvent(HANDLE e);
BOOL ResetEvent(HANDLE e);
BOOL ReleaseMutex(HANDLE m);
BOOL ReleaseSemaphore(HANDLE s, LONG count, LPLONG previous);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL all, DWORD ms);
HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR name, DWORD flags, DWORD access);
BOOL SetWaitableTimer(HANDLE timer, const LARGE_INTEGER* due, LONG period, void* completion, LPVOID arg,
                      BOOL resume);
void InitializeCriticalSection(LPCRITICAL_SECTION cs);
void DeleteCriticalSection(LPCRITICAL_SECTION cs);
void EnterCriticalSection(LPCRITICAL_SECTION cs);
void LeaveCriticalSection(LPCRITICAL_SECTION cs);

DWORD GetTickCount();
BOOL QueryPerformanceCounter(LARGE_INTEGER* out);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* out);
void GetLocalTime(LPSYSTEMTIME out);
void GetSystemTime(LPSYSTEMTIME out);
void GetSystemTimeAsFileTime(LPFILETIME out);
BOOL FileTimeToSystemTime(const FILETIME* ft, LPSYSTEMTIME out);
BOOL SystemTimeToFileTime(const SYSTEMTIME* st, LPFILETIME out);
BOOL FileTimeToLocalFileTime(const FILETIME* ft, LPFILETIME out);
LONG CompareFileTime(const FILETIME* a, const FILETIME* b);
DWORD GetTimeZoneInformation(LPTIME_ZONE_INFORMATION out);
int GetTimeFormatA(LCID, DWORD flags, const SYSTEMTIME* t, LPCSTR format, LPSTR out, int size);
int GetDateFormatA(LCID, DWORD flags, const SYSTEMTIME* t, LPCSTR format, LPSTR out, int size);

DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD size);
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value);
LPCH GetEnvironmentStrings();
WCHAR16* GetEnvironmentStringsW();
BOOL FreeEnvironmentStringsA(LPCH env);
BOOL FreeEnvironmentStringsW(WCHAR16* env);
HANDLE GetStdHandle(DWORD which);
BOOL SetStdHandle(DWORD which, HANDLE h);
DWORD GetFileType(HANDLE h);
DWORD FormatMessageA(DWORD flags, LPCVOID source, DWORD id, DWORD lang, LPSTR out, DWORD size, va_list* args);
void GlobalMemoryStatus(MEMORYSTATUS* out);
BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX out);
void GetSystemInfo(LPSYSTEM_INFO out);

// Files. A path is a Windows path the game uses (resolved in the game's
// virtual file system: kernel.cpp) or, starting with '/', the host's own.
HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD flags,
                   HANDLE templ);
HANDLE CreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disposition,
                   DWORD flags, HANDLE templ);
BOOL ReadFile(HANDLE f, LPVOID buf, DWORD n, LPDWORD read, LPOVERLAPPED ov);
BOOL WriteFile(HANDLE f, LPCVOID buf, DWORD n, LPDWORD written, LPOVERLAPPED ov);
DWORD SetFilePointer(HANDLE f, LONG distance, PLONG high, DWORD method);
BOOL SetFilePointerEx(HANDLE f, LARGE_INTEGER distance, PLARGE_INTEGER out, DWORD method);
DWORD GetFileSize(HANDLE f, LPDWORD high);
BOOL GetFileSizeEx(HANDLE f, PLARGE_INTEGER out);
BOOL SetEndOfFile(HANDLE f);
BOOL FlushFileBuffers(HANDLE f);
BOOL GetFileTime(HANDLE f, LPFILETIME created, LPFILETIME accessed, LPFILETIME written);
DWORD GetFileAttributesA(LPCSTR name);
DWORD GetFileAttributesW(LPCWSTR name);
BOOL SetFileAttributesA(LPCSTR name, DWORD attributes);
BOOL CreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES);
BOOL CreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES);
BOOL RemoveDirectoryA(LPCSTR name);
BOOL DeleteFileA(LPCSTR name);
BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL failIfExists);
BOOL MoveFileA(LPCSTR from, LPCSTR to);
DWORD GetFullPathNameA(LPCSTR name, DWORD size, LPSTR out, LPSTR* filePart);
HANDLE FindFirstFileA(LPCSTR pattern, LPWIN32_FIND_DATAA out);
BOOL FindNextFileA(HANDLE find, LPWIN32_FIND_DATAA out);
BOOL FindClose(HANDLE find);
DWORD GetTempPathA(DWORD size, LPSTR out);
UINT GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out);
UINT GetDriveTypeA(LPCSTR root);
BOOL GetDiskFreeSpaceA(LPCSTR root, LPDWORD sectorsPerCluster, LPDWORD bytesPerSector, LPDWORD freeClusters,
                       LPDWORD totalClusters);
BOOL GetVolumeInformationA(LPCSTR root, LPSTR name, DWORD nameSize, LPDWORD serial, LPDWORD maxComponent,
                           LPDWORD flags, LPSTR fsName, DWORD fsNameSize);
int OpenFile(LPCSTR name, LPOFSTRUCT of, UINT style);
BOOL SetCurrentDirectoryA(LPCSTR dir);
BOOL SetCurrentDirectoryW(LPCWSTR dir);
DWORD GetCurrentDirectoryA(DWORD size, LPSTR out);
UINT GetWindowsDirectoryA(LPSTR out, UINT size);
UINT GetSystemDirectoryA(LPSTR out, UINT size);
BOOL GetComputerNameA(LPSTR out, LPDWORD size);
BOOL GetUserNameA(LPSTR out, LPDWORD size);
DWORD GetProfileStringA(LPCSTR app, LPCSTR key, LPCSTR def, LPSTR out, DWORD size);
DWORD GetPrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD size, LPCWSTR file);
BOOL WritePrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR value, LPCWSTR file);
ATOM GlobalAddAtomA(LPCSTR name);
ATOM GlobalDeleteAtom(ATOM atom);

// Locale and text: the "ANSI" code page is 1252, wide strings the guest's UTF-16.
UINT GetACP();
UINT GetOEMCP();
BOOL GetCPInfo(UINT cp, LPCPINFO out);
BOOL IsValidCodePage(UINT cp);
BOOL IsValidLocale(LCID lcid, DWORD flags);
LCID GetUserDefaultLCID();
LANGID GetUserDefaultLangID();
int GetLocaleInfoA(LCID lcid, LCTYPE type, LPSTR out, int size);
int GetLocaleInfoW(LCID lcid, LCTYPE type, WCHAR16* out, int size);
BOOL GetStringTypeA(LCID lcid, DWORD type, LPCSTR s, int n, LPWORD out);
BOOL GetStringTypeW(DWORD type, const WCHAR16* s, int n, LPWORD out);
int LCMapStringA(LCID lcid, DWORD flags, LPCSTR s, int n, LPSTR out, int size);
int LCMapStringW(LCID lcid, DWORD flags, const WCHAR16* s, int n, WCHAR16* out, int size);
int CompareStringA(LCID lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb);
int CompareStringW(LCID lcid, DWORD flags, const WCHAR16* a, int na, const WCHAR16* b, int nb);
int MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR s, int n, WCHAR16* out, int size);
int WideCharToMultiByte(UINT cp, DWORD flags, const WCHAR16* s, int n, LPSTR out, int size, LPCSTR defaultChar,
                        LPBOOL usedDefault);
DWORD CharLowerBuffA(LPSTR s, DWORD n);
LPSTR CharLowerA(LPSTR s);
LPSTR CharUpperA(LPSTR s);
LPSTR CharNextA(LPCSTR s);

// Modules: there are none, but the host asks for its own folder.
HMODULE GetModuleHandleA(LPCSTR name);
HMODULE GetModuleHandleW(LPCWSTR name);
DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD size);
DWORD GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD size);
HMODULE LoadLibraryA(LPCSTR name);
HMODULE LoadLibraryW(LPCWSTR name);
HMODULE LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags);
BOOL FreeLibrary(HMODULE m);
FARPROC GetProcAddress(HMODULE m, LPCSTR name);
BOOL SetDllDirectoryW(LPCWSTR dir);

// Registry: always empty (the game's key comes from t3r.ini).
LSTATUS RegOpenKeyExA(HKEY key, LPCSTR subKey, DWORD options, REGSAM sam, PHKEY out);
LSTATUS RegQueryValueExA(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size);
LSTATUS RegCloseKey(HKEY key);

// --- the platform's own ----------------------------------------------------------------------
// --- structured exceptions: signals (kernel.cpp) ---------------------------------------------
#define EXCEPTION_ACCESS_VIOLATION 0xC0000005u
#define EXCEPTION_ILLEGAL_INSTRUCTION 0xC000001Du
#define EXCEPTION_INT_DIVIDE_BY_ZERO 0xC0000094u
#define EXCEPTION_IN_PAGE_ERROR 0xC0000006u
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_MAXIMUM_PARAMETERS 15
typedef struct _EXCEPTION_RECORD {
  DWORD ExceptionCode, ExceptionFlags;
  struct _EXCEPTION_RECORD* ExceptionRecord;
  PVOID ExceptionAddress;
  DWORD NumberParameters;
  ULONG_PTR ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS];
} EXCEPTION_RECORD, *PEXCEPTION_RECORD;
typedef struct _EXCEPTION_POINTERS {
  PEXCEPTION_RECORD ExceptionRecord;
  void* ContextRecord;  // the signal's ucontext_t
} EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;
typedef LONG (*LPTOP_LEVEL_EXCEPTION_FILTER)(EXCEPTION_POINTERS*);
LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter);

namespace t3r::win32 {
// Where the game's files are: the install's virtual root (a Windows path
// like C:\T3, what the game sees), the packaged files under it (read-only,
// see kernel.cpp) and the folder that holds files written under it.
void SetGameRoot(const char* virtualRoot);
// The host folder for what the game writes, and for paths outside the game.
void SetDataDir(const char* hostDir);
const char* DataDir();
// The process's command line (GetCommandLineW, CommandLineToArgvW), program
// name first.
void SetCommandLine(const wchar_t* commandLine);
// Maps a Windows path to the host path it is stored at (for writing), "" if
// it cannot be.
bool HostPath(const char* windowsPath, char* out, size_t size);
}  // namespace t3r::win32

#include "platform/win32/user.h"
