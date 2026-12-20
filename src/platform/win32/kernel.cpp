// KERNEL32 for the compatibility layer (windows.h in this folder): handles,
// synchronisation and threads over pthreads, time, the environment, text in
// code page 1252 and UTF-16, and files.
//
// Files: the game sees a Windows install at a virtual root (SetGameRoot, for
// example C:\T3). Under it a path is looked up lower-cased, first among the
// files written at run time (<data>/game/<path>), then among the packaged
// ones: on Android the app's assets under game/ (tools/android/
// package_data.py), listed in game/.index; on a desktop the files of the
// installed game and the mods (AddGameFile). A packaged file opened to write is
// copied out first. Paths outside the root go to <data>/drive_<letter>/, and
// a path that starts with '/' is the host's own.
#include <windows.h>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/ucontext.h>
#else
#include <sys/syscall.h>
#include <ucontext.h>
#endif
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif

#include "common/log.h"
#include "platform/win32/platform.h"

extern char** environ;

namespace {

thread_local DWORD t_lastError = 0;

// --- kernel objects and handles ---------------------------------------------------------
// Every waitable object is checked under one lock and woken by one condition
// variable: simple, and the game waits on few objects at a time.
std::mutex g_sync;
std::condition_variable g_wake;

struct Object {
  virtual ~Object() = default;
  // Under g_sync: whether a wait on it is satisfied now, and taking it if so.
  virtual bool Signaled() const { return false; }
  virtual void Acquire() {}
  // Under g_sync: when it becomes signaled on its own (timers), else max.
  virtual std::chrono::steady_clock::time_point Due() const { return std::chrono::steady_clock::time_point::max(); }
};

struct Event : Object {
  bool manual = false, set = false;
  bool Signaled() const override { return set; }
  void Acquire() override {
    if (!manual) set = false;
  }
};

struct Mutex : Object {
  DWORD owner = 0;
  unsigned count = 0;
  bool Signaled() const override { return count == 0 || owner == GetCurrentThreadId(); }
  void Acquire() override {
    owner = GetCurrentThreadId();
    ++count;
  }
};

struct Semaphore : Object {
  LONG count = 0, maximum = 1;
  bool Signaled() const override { return count > 0; }
  void Acquire() override { --count; }
};

struct Timer : Object {
  bool manual = true, armed = false;
  std::chrono::steady_clock::time_point due{};
  bool Signaled() const override { return armed && std::chrono::steady_clock::now() >= due; }
  void Acquire() override {
    if (!manual) armed = false;
  }
  std::chrono::steady_clock::time_point Due() const override {
    return armed ? due : std::chrono::steady_clock::time_point::max();
  }
};

struct Thread : Object {
  pthread_t thread{};
  DWORD id = 0;
  bool done = false, started = false;
  DWORD exitCode = 0;
  LPTHREAD_START_ROUTINE fn = nullptr;
  LPVOID arg = nullptr;
  bool Signaled() const override { return done; }
};

struct File : Object {
  int fd = -1;
  bool owned = true;     // close fd with the object
  int64_t base = 0;      // a packaged file: its offset in fd ...
  int64_t length = -1;   // ... and size (-1: a host file, its own size)
  int64_t pos = 0;
  bool writable = false;
  std::vector<uint8_t> memory;  // a packaged file that could only be read whole
  bool inMemory = false;
  std::string hostPath;
  ~File() override {
    if (fd >= 0 && owned) close(fd);
  }
};

struct Find : Object {
  std::vector<WIN32_FIND_DATAA> items;
  size_t next = 0;
};

std::mutex g_handleLock;
std::unordered_map<uint32_t, std::shared_ptr<Object>> g_handles;
uint32_t g_nextHandle = 0x100;

HANDLE AddHandle(std::shared_ptr<Object> o) {
  std::lock_guard<std::mutex> lock(g_handleLock);
  while (g_handles.count(g_nextHandle) || g_nextHandle < 0x100) g_nextHandle = g_nextHandle + 4 >= 0x7FFF0000 ? 0x100 : g_nextHandle + 4;
  const uint32_t h = g_nextHandle;
  g_nextHandle += 4;
  g_handles[h] = std::move(o);
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(h));
}

thread_local std::shared_ptr<Thread> t_self;

std::shared_ptr<Object> Get(HANDLE h) {
  const auto v = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h));
  if (v == 0xFFFFFFFEu && t_self) return t_self;  // GetCurrentThread
  std::lock_guard<std::mutex> lock(g_handleLock);
  auto it = g_handles.find(v);
  return it == g_handles.end() ? nullptr : it->second;
}
template <typename T>
std::shared_ptr<T> GetAs(HANDLE h) {
  return std::dynamic_pointer_cast<T>(Get(h));
}

// Named events (the game's launcher handshake): the same name, the same object.
std::mutex g_nameLock;
std::map<std::string, std::weak_ptr<Object>> g_names;

int64_t NowNs() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// --- paths -------------------------------------------------------------------------------
std::string g_root = "c:/t3";  // the virtual root, normalised (lower case, '/')
std::string g_rootWindows = "C:\\T3";
std::string g_dataDir = "/tmp/t3r";
std::string g_cwd = "C:\\T3\\System";  // Windows form
std::mutex g_pathLock;

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// A Windows path made absolute against the current directory, with '\',
// "." and ".." resolved; the case as given.
std::string Absolute(const char* path) {
  std::string p = path ? path : "";
  for (char& c : p)
    if (c == '/') c = '\\';
  std::string cwd;
  {
    std::lock_guard<std::mutex> lock(g_pathLock);
    cwd = g_cwd;
  }
  std::string full;
  if (p.size() >= 2 && p[1] == ':') {
    full = p;
    if (full.size() == 2) full += '\\';
    else if (full[2] != '\\') full = full.substr(0, 2) + "\\" + full.substr(2);  // C:foo: relative to that drive's root
  } else if (!p.empty() && p[0] == '\\') {
    full = cwd.substr(0, 2) + p;
  } else {
    full = cwd + "\\" + p;
  }
  // Resolve the parts.
  std::vector<std::string> parts;
  size_t i = 3;
  while (i <= full.size()) {
    size_t j = full.find('\\', i);
    if (j == std::string::npos) j = full.size();
    std::string part = full.substr(i, j - i);
    // Windows drops trailing dots and spaces from a name.
    while (!part.empty() && part != "." && part != ".." && (part.back() == ' ' || part.back() == '.')) part.pop_back();
    if (part.empty() || part == ".") {
    } else if (part == "..") {
      if (!parts.empty()) parts.pop_back();
    } else {
      parts.push_back(part);
    }
    i = j + 1;
  }
  std::string out = std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(full[0])))) + ":";
  for (const auto& part : parts) out += "\\" + part;
  if (parts.empty()) out += "\\";
  return out;
}

// Where a path is: under the game root (rel = its lower-case path below it,
// '/'-separated, "" for the root itself), or elsewhere (host = its file).
struct Where {
  bool game = false;
  std::string rel;   // game: below the root
  std::string host;  // the host file a write goes to
};

Where Locate(const char* path) {
  Where w;
  if (path && path[0] == '/') {
    w.host = path;
    return w;
  }
  std::string abs = Lower(Absolute(path));
  for (char& c : abs)
    if (c == '\\') c = '/';
  if (abs == g_root || (abs.size() > g_root.size() && abs.compare(0, g_root.size(), g_root) == 0 && abs[g_root.size()] == '/')) {
    w.game = true;
    w.rel = abs.size() > g_root.size() ? abs.substr(g_root.size() + 1) : "";
    w.host = g_dataDir + "/game" + (w.rel.empty() ? "" : "/" + w.rel);
  } else {
    w.host = g_dataDir + "/drive_" + abs.substr(0, 1) + (abs.size() > 3 ? "/" + abs.substr(3) : "");
  }
  return w;
}

void MakeParents(const std::string& host) {
  for (size_t i = 1; i < host.size(); ++i)
    if (host[i] == '/') mkdir(host.substr(0, i).c_str(), 0755);
}

// --- the packaged files --------------------------------------------------------------------
struct Packed {
  int64_t size = 0;
  std::string host;  // a desktop's: the file itself, or else
  std::string text;  // its contents
};
std::unordered_map<std::string, Packed> g_packedFiles;      // rel -> size
std::unordered_map<std::string, std::vector<std::string>> g_packedDirs;  // rel dir -> names (files and dirs)
#ifdef __ANDROID__
AAssetManager* g_assets = nullptr;
#endif

void AddPacked(const std::string& rel, int64_t size) {
  g_packedFiles[rel].size = size;
  std::string path = rel;
  for (;;) {
    const size_t slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "" : path.substr(0, slash);
    const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    auto& names = g_packedDirs[dir];
    const bool known = std::find(names.begin(), names.end(), name) != names.end();
    if (!known) names.push_back(name);
    if (known || slash == std::string::npos) break;
    path = dir;
  }
}

bool PackedDir(const std::string& rel) { return g_packedDirs.count(rel) != 0; }

// Opens a packaged file for reading.
std::shared_ptr<File> OpenPacked(const std::string& rel) {
#ifdef __ANDROID__
  if (!g_assets || !g_packedFiles.count(rel)) return nullptr;
  AAsset* a = AAssetManager_open(g_assets, ("game/" + rel).c_str(), AASSET_MODE_RANDOM);
  if (!a) return nullptr;
  auto f = std::make_shared<File>();
  off_t start = 0, length = 0;
  const int fd = AAsset_openFileDescriptor(a, &start, &length);
  if (fd >= 0) {
    f->fd = fd;
    f->base = start;
    f->length = length;
  } else {
    // Compressed: read it whole (package_data.py stores files, so not expected).
    f->inMemory = true;
    f->memory.resize(static_cast<size_t>(AAsset_getLength64(a)));
    AAsset_read(a, f->memory.data(), f->memory.size());
    f->length = static_cast<int64_t>(f->memory.size());
  }
  AAsset_close(a);
  return f;
#else
  const auto it = g_packedFiles.find(rel);
  if (it == g_packedFiles.end()) return nullptr;
  auto f = std::make_shared<File>();
  if (it->second.host.empty()) {
    f->inMemory = true;
    f->memory.assign(it->second.text.begin(), it->second.text.end());
    f->length = static_cast<int64_t>(f->memory.size());
    return f;
  }
  struct stat st;
  f->fd = open(it->second.host.c_str(), O_RDONLY | O_CLOEXEC);
  if (f->fd < 0 || fstat(f->fd, &st) != 0) return nullptr;
  f->length = st.st_size;
  return f;
#endif
}

bool HostStat(const std::string& host, struct stat* st) { return stat(host.c_str(), st) == 0; }

// Copies a packaged file out to its writable place (before it is opened to write).
bool CopyOut(const std::string& rel, const std::string& host) {
  auto f = OpenPacked(rel);
  if (!f) return false;
  MakeParents(host);
  const int out = open(host.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (out < 0) return false;
  std::vector<uint8_t> buf(1 << 20);
  int64_t done = 0;
  bool ok = true;
  while (done < f->length) {
    const size_t want = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(buf.size()), f->length - done));
    ssize_t n;
    if (f->inMemory) {
      std::memcpy(buf.data(), f->memory.data() + done, want);
      n = static_cast<ssize_t>(want);
    } else {
      n = pread(f->fd, buf.data(), want, f->base + done);
    }
    if (n <= 0 || write(out, buf.data(), static_cast<size_t>(n)) != n) {
      ok = false;
      break;
    }
    done += n;
  }
  close(out);
  return ok;
}

DWORD ErrnoError() {
  switch (errno) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return ERROR_ACCESS_DENIED;
    case EEXIST: return ERROR_FILE_EXISTS;
    case ENOTEMPTY: return ERROR_DIR_NOT_EMPTY;
    case EMFILE: return ERROR_TOO_MANY_OPEN_FILES;
    default: return ERROR_ACCESS_DENIED;
  }
}

constexpr int64_t kEpochDiff = 116444736000000000LL;  // 1601 -> 1970 in 100 ns
FILETIME ToFileTime(int64_t unix100ns) {
  const uint64_t v = static_cast<uint64_t>(unix100ns + kEpochDiff);
  return {static_cast<DWORD>(v), static_cast<DWORD>(v >> 32)};
}
FILETIME StatTime(const struct stat& st) {
#ifdef __APPLE__
  const timespec& t = st.st_mtimespec;
#else
  const timespec& t = st.st_mtim;
#endif
  return ToFileTime(static_cast<int64_t>(t.tv_sec) * 10000000 + t.tv_nsec / 100);
}
FILETIME g_packedTime = ToFileTime(static_cast<int64_t>(1086825600) * 10000000);  // 2004-06-10, the build's date

bool Match(const char* mask, const char* name) {
  // Windows wildcards, case-insensitive; "*.*" matches every name.
  if (!std::strcmp(mask, "*.*") || !std::strcmp(mask, "*")) return true;
  if (*mask == 0) return *name == 0;
  if (*mask == '*') {
    for (const char* n = name;; ++n) {
      if (Match(mask + 1, n)) return true;
      if (!*n) return false;
    }
  }
  if (!*name) return *mask == '.' && Match(mask + 1, name);  // "name.*" matches "name"
  if (*mask == '?' || std::tolower(static_cast<unsigned char>(*mask)) == std::tolower(static_cast<unsigned char>(*name)))
    return Match(mask + 1, name + 1);
  return false;
}

// --- INI files (t3r.ini) --------------------------------------------------------------------
std::mutex g_iniLock;

bool ReadLines(const std::string& host, std::vector<std::string>* lines) {
  FILE* f = std::fopen(host.c_str(), "rb");
  if (!f) return false;
  std::string cur;
  int ch;
  while ((ch = std::fgetc(f)) != EOF) {
    if (ch == '\n') {
      if (!cur.empty() && cur.back() == '\r') cur.pop_back();
      lines->push_back(cur);
      cur.clear();
    } else {
      cur += static_cast<char>(ch);
    }
  }
  if (!cur.empty()) lines->push_back(cur);
  std::fclose(f);
  return true;
}

std::string Trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
  return s.substr(a, b - a);
}

}  // namespace

// --- the platform's own -------------------------------------------------------------------
namespace t3r::win32 {

void SetGameRoot(const char* virtualRoot) {
  g_rootWindows = virtualRoot;
  std::string r = Lower(virtualRoot);
  for (char& c : r)
    if (c == '\\') c = '/';
  while (!r.empty() && r.back() == '/') r.pop_back();
  g_root = r;
  std::lock_guard<std::mutex> lock(g_pathLock);
  g_cwd = virtualRoot;
}

void SetDataDir(const char* hostDir) {
  g_dataDir = hostDir;
  while (!g_dataDir.empty() && g_dataDir.back() == '/') g_dataDir.pop_back();
  MakeParents(g_dataDir + "/game/");
}
const char* DataDir() { return g_dataDir.c_str(); }

bool HostPath(const char* windowsPath, char* out, size_t size) {
  const std::string host = Locate(windowsPath).host;
  if (host.size() + 1 > size) return false;
  std::memcpy(out, host.c_str(), host.size() + 1);
  return true;
}

#ifdef __ANDROID__
int LoadPackedFiles(AAssetManager* assets) {
  g_assets = assets;
  AAsset* index = AAssetManager_open(assets, "game/.index", AASSET_MODE_BUFFER);
  if (!index) return -1;
  const auto* text = static_cast<const char*>(AAsset_getBuffer(index));
  const size_t n = static_cast<size_t>(AAsset_getLength(index));
  int count = 0;
  for (size_t i = 0; i < n;) {
    size_t eol = i;
    while (eol < n && text[eol] != '\n') ++eol;
    // "<size> <path>"
    const std::string line(text + i, eol - i);
    const size_t space = line.find(' ');
    if (space != std::string::npos) {
      AddPacked(line.substr(space + 1), std::strtoll(line.c_str(), nullptr, 10));
      ++count;
    }
    i = eol + 1;
  }
  AAsset_close(index);
  return count;
}
#else
void AddGameFile(const std::string& rel, const std::string& hostFile, int64_t size) {
  AddPacked(rel, size);
  g_packedFiles[rel].host = hostFile;
}
void AddGameText(const std::string& rel, const std::string& text) {
  AddPacked(rel, static_cast<int64_t>(text.size()));
  g_packedFiles[rel].text = text;
}
#endif

}  // namespace t3r::win32

// --- errors, process, threads ----------------------------------------------------------------
DWORD GetLastError() { return t_lastError; }
void SetLastError(DWORD e) { t_lastError = e; }
DWORD GetCurrentThreadId() {
#ifdef __APPLE__
  uint64_t id = 0;
  pthread_threadid_np(nullptr, &id);
  return static_cast<DWORD>(id);
#else
  return static_cast<DWORD>(syscall(SYS_gettid));
#endif
}
DWORD GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }
HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
HANDLE GetCurrentThread() { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-2)); }

void ExitProcess(UINT code) {
  std::fflush(nullptr);
  t3r::win32::OnExitProcess(code);
  _exit(static_cast<int>(code));
}

// --- crashes: signals to the exception filter ----------------------------------------------------
namespace {
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_filter{nullptr};

// Each thread gets a signal stack, so a stack overflow is reported too.
void SignalStack() {
  constexpr size_t kSize = 64u << 10;
  stack_t ss{};
  ss.ss_sp = std::malloc(kSize);
  ss.ss_size = kSize;
  if (ss.ss_sp) sigaltstack(&ss, nullptr);
}

void OnSignal(int sig, siginfo_t* si, void* uc) {
  static std::atomic<bool> busy{false};
  LPTOP_LEVEL_EXCEPTION_FILTER filter = g_filter.load();
  if (filter && !busy.exchange(true)) {
    EXCEPTION_RECORD er{};
    er.ExceptionCode = sig == SIGSEGV || sig == SIGBUS ? EXCEPTION_ACCESS_VIOLATION
                       : sig == SIGILL                ? EXCEPTION_ILLEGAL_INSTRUCTION
                       : sig == SIGFPE                ? EXCEPTION_INT_DIVIDE_BY_ZERO
                                                      : 0xE0000000u | static_cast<DWORD>(sig);
#if defined(__APPLE__) && defined(__aarch64__)
    er.ExceptionAddress = reinterpret_cast<PVOID>(static_cast<ucontext_t*>(uc)->uc_mcontext->__ss.__pc);
#elif defined(__APPLE__)
    er.ExceptionAddress = reinterpret_cast<PVOID>(static_cast<ucontext_t*>(uc)->uc_mcontext->__ss.__rip);
#elif defined(__aarch64__)
    er.ExceptionAddress = reinterpret_cast<PVOID>(static_cast<ucontext_t*>(uc)->uc_mcontext.pc);
#elif defined(__x86_64__)
    er.ExceptionAddress = reinterpret_cast<PVOID>(static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_RIP]);
#endif
    Dl_info info{};
    if (dladdr(er.ExceptionAddress, &info) && info.dli_fbase)
      T3R_LOG("signal %d (code %d), address %p, at %s+%zX (%s)", sig, si->si_code, si->si_addr,
              info.dli_fname ? info.dli_fname : "?",
              static_cast<size_t>(static_cast<char*>(er.ExceptionAddress) - static_cast<char*>(info.dli_fbase)),
              info.dli_sname ? info.dli_sname : "?");
    er.NumberParameters = 2;
    er.ExceptionInformation[0] = 0;  // read or write: not known
    er.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(si->si_addr);
    EXCEPTION_POINTERS ep{&er, uc};
    filter(&ep);
  }
  // Not handled: the default action (the system's crash report).
  signal(sig, SIG_DFL);
  raise(sig);
}
}  // namespace

LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter) {
  static std::once_flag once;
  std::call_once(once, [] {
    SignalStack();
    struct sigaction sa{};
    sa.sa_sigaction = &OnSignal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(sig, &sa, nullptr);
  });
  return g_filter.exchange(filter);
}

namespace {
pthread_key_t g_threadKey;
std::once_flag g_threadKeyOnce;

void ThreadEnded(std::shared_ptr<Thread>& t) {
  if (!t) return;
  std::lock_guard<std::mutex> lock(g_sync);
  t->done = true;
  g_wake.notify_all();
}

// Where ExitThread goes back to. Not pthread_exit: glibc's unwinds the stack
// (running destructors, and through recompiled code, which crashed), where
// Windows, like Android's, leaves it as it is.
thread_local jmp_buf* t_exit = nullptr;

void* ThreadMain(void* p) {
  auto self = *static_cast<std::shared_ptr<Thread>*>(p);
  delete static_cast<std::shared_ptr<Thread>*>(p);
  self->id = GetCurrentThreadId();
  t_self = self;
  SignalStack();
  pthread_setspecific(g_threadKey, new std::shared_ptr<Thread>(self));
  {
    std::unique_lock<std::mutex> lock(g_sync);
    g_wake.notify_all();  // the id is known
    g_wake.wait(lock, [&] { return self->started; });
  }
  jmp_buf exit;
  t_exit = &exit;
  if (_setjmp(exit) == 0) self->exitCode = self->fn(self->arg);
  return nullptr;
}
// Runs as the thread ends, also through ExitThread.
void ThreadKeyDone(void* p) {
  auto* sp = static_cast<std::shared_ptr<Thread>*>(p);
  ThreadEnded(*sp);
  delete sp;
}
}  // namespace

HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD flags,
                    LPDWORD id) {
  std::call_once(g_threadKeyOnce, [] { pthread_key_create(&g_threadKey, &ThreadKeyDone); });
  auto t = std::make_shared<Thread>();
  t->fn = fn;
  t->arg = arg;
  t->started = !(flags & CREATE_SUSPENDED);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, std::max<size_t>(stack ? stack : (1u << 20), 256u << 10));
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  const int err = pthread_create(&t->thread, &attr, &ThreadMain, new std::shared_ptr<Thread>(t));
  pthread_attr_destroy(&attr);
  if (err) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  {
    std::unique_lock<std::mutex> lock(g_sync);
    g_wake.wait(lock, [&] { return t->id != 0; });
  }
  if (id) *id = t->id;
  return AddHandle(t);
}

DWORD ResumeThread(HANDLE h) {
  auto t = GetAs<Thread>(h);
  if (!t) return static_cast<DWORD>(-1);
  std::lock_guard<std::mutex> lock(g_sync);
  const DWORD was = t->started ? 0 : 1;
  t->started = true;
  g_wake.notify_all();
  return was;
}

void ExitThread(DWORD code) {
  if (t_self) t_self->exitCode = code;
  if (t_exit) _longjmp(*t_exit, 1);
  pthread_exit(nullptr);  // not one of CreateThread's
}

BOOL TerminateProcess(HANDLE, UINT code) { ExitProcess(code); }
BOOL SetThreadPriority(HANDLE, int) { return TRUE; }
BOOL SetPriorityClass(HANDLE, DWORD) { return TRUE; }

void Sleep(DWORD ms) {
  if (ms == 0) {
    sched_yield();
    return;
  }
  timespec ts{static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000};
  while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
  }
}

BOOL CloseHandle(HANDLE h) {
  const auto v = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h));
  std::shared_ptr<Object> gone;
  {
    std::lock_guard<std::mutex> lock(g_handleLock);
    auto it = g_handles.find(v);
    if (it == g_handles.end()) {
      SetLastError(ERROR_INVALID_HANDLE);
      return FALSE;
    }
    gone = std::move(it->second);
    g_handles.erase(it);
  }
  return TRUE;
}

BOOL DuplicateHandle(HANDLE, HANDLE source, HANDLE, LPHANDLE target, DWORD, BOOL, DWORD) {
  auto o = Get(source);
  if (!o) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (target) *target = AddHandle(o);
  return TRUE;
}

// --- synchronisation ------------------------------------------------------------------------
namespace {
HANDLE Named(const char* name, const std::function<std::shared_ptr<Object>()>& make) {
  if (!name || !*name) {
    SetLastError(0);
    return AddHandle(make());
  }
  std::lock_guard<std::mutex> lock(g_nameLock);
  auto it = g_names.find(name);
  if (it != g_names.end()) {
    if (auto o = it->second.lock()) {
      SetLastError(ERROR_ALREADY_EXISTS);
      return AddHandle(o);
    }
  }
  auto o = make();
  g_names[name] = o;
  SetLastError(0);
  return AddHandle(o);
}
}  // namespace

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manualReset, BOOL initialState, LPCSTR name) {
  return Named(name, [&] {
    auto e = std::make_shared<Event>();
    e->manual = manualReset;
    e->set = initialState;
    return e;
  });
}
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manualReset, BOOL initialState, LPCWSTR name) {
  std::string n;
  if (name)
    for (; *name; ++name) n += static_cast<char>(*name);
  return CreateEventA(sa, manualReset, initialState, name ? n.c_str() : nullptr);
}
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL initialOwner, LPCSTR name) {
  return Named(name, [&] {
    auto m = std::make_shared<Mutex>();
    if (initialOwner) {
      m->owner = GetCurrentThreadId();
      m->count = 1;
    }
    return m;
  });
}
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES, LONG initial, LONG maximum, LPCSTR name) {
  return Named(name, [&] {
    auto s = std::make_shared<Semaphore>();
    s->count = initial;
    s->maximum = maximum;
    return s;
  });
}
HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD) {
  return AddHandle(std::make_shared<Timer>());
}
BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER* due, LONG, void*, LPVOID, BOOL) {
  auto t = GetAs<Timer>(h);
  if (!t || !due) return FALSE;
  std::lock_guard<std::mutex> lock(g_sync);
  // Negative: relative, in 100 ns; positive: absolute FILETIME.
  int64_t rel100 = due->QuadPart;
  if (rel100 >= 0) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    rel100 = (static_cast<int64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime) - due->QuadPart;
  }
  t->due = std::chrono::steady_clock::now() + std::chrono::nanoseconds(-rel100 * 100);
  t->armed = true;
  g_wake.notify_all();
  return TRUE;
}

BOOL SetEvent(HANDLE h) {
  auto e = GetAs<Event>(h);
  if (!e) return FALSE;
  std::lock_guard<std::mutex> lock(g_sync);
  e->set = true;
  g_wake.notify_all();
  return TRUE;
}
BOOL ResetEvent(HANDLE h) {
  auto e = GetAs<Event>(h);
  if (!e) return FALSE;
  std::lock_guard<std::mutex> lock(g_sync);
  e->set = false;
  return TRUE;
}
BOOL ReleaseMutex(HANDLE h) {
  auto m = GetAs<Mutex>(h);
  if (!m) return FALSE;
  std::lock_guard<std::mutex> lock(g_sync);
  if (m->owner != GetCurrentThreadId() || !m->count) return FALSE;
  if (!--m->count) m->owner = 0;
  g_wake.notify_all();
  return TRUE;
}
BOOL ReleaseSemaphore(HANDLE h, LONG count, LPLONG previous) {
  auto s = GetAs<Semaphore>(h);
  if (!s) return FALSE;
  std::lock_guard<std::mutex> lock(g_sync);
  if (previous) *previous = s->count;
  if (s->count + count > s->maximum) return FALSE;
  s->count += count;
  g_wake.notify_all();
  return TRUE;
}

DWORD WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL all, DWORD ms) {
  std::vector<std::shared_ptr<Object>> objs;
  for (DWORD i = 0; i < count; ++i) {
    auto o = Get(handles[i]);
    if (!o) {
      SetLastError(ERROR_INVALID_HANDLE);
      return WAIT_FAILED;
    }
    objs.push_back(std::move(o));
  }
  const auto deadline = ms == INFINITE ? std::chrono::steady_clock::time_point::max()
                                       : std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  std::unique_lock<std::mutex> lock(g_sync);
  for (;;) {
    if (all) {
      bool ready = !objs.empty();
      for (auto& o : objs) ready = ready && o->Signaled();
      if (ready) {
        for (auto& o : objs) o->Acquire();
        return WAIT_OBJECT_0;
      }
    } else {
      for (DWORD i = 0; i < count; ++i)
        if (objs[i]->Signaled()) {
          objs[i]->Acquire();
          return WAIT_OBJECT_0 + i;
        }
    }
    auto until = deadline;
    for (auto& o : objs) until = std::min(until, o->Due());
    if (until == std::chrono::steady_clock::time_point::max()) {
      g_wake.wait(lock);
    } else {
      if (std::chrono::steady_clock::now() >= deadline) return WAIT_TIMEOUT;
      g_wake.wait_until(lock, until);
    }
  }
}
DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return WaitForMultipleObjects(1, &h, FALSE, ms); }

struct T3rCriticalSection {
  std::recursive_mutex m;
};
void InitializeCriticalSection(LPCRITICAL_SECTION cs) { cs->impl = new T3rCriticalSection; }
void DeleteCriticalSection(LPCRITICAL_SECTION cs) {
  delete cs->impl;
  cs->impl = nullptr;
}
void EnterCriticalSection(LPCRITICAL_SECTION cs) { cs->impl->m.lock(); }
void LeaveCriticalSection(LPCRITICAL_SECTION cs) { cs->impl->m.unlock(); }

// --- time ----------------------------------------------------------------------------------
DWORD GetTickCount() { return static_cast<DWORD>(NowNs() / 1000000); }
BOOL QueryPerformanceCounter(LARGE_INTEGER* out) {
  out->QuadPart = NowNs() / 100;  // 10 MHz, as current Windows
  return TRUE;
}
BOOL QueryPerformanceFrequency(LARGE_INTEGER* out) {
  out->QuadPart = 10000000;
  return TRUE;
}
namespace {
void FromTm(const tm& t, long nsec, LPSYSTEMTIME out) {
  out->wYear = static_cast<WORD>(t.tm_year + 1900);
  out->wMonth = static_cast<WORD>(t.tm_mon + 1);
  out->wDayOfWeek = static_cast<WORD>(t.tm_wday);
  out->wDay = static_cast<WORD>(t.tm_mday);
  out->wHour = static_cast<WORD>(t.tm_hour);
  out->wMinute = static_cast<WORD>(t.tm_min);
  out->wSecond = static_cast<WORD>(t.tm_sec);
  out->wMilliseconds = static_cast<WORD>(nsec / 1000000);
}
}  // namespace
void GetLocalTime(LPSYSTEMTIME out) {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  tm t;
  localtime_r(&ts.tv_sec, &t);
  FromTm(t, ts.tv_nsec, out);
}
void GetSystemTime(LPSYSTEMTIME out) {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  tm t;
  gmtime_r(&ts.tv_sec, &t);
  FromTm(t, ts.tv_nsec, out);
}
void GetSystemTimeAsFileTime(LPFILETIME out) {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  *out = ToFileTime(static_cast<int64_t>(ts.tv_sec) * 10000000 + ts.tv_nsec / 100);
}
BOOL FileTimeToSystemTime(const FILETIME* ft, LPSYSTEMTIME out) {
  const int64_t v = static_cast<int64_t>(static_cast<uint64_t>(ft->dwHighDateTime) << 32 | ft->dwLowDateTime) - kEpochDiff;
  const time_t secs = static_cast<time_t>(v / 10000000);
  tm t;
  gmtime_r(&secs, &t);
  FromTm(t, static_cast<long>(v % 10000000) * 100, out);
  return TRUE;
}
BOOL SystemTimeToFileTime(const SYSTEMTIME* st, LPFILETIME out) {
  tm t{};
  t.tm_year = st->wYear - 1900;
  t.tm_mon = st->wMonth - 1;
  t.tm_mday = st->wDay;
  t.tm_hour = st->wHour;
  t.tm_min = st->wMinute;
  t.tm_sec = st->wSecond;
  const time_t secs = timegm(&t);
  *out = ToFileTime(static_cast<int64_t>(secs) * 10000000 + st->wMilliseconds * 10000LL);
  return TRUE;
}
BOOL FileTimeToLocalFileTime(const FILETIME* ft, LPFILETIME out) {
  const time_t now = time(nullptr);
  tm t;
  localtime_r(&now, &t);
  const int64_t v = static_cast<int64_t>(static_cast<uint64_t>(ft->dwHighDateTime) << 32 | ft->dwLowDateTime) +
                    static_cast<int64_t>(t.tm_gmtoff) * 10000000;
  out->dwLowDateTime = static_cast<DWORD>(v);
  out->dwHighDateTime = static_cast<DWORD>(static_cast<uint64_t>(v) >> 32);
  return TRUE;
}
LONG CompareFileTime(const FILETIME* a, const FILETIME* b) {
  const uint64_t x = static_cast<uint64_t>(a->dwHighDateTime) << 32 | a->dwLowDateTime;
  const uint64_t y = static_cast<uint64_t>(b->dwHighDateTime) << 32 | b->dwLowDateTime;
  return x < y ? -1 : x > y ? 1 : 0;
}
DWORD GetTimeZoneInformation(LPTIME_ZONE_INFORMATION out) {
  std::memset(out, 0, sizeof *out);
  const time_t now = time(nullptr);
  tm t;
  localtime_r(&now, &t);
  out->Bias = static_cast<LONG>(-t.tm_gmtoff / 60);
  return 0;  // TIME_ZONE_ID_UNKNOWN
}
int GetTimeFormatA(LCID, DWORD, const SYSTEMTIME* t, LPCSTR, LPSTR out, int size) {
  SYSTEMTIME now;
  if (!t) {
    GetLocalTime(&now);
    t = &now;
  }
  char buf[32];
  const int n = std::snprintf(buf, sizeof buf, "%02u:%02u:%02u", t->wHour, t->wMinute, t->wSecond) + 1;
  if (!size) return n;
  if (size < n) return 0;
  std::memcpy(out, buf, static_cast<size_t>(n));
  return n;
}
int GetDateFormatA(LCID, DWORD, const SYSTEMTIME* t, LPCSTR, LPSTR out, int size) {
  SYSTEMTIME now;
  if (!t) {
    GetLocalTime(&now);
    t = &now;
  }
  char buf[32];
  const int n = std::snprintf(buf, sizeof buf, "%02u/%02u/%04u", t->wMonth, t->wDay, t->wYear) + 1;
  if (!size) return n;
  if (size < n) return 0;
  std::memcpy(out, buf, static_cast<size_t>(n));
  return n;
}

// --- environment and the console ----------------------------------------------------------------
DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD size) {
  const char* v = name ? getenv(name) : nullptr;
  if (!v) {
    SetLastError(ERROR_FILE_NOT_FOUND);  // ERROR_ENVVAR_NOT_FOUND is 203; callers only test 0
    return 0;
  }
  const DWORD n = static_cast<DWORD>(std::strlen(v));
  if (!out || size <= n) return n + 1;
  std::memcpy(out, v, n + 1);
  return n;
}
BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR value) {
  return (value ? setenv(name, value, 1) : unsetenv(name)) == 0;
}
LPCH GetEnvironmentStrings() {
  std::string all;
  for (char** e = environ; e && *e; ++e) all.append(*e).push_back('\0');
  all.push_back('\0');
  auto* p = static_cast<char*>(std::malloc(all.size() + 1));
  std::memcpy(p, all.data(), all.size());
  p[all.size()] = 0;
  return p;
}
WCHAR16* GetEnvironmentStringsW() {
  char* a = GetEnvironmentStrings();
  size_t n = 0;
  while (a[n] || a[n + 1]) ++n;
  auto* w = static_cast<WCHAR16*>(std::malloc((n + 2) * 2));
  for (size_t i = 0; i < n + 2; ++i) w[i] = static_cast<unsigned char>(a[i]);
  std::free(a);
  return w;
}
BOOL FreeEnvironmentStringsA(LPCH env) {
  std::free(env);
  return TRUE;
}
BOOL FreeEnvironmentStringsW(WCHAR16* env) {
  std::free(env);
  return TRUE;
}
namespace {
std::shared_ptr<File> StdFile(int fd) {
  auto f = std::make_shared<File>();
  f->fd = fd;
  f->owned = false;
  f->writable = fd != 0;
  return f;
}
}  // namespace
HANDLE GetStdHandle(DWORD which) {
  static HANDLE handles[3] = {AddHandle(StdFile(0)), AddHandle(StdFile(1)), AddHandle(StdFile(2))};
  const DWORD i = static_cast<DWORD>(-10) - which;
  return i < 3 ? handles[i] : INVALID_HANDLE_VALUE;
}
BOOL SetStdHandle(DWORD, HANDLE) { return TRUE; }
DWORD GetFileType(HANDLE h) {
  auto f = GetAs<File>(h);
  if (!f) return FILE_TYPE_UNKNOWN;
  return f->fd >= 0 && f->fd <= 2 && !f->owned ? FILE_TYPE_CHAR : FILE_TYPE_DISK;
}
DWORD FormatMessageA(DWORD, LPCVOID, DWORD id, DWORD, LPSTR out, DWORD size, va_list*) {
  const int n = std::snprintf(out, size, "Error %u.", id);
  return n > 0 && static_cast<DWORD>(n) < size ? static_cast<DWORD>(n) : 0;
}
void GlobalMemoryStatus(MEMORYSTATUS* out) {
  MEMORYSTATUSEX ex{sizeof ex};
  GlobalMemoryStatusEx(&ex);
  out->dwMemoryLoad = ex.dwMemoryLoad;
  out->dwTotalPhys = ex.ullTotalPhys;
  out->dwAvailPhys = ex.ullAvailPhys;
  out->dwTotalPageFile = ex.ullTotalPageFile;
  out->dwAvailPageFile = ex.ullAvailPageFile;
  out->dwTotalVirtual = ex.ullTotalVirtual;
  out->dwAvailVirtual = ex.ullAvailVirtual;
}
BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX out) {
  const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
#ifdef __APPLE__
  long avail = pages / 2;
  vm_statistics64_data_t vm{};
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS)
    avail = static_cast<long>(vm.free_count) + static_cast<long>(vm.inactive_count);
#else
  const long avail = sysconf(_SC_AVPHYS_PAGES);
#endif
  out->dwMemoryLoad = pages > 0 ? static_cast<DWORD>(100 - 100 * avail / pages) : 50;
  out->ullTotalPhys = static_cast<DWORDLONG>(pages) * page;
  out->ullAvailPhys = static_cast<DWORDLONG>(avail) * page;
  out->ullTotalPageFile = out->ullTotalPhys;
  out->ullAvailPageFile = out->ullAvailPhys;
  out->ullTotalVirtual = 0x80000000u;
  out->ullAvailVirtual = 0x70000000u;
  out->ullAvailExtendedVirtual = 0;
  return TRUE;
}
void GetSystemInfo(LPSYSTEM_INFO out) {
  std::memset(out, 0, sizeof *out);
  out->dwPageSize = 4096;
  out->dwAllocationGranularity = 65536;
  out->dwNumberOfProcessors = static_cast<DWORD>(std::max(1L, sysconf(_SC_NPROCESSORS_ONLN)));
  out->dwProcessorType = 586;
  out->wProcessorLevel = 6;
}

// --- files ----------------------------------------------------------------------------------
HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD, HANDLE) {
  if (!name || !*name) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return INVALID_HANDLE_VALUE;
  }
  const Where w = Locate(name);
  const bool write = access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA);
  struct stat st;
  const bool hostExists = HostStat(w.host, &st);
  const bool packed = w.game && !hostExists && g_packedFiles.count(w.rel);
  if (hostExists && S_ISDIR(st.st_mode)) {
    SetLastError(ERROR_ACCESS_DENIED);
    return INVALID_HANDLE_VALUE;
  }
  const bool exists = hostExists || packed;
  switch (disposition) {
    case CREATE_NEW:
      if (exists) {
        SetLastError(ERROR_FILE_EXISTS);
        return INVALID_HANDLE_VALUE;
      }
      break;
    case OPEN_EXISTING:
    case TRUNCATE_EXISTING:
      if (!exists) {
        SetLastError(w.game && !w.rel.empty() && w.rel.find('/') != std::string::npos &&
                             !PackedDir(w.rel.substr(0, w.rel.find_last_of('/')))
                         ? ERROR_PATH_NOT_FOUND
                         : ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
      }
      break;
    default: break;
  }
  if (packed && !write) {
    auto f = OpenPacked(w.rel);
    if (!f) {
      SetLastError(ERROR_FILE_NOT_FOUND);
      return INVALID_HANDLE_VALUE;
    }
    SetLastError(disposition == OPEN_ALWAYS || disposition == CREATE_ALWAYS ? ERROR_ALREADY_EXISTS : 0);
    return AddHandle(f);
  }
  if (packed && write && disposition != CREATE_ALWAYS && disposition != TRUNCATE_EXISTING && !CopyOut(w.rel, w.host)) {
    SetLastError(ERROR_ACCESS_DENIED);
    return INVALID_HANDLE_VALUE;
  }
  int flags = write ? ((access & GENERIC_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
  if (disposition == CREATE_ALWAYS || disposition == TRUNCATE_EXISTING) flags |= O_TRUNC;
  if (disposition == CREATE_NEW || disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS) flags |= O_CREAT;
  if (flags & (O_CREAT | O_TRUNC) && !write) flags = (flags & ~O_RDONLY) | O_RDWR;
  if (flags & O_CREAT) MakeParents(w.host);
  const int fd = open(w.host.c_str(), flags | O_CLOEXEC, 0644);
  if (fd < 0) {
    SetLastError(ErrnoError());
    return INVALID_HANDLE_VALUE;
  }
  auto f = std::make_shared<File>();
  f->fd = fd;
  f->writable = write || (flags & O_RDWR);
  f->hostPath = w.host;
  SetLastError(exists && (disposition == OPEN_ALWAYS || disposition == CREATE_ALWAYS) ? ERROR_ALREADY_EXISTS : 0);
  return AddHandle(f);
}
HANDLE CreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition, DWORD flags,
                   HANDLE templ) {
  std::string n;
  if (name)
    for (; *name; ++name) n += static_cast<char>(*name < 0x100 ? *name : '?');
  return CreateFileA(n.c_str(), access, share, sa, disposition, flags, templ);
}

namespace {
int64_t Size(const File& f) {
  if (f.length >= 0) return f.length;
  struct stat st;
  return fstat(f.fd, &st) == 0 ? st.st_size : 0;
}
}  // namespace

BOOL ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD read, LPOVERLAPPED ov) {
  auto f = GetAs<File>(h);
  if (read) *read = 0;
  if (!f) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  int64_t pos = ov ? (static_cast<int64_t>(ov->OffsetHigh) << 32 | ov->Offset) : f->pos;
  int64_t want = n;
  if (f->length >= 0) want = std::max<int64_t>(0, std::min<int64_t>(want, f->length - pos));
  ssize_t got = 0;
  if (f->inMemory) {
    std::memcpy(buf, f->memory.data() + pos, static_cast<size_t>(want));
    got = static_cast<ssize_t>(want);
  } else if (want > 0) {
    if (!f->owned && f->fd <= 2) {
      got = ::read(f->fd, buf, static_cast<size_t>(want));
    } else {
      while (got < want) {
        const ssize_t r = pread(f->fd, static_cast<char*>(buf) + got, static_cast<size_t>(want - got), f->base + pos + got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += r;
      }
    }
    if (got < 0) {
      SetLastError(ErrnoError());
      return FALSE;
    }
  }
  if (!ov) f->pos = pos + got;
  if (read) *read = static_cast<DWORD>(got);
  return TRUE;
}

BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD n, LPDWORD written, LPOVERLAPPED ov) {
  auto f = GetAs<File>(h);
  if (written) *written = 0;
  if (!f || !f->writable || f->length >= 0) {
    SetLastError(f ? ERROR_ACCESS_DENIED : ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ssize_t done;
  if (!f->owned && f->fd <= 2) {
    done = ::write(f->fd, buf, n);
  } else {
    const int64_t pos = ov ? (static_cast<int64_t>(ov->OffsetHigh) << 32 | ov->Offset) : f->pos;
    done = pwrite(f->fd, buf, n, pos);
    if (done > 0 && !ov) f->pos = pos + done;
  }
  if (done < 0) {
    SetLastError(ErrnoError());
    return FALSE;
  }
  if (written) *written = static_cast<DWORD>(done);
  return TRUE;
}

BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER distance, PLARGE_INTEGER out, DWORD method) {
  auto f = GetAs<File>(h);
  if (!f) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  const int64_t from = method == FILE_BEGIN ? 0 : method == FILE_CURRENT ? f->pos : Size(*f);
  const int64_t to = from + distance.QuadPart;
  if (to < 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  f->pos = to;
  if (out) out->QuadPart = to;
  return TRUE;
}
DWORD SetFilePointer(HANDLE h, LONG distance, PLONG high, DWORD method) {
  LARGE_INTEGER d, out;
  d.QuadPart = high ? (static_cast<int64_t>(*high) << 32 | static_cast<uint32_t>(distance)) : distance;
  if (!SetFilePointerEx(h, d, &out, method)) return INVALID_SET_FILE_POINTER;
  if (high) *high = out.HighPart;
  return out.LowPart;
}
DWORD GetFileSize(HANDLE h, LPDWORD high) {
  auto f = GetAs<File>(h);
  if (!f) return INVALID_FILE_SIZE;
  const int64_t s = Size(*f);
  if (high) *high = static_cast<DWORD>(s >> 32);
  return static_cast<DWORD>(s);
}
BOOL GetFileSizeEx(HANDLE h, PLARGE_INTEGER out) {
  auto f = GetAs<File>(h);
  if (!f) return FALSE;
  out->QuadPart = Size(*f);
  return TRUE;
}
BOOL SetEndOfFile(HANDLE h) {
  auto f = GetAs<File>(h);
  if (!f || !f->writable) return FALSE;
  return ftruncate(f->fd, f->pos) == 0;
}
BOOL FlushFileBuffers(HANDLE h) {
  auto f = GetAs<File>(h);
  return f && (f->length >= 0 || fsync(f->fd) == 0 || true);
}
BOOL GetFileTime(HANDLE h, LPFILETIME created, LPFILETIME accessed, LPFILETIME written) {
  auto f = GetAs<File>(h);
  if (!f) return FALSE;
  FILETIME t = g_packedTime;
  struct stat st;
  if (f->length < 0 && fstat(f->fd, &st) == 0) t = StatTime(st);
  if (created) *created = t;
  if (accessed) *accessed = t;
  if (written) *written = t;
  return TRUE;
}

DWORD GetFileAttributesA(LPCSTR name) {
  if (!name) return INVALID_FILE_ATTRIBUTES;
  const Where w = Locate(name);
  struct stat st;
  if (HostStat(w.host, &st)) return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
  if (w.game) {
    if (w.rel.empty() || PackedDir(w.rel)) return FILE_ATTRIBUTE_DIRECTORY;
    if (g_packedFiles.count(w.rel)) return FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY;
  }
  SetLastError(ERROR_FILE_NOT_FOUND);
  return INVALID_FILE_ATTRIBUTES;
}
DWORD GetFileAttributesW(LPCWSTR name) {
  std::string n;
  if (name)
    for (; *name; ++name) n += static_cast<char>(*name);
  if (!n.empty() && n[0] == '/') {
    struct stat st;
    if (stat(n.c_str(), &st) != 0) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
  }
  return GetFileAttributesA(n.c_str());
}
BOOL SetFileAttributesA(LPCSTR, DWORD) { return TRUE; }
BOOL CreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES) {
  const Where w = Locate(name);
  if (GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES) {
    SetLastError(ERROR_ALREADY_EXISTS);
    return FALSE;
  }
  MakeParents(w.host);
  if (mkdir(w.host.c_str(), 0755) != 0) {
    SetLastError(ErrnoError());
    return FALSE;
  }
  return TRUE;
}
BOOL CreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
  std::string n;
  for (; name && *name; ++name) n += static_cast<char>(*name);
  return CreateDirectoryA(n.c_str(), sa);
}
BOOL RemoveDirectoryA(LPCSTR name) {
  if (rmdir(Locate(name).host.c_str()) != 0) {
    SetLastError(ErrnoError());
    return FALSE;
  }
  return TRUE;
}
BOOL DeleteFileA(LPCSTR name) {
  const Where w = Locate(name);
  if (unlink(w.host.c_str()) != 0) {
    // A packaged file cannot be deleted.
    SetLastError(w.game && g_packedFiles.count(w.rel) ? ERROR_ACCESS_DENIED : ErrnoError());
    return FALSE;
  }
  return TRUE;
}
BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL failIfExists) {
  HANDLE in = CreateFileA(from, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (in == INVALID_HANDLE_VALUE) return FALSE;
  HANDLE out = CreateFileA(to, GENERIC_WRITE, 0, nullptr, failIfExists ? CREATE_NEW : CREATE_ALWAYS, 0, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    CloseHandle(in);
    return FALSE;
  }
  std::vector<uint8_t> buf(1 << 20);
  DWORD n = 0;
  BOOL ok = TRUE;
  while (ReadFile(in, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) && n) {
    DWORD w = 0;
    if (!WriteFile(out, buf.data(), n, &w, nullptr) || w != n) {
      ok = FALSE;
      break;
    }
  }
  CloseHandle(in);
  CloseHandle(out);
  return ok;
}
BOOL MoveFileA(LPCSTR from, LPCSTR to) {
  const Where a = Locate(from), b = Locate(to);
  struct stat st;
  if (HostStat(b.host, &st)) {
    SetLastError(ERROR_ALREADY_EXISTS);
    return FALSE;
  }
  MakeParents(b.host);
  if (rename(a.host.c_str(), b.host.c_str()) == 0) return TRUE;
  if (CopyFileA(from, to, TRUE)) {
    DeleteFileA(from);
    return TRUE;
  }
  return FALSE;
}
DWORD GetFullPathNameA(LPCSTR name, DWORD size, LPSTR out, LPSTR* filePart) {
  const std::string abs = Absolute(name);
  const DWORD n = static_cast<DWORD>(abs.size());
  if (!out || size <= n) return n + 1;
  std::memcpy(out, abs.c_str(), n + 1);
  if (filePart) {
    const size_t slash = abs.find_last_of('\\');
    *filePart = slash == std::string::npos || slash + 1 == abs.size() ? nullptr : out + slash + 1;
  }
  return n;
}

HANDLE FindFirstFileA(LPCSTR pattern, LPWIN32_FIND_DATAA out) {
  if (!pattern) return INVALID_HANDLE_VALUE;
  // "<dir>\<mask>"
  std::string p = pattern;
  for (char& c : p)
    if (c == '/') c = '\\';
  const size_t slash = p.find_last_of('\\');
  const std::string dirPart = slash == std::string::npos ? "." : p.substr(0, slash + 1);
  const std::string mask = slash == std::string::npos ? p : p.substr(slash + 1);
  const Where w = Locate(dirPart.c_str());
  auto find = std::make_shared<Find>();
  std::set<std::string> seen;
  auto add = [&](const std::string& name, bool dir, int64_t size, FILETIME t) {
    if (!Match(mask.c_str(), name.c_str()) || !seen.insert(Lower(name)).second) return;
    WIN32_FIND_DATAA d{};
    d.dwFileAttributes = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    d.ftCreationTime = d.ftLastAccessTime = d.ftLastWriteTime = t;
    d.nFileSizeHigh = static_cast<DWORD>(size >> 32);
    d.nFileSizeLow = static_cast<DWORD>(size);
    std::snprintf(d.cFileName, sizeof d.cFileName, "%s", name.c_str());
    find->items.push_back(d);
  };
  bool dirExists = false;
  if (DIR* d = opendir(w.host.c_str())) {
    dirExists = true;
    while (dirent* e = readdir(d)) {
      struct stat st;
      if (stat((w.host + "/" + e->d_name).c_str(), &st) != 0) continue;
      add(e->d_name, S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0 : st.st_size, StatTime(st));
    }
    closedir(d);
  }
  if (w.game) {
    auto it = g_packedDirs.find(w.rel);
    if (it != g_packedDirs.end()) {
      dirExists = true;
      add(".", true, 0, g_packedTime);
      add("..", true, 0, g_packedTime);
      for (const std::string& name : it->second) {
        const std::string rel = w.rel.empty() ? name : w.rel + "/" + name;
        auto file = g_packedFiles.find(rel);
        add(name, file == g_packedFiles.end(), file == g_packedFiles.end() ? 0 : file->second.size, g_packedTime);
      }
    }
  }
  if (find->items.empty()) {
    SetLastError(dirExists ? ERROR_FILE_NOT_FOUND : ERROR_PATH_NOT_FOUND);
    return INVALID_HANDLE_VALUE;
  }
  // In the order NTFS lists a folder (games count on it): by the names in
  // upper case, "." and ".." first.
  auto key = [](const WIN32_FIND_DATAA& d) {
    std::string k = d.cFileName;
    for (char& c : k) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return k;
  };
  std::stable_sort(find->items.begin(), find->items.end(),
                   [&](const WIN32_FIND_DATAA& a, const WIN32_FIND_DATAA& b) { return key(a) < key(b); });
  *out = find->items[0];
  find->next = 1;
  return AddHandle(find);
}
BOOL FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA out) {
  auto f = GetAs<Find>(h);
  if (!f) return FALSE;
  if (f->next >= f->items.size()) {
    SetLastError(ERROR_NO_MORE_FILES);
    return FALSE;
  }
  *out = f->items[f->next++];
  return TRUE;
}
BOOL FindClose(HANDLE h) { return CloseHandle(h); }

DWORD GetTempPathA(DWORD size, LPSTR out) {
  static const char kTemp[] = "C:\\Temp\\";
  if (size < sizeof kTemp) return sizeof kTemp;
  std::memcpy(out, kTemp, sizeof kTemp);
  return sizeof kTemp - 1;
}
UINT GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out) {
  static std::atomic<UINT> next{1};
  const UINT u = unique ? unique : next++;
  std::snprintf(out, MAX_PATH, "%s\\%.3s%04X.tmp", dir, prefix ? prefix : "", u & 0xFFFF);
  if (!unique) {
    HANDLE h = CreateFileA(out, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
  return u;
}
UINT GetDriveTypeA(LPCSTR) { return DRIVE_FIXED; }
BOOL GetDiskFreeSpaceA(LPCSTR, LPDWORD sectorsPerCluster, LPDWORD bytesPerSector, LPDWORD freeClusters,
                       LPDWORD totalClusters) {
  struct statvfs vs{};
  statvfs(g_dataDir.c_str(), &vs);
  const uint64_t freeBytes = static_cast<uint64_t>(vs.f_bavail) * vs.f_frsize;
  const uint64_t total = static_cast<uint64_t>(vs.f_blocks) * vs.f_frsize;
  if (sectorsPerCluster) *sectorsPerCluster = 8;
  if (bytesPerSector) *bytesPerSector = 512;
  if (freeClusters) *freeClusters = static_cast<DWORD>(std::min<uint64_t>(freeBytes / 4096, 0x7FFFFFFF));
  if (totalClusters) *totalClusters = static_cast<DWORD>(std::min<uint64_t>(total / 4096, 0x7FFFFFFF));
  return TRUE;
}
BOOL GetVolumeInformationA(LPCSTR, LPSTR name, DWORD nameSize, LPDWORD serial, LPDWORD maxComponent, LPDWORD flags,
                           LPSTR fsName, DWORD fsNameSize) {
  if (name && nameSize) std::snprintf(name, nameSize, "THIEFRESHADOWED");
  if (serial) *serial = 0x7E3C0001;
  if (maxComponent) *maxComponent = 255;
  if (flags) *flags = 0;
  if (fsName && fsNameSize) std::snprintf(fsName, fsNameSize, "NTFS");
  return TRUE;
}
int OpenFile(LPCSTR name, LPOFSTRUCT of, UINT style) {
  if (of) {
    std::memset(of, 0, sizeof *of);
    of->cBytes = sizeof *of;
    GetFullPathNameA(name, sizeof of->szPathName, of->szPathName, nullptr);
  }
  if (style & OF_DELETE) return DeleteFileA(name) ? 1 : HFILE_ERROR;
  if (style & OF_EXIST) return GetFileAttributesA(name) != INVALID_FILE_ATTRIBUTES ? 1 : HFILE_ERROR;
  const DWORD access = (style & OF_WRITE) ? GENERIC_WRITE : (style & OF_READWRITE) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
  HANDLE h = CreateFileA(name, access, 0, nullptr, (style & OF_CREATE) ? CREATE_ALWAYS : OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (of) of->nErrCode = static_cast<WORD>(GetLastError());
    return HFILE_ERROR;
  }
  return static_cast<int>(reinterpret_cast<intptr_t>(h));
}
BOOL SetCurrentDirectoryA(LPCSTR dir) {
  if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return FALSE;
  }
  const std::string abs = Absolute(dir);
  std::lock_guard<std::mutex> lock(g_pathLock);
  g_cwd = abs;
  return TRUE;
}
BOOL SetCurrentDirectoryW(LPCWSTR dir) {
  std::string n;
  for (; dir && *dir; ++dir) n += static_cast<char>(*dir);
  return SetCurrentDirectoryA(n.c_str());
}
DWORD GetCurrentDirectoryA(DWORD size, LPSTR out) {
  std::lock_guard<std::mutex> lock(g_pathLock);
  const DWORD n = static_cast<DWORD>(g_cwd.size());
  if (!out || size <= n) return n + 1;
  std::memcpy(out, g_cwd.c_str(), n + 1);
  return n;
}
UINT GetWindowsDirectoryA(LPSTR out, UINT size) {
  return static_cast<UINT>(std::snprintf(out, size, "C:\\Windows"));
}
UINT GetSystemDirectoryA(LPSTR out, UINT size) {
  return static_cast<UINT>(std::snprintf(out, size, "C:\\Windows\\System32"));
}
BOOL GetComputerNameA(LPSTR out, LPDWORD size) {
  if (!size || *size < 16) return FALSE;
  std::strcpy(out, "THIEFRESHADOWED");
  *size = 15;
  return TRUE;
}
BOOL GetUserNameA(LPSTR out, LPDWORD size) {
  if (!size || *size < 7) return FALSE;
  std::strcpy(out, "Player");
  *size = 7;
  return TRUE;
}
DWORD GetProfileStringA(LPCSTR, LPCSTR, LPCSTR def, LPSTR out, DWORD size) {
  if (!size) return 0;
  std::snprintf(out, size, "%s", def ? def : "");
  return static_cast<DWORD>(std::strlen(out));
}

namespace {
std::string IniPath(LPCWSTR file) {
  std::string p;
  for (; file && *file; ++file) p += static_cast<char>(*file);
  return p.empty() || p[0] == '/' ? p : Locate(p.c_str()).host;
}
std::string NarrowW(LPCWSTR s) {
  std::string r;
  for (; s && *s; ++s) r += static_cast<char>(*s < 0x100 ? *s : '?');
  return r;
}
}  // namespace

DWORD GetPrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD size, LPCWSTR file) {
  std::lock_guard<std::mutex> lock(g_iniLock);
  std::vector<std::string> lines;
  std::wstring value = def ? def : L"";
  if (app && key && ReadLines(IniPath(file), &lines)) {
    const std::string section = Lower(NarrowW(app)), name = Lower(NarrowW(key));
    bool in = false;
    for (const std::string& raw : lines) {
      const std::string l = Trim(raw);
      if (!l.empty() && l[0] == '[') {
        in = Lower(Trim(l.substr(1, l.find(']') - 1))) == section;
        continue;
      }
      if (!in) continue;
      const size_t eq = l.find('=');
      if (eq == std::string::npos || Lower(Trim(l.substr(0, eq))) != name) continue;
      std::string v = Trim(l.substr(eq + 1));
      if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) v = v.substr(1, v.size() - 2);
      value.clear();
      for (unsigned char c : v) value += static_cast<wchar_t>(c);
      break;
    }
  }
  if (!size) return 0;
  const DWORD n = static_cast<DWORD>(std::min<size_t>(value.size(), size - 1));
  std::memcpy(out, value.data(), n * sizeof(wchar_t));
  out[n] = 0;
  return n;
}

BOOL WritePrivateProfileStringW(LPCWSTR app, LPCWSTR key, LPCWSTR value, LPCWSTR file) {
  std::lock_guard<std::mutex> lock(g_iniLock);
  const std::string path = IniPath(file);
  std::vector<std::string> lines;
  ReadLines(path, &lines);
  const std::string section = NarrowW(app), name = NarrowW(key), v = NarrowW(value);
  const std::string lsection = Lower(section), lname = Lower(name);
  bool in = false, done = false;
  size_t sectionEnd = std::string::npos;
  for (size_t i = 0; i < lines.size() && !done; ++i) {
    const std::string l = Trim(lines[i]);
    if (!l.empty() && l[0] == '[') {
      if (in) {
        sectionEnd = i;
        break;
      }
      in = Lower(Trim(l.substr(1, l.find(']') - 1))) == lsection;
      if (in) sectionEnd = lines.size();
      continue;
    }
    if (!in) continue;
    const size_t eq = l.find('=');
    if (eq != std::string::npos && Lower(Trim(l.substr(0, eq))) == lname) {
      if (value) lines[i] = name + "=" + v;
      else lines.erase(lines.begin() + static_cast<long>(i));
      done = true;
    }
  }
  if (!done && value) {
    if (sectionEnd == std::string::npos) {
      lines.push_back("[" + section + "]");
      lines.push_back(name + "=" + v);
    } else {
      // After the section's last non-empty line.
      size_t at = sectionEnd;
      while (at > 0 && Trim(lines[at - 1]).empty()) --at;
      lines.insert(lines.begin() + static_cast<long>(at), name + "=" + v);
    }
  }
  MakeParents(path);
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return FALSE;
  for (const std::string& l : lines) std::fprintf(f, "%s\r\n", l.c_str());
  std::fclose(f);
  return TRUE;
}

namespace {
std::mutex g_atomLock;
std::map<std::string, ATOM> g_atoms;
ATOM g_nextAtom = 0xC000;
}  // namespace
ATOM GlobalAddAtomA(LPCSTR name) {
  std::lock_guard<std::mutex> lock(g_atomLock);
  const std::string k = Lower(name ? name : "");
  auto it = g_atoms.find(k);
  if (it != g_atoms.end()) return it->second;
  return g_atoms[k] = g_nextAtom++;
}
ATOM GlobalDeleteAtom(ATOM) { return 0; }

// --- text ----------------------------------------------------------------------------------
namespace {
// Code page 1252's 0x80-0x9F; the rest is Latin-1.
const char16_t k1252[32] = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                            0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                            0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
char16_t From1252(unsigned char c) { return c >= 0x80 && c < 0xA0 ? k1252[c - 0x80] : c; }
int To1252(char16_t w) {
  if (w < 0x80 || (w >= 0xA0 && w < 0x100)) return w;
  for (int i = 0; i < 32; ++i)
    if (k1252[i] == w) return 0x80 + i;
  return -1;
}
char16_t Lower16(char16_t c) {
  if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) return static_cast<char16_t>(c + 32);
  return c;
}
char16_t Upper16(char16_t c) {
  if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) return static_cast<char16_t>(c - 32);
  return c;
}
WORD CType(char16_t c) {
  WORD t = 0;
  if (Upper16(c) != c || (c >= 0xE0 && c <= 0xFF)) t |= C1_LOWER | C1_ALPHA;
  if (Lower16(c) != c) t |= C1_UPPER | C1_ALPHA;
  if (c >= '0' && c <= '9') t |= C1_DIGIT;
  if (c == ' ' || (c >= 9 && c <= 13)) t |= C1_SPACE;
  if (c == ' ' || c == '\t') t |= C1_BLANK;
  if (c < 32 || c == 127) t |= C1_CNTRL;
  if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) t |= C1_XDIGIT;
  if (c > 32 && c < 127 && !(t & (C1_ALPHA | C1_DIGIT))) t |= C1_PUNCT;
  return t;
}
}  // namespace

UINT GetACP() { return 1252; }
UINT GetOEMCP() { return 437; }
BOOL GetCPInfo(UINT, LPCPINFO out) {
  std::memset(out, 0, sizeof *out);
  out->MaxCharSize = 1;
  out->DefaultChar[0] = '?';
  return TRUE;
}
BOOL IsValidCodePage(UINT cp) { return cp == 1252 || cp == 437 || cp == CP_UTF8; }
BOOL IsValidLocale(LCID, DWORD) { return TRUE; }
LCID GetUserDefaultLCID() { return 0x0409; }
LANGID GetUserDefaultLangID() { return 0x0409; }

namespace {
std::string LocaleString(LCTYPE type) {
  switch (type & 0xFFFF) {
    case 0x0001: return "0409";            // LOCALE_ILANGUAGE
    case 0x0002: return "English (United States)";
    case 0x0003: return "ENU";             // LOCALE_SABBREVLANGNAME
    case 0x0005: return "1";               // LOCALE_ICOUNTRY
    case 0x0007: return "USA";
    case 0x000B: return "437";             // LOCALE_IDEFAULTCODEPAGE
    case 0x1004: return "1252";            // LOCALE_IDEFAULTANSICODEPAGE
    case 0x000C: return ",";               // LOCALE_SLIST
    case 0x000E: return ".";               // LOCALE_SDECIMAL
    case 0x000F: return ",";               // LOCALE_STHOUSAND
    case 0x0014: return "$";
    case 0x1001: return "English";
    case 0x1002: return "United States";
    case 0x0059: return "en";
    case 0x005A: return "US";
    default: return "";
  }
}
}  // namespace
int GetLocaleInfoA(LCID, LCTYPE type, LPSTR out, int size) {
  const std::string s = LocaleString(type);
  const int n = static_cast<int>(s.size()) + 1;
  if (!size) return n;
  if (size < n) return 0;
  std::memcpy(out, s.c_str(), static_cast<size_t>(n));
  return n;
}
int GetLocaleInfoW(LCID, LCTYPE type, WCHAR16* out, int size) {
  const std::string s = LocaleString(type);
  const int n = static_cast<int>(s.size()) + 1;
  if (!size) return n;
  if (size < n) return 0;
  for (int i = 0; i < n; ++i) out[i] = static_cast<unsigned char>(s.c_str()[i]);
  return n;
}
BOOL GetStringTypeA(LCID, DWORD, LPCSTR s, int n, LPWORD out) {
  if (n < 0) n = static_cast<int>(std::strlen(s)) + 1;
  for (int i = 0; i < n; ++i) out[i] = CType(From1252(static_cast<unsigned char>(s[i])));
  return TRUE;
}
BOOL GetStringTypeW(DWORD, const WCHAR16* s, int n, LPWORD out) {
  if (n < 0) {
    n = 0;
    while (s[n]) ++n;
    ++n;
  }
  for (int i = 0; i < n; ++i) out[i] = CType(s[i]);
  return TRUE;
}
int LCMapStringW(LCID, DWORD flags, const WCHAR16* s, int n, WCHAR16* out, int size) {
  if (n < 0) {
    n = 0;
    while (s[n]) ++n;
    ++n;
  }
  if (!size) return n;
  if (size < n) return 0;
  for (int i = 0; i < n; ++i)
    out[i] = (flags & LCMAP_LOWERCASE) ? Lower16(s[i]) : (flags & LCMAP_UPPERCASE) ? Upper16(s[i]) : s[i];
  return n;
}
int LCMapStringA(LCID lcid, DWORD flags, LPCSTR s, int n, LPSTR out, int size) {
  if (n < 0) n = static_cast<int>(std::strlen(s)) + 1;
  if (!size) return n;
  if (size < n) return 0;
  for (int i = 0; i < n; ++i) {
    WCHAR16 w = From1252(static_cast<unsigned char>(s[i])), m;
    LCMapStringW(lcid, flags, &w, 1, &m, 1);
    const int c = To1252(m);
    out[i] = static_cast<char>(c < 0 ? s[i] : c);
  }
  return n;
}
int CompareStringW(LCID, DWORD flags, const WCHAR16* a, int na, const WCHAR16* b, int nb) {
  auto len = [](const WCHAR16* s, int n) {
    if (n >= 0) return n;
    int k = 0;
    while (s[k]) ++k;
    return k;
  };
  na = len(a, na);
  nb = len(b, nb);
  for (int i = 0; i < na && i < nb; ++i) {
    WCHAR16 x = a[i], y = b[i];
    if (flags & NORM_IGNORECASE) {
      x = Lower16(x);
      y = Lower16(y);
    }
    if (x != y) return x < y ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
  }
  return na == nb ? CSTR_EQUAL : na < nb ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
}
int CompareStringA(LCID lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb) {
  if (na < 0) na = static_cast<int>(std::strlen(a));
  if (nb < 0) nb = static_cast<int>(std::strlen(b));
  std::u16string wa, wb;
  for (int i = 0; i < na; ++i) wa += From1252(static_cast<unsigned char>(a[i]));
  for (int i = 0; i < nb; ++i) wb += From1252(static_cast<unsigned char>(b[i]));
  return CompareStringW(lcid, flags, wa.data(), na, wb.data(), nb);
}
int MultiByteToWideChar(UINT cp, DWORD, LPCSTR s, int n, WCHAR16* out, int size) {
  if (n < 0) n = static_cast<int>(std::strlen(s)) + 1;
  std::u16string w;
  if (cp == CP_UTF8) {
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    for (int i = 0; i < n;) {
      unsigned c = p[i];
      const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
      uint32_t v = c & (0x3F >> more);
      for (int k = 1; k <= more && i + k < n; ++k) v = v << 6 | (p[i + k] & 0x3F);
      if (v >= 0x10000) {
        v -= 0x10000;
        w += static_cast<char16_t>(0xD800 + (v >> 10));
        w += static_cast<char16_t>(0xDC00 + (v & 0x3FF));
      } else {
        w += static_cast<char16_t>(v);
      }
      i += more + 1;
    }
  } else {
    for (int i = 0; i < n; ++i) w += From1252(static_cast<unsigned char>(s[i]));
  }
  if (!size) return static_cast<int>(w.size());
  if (size < static_cast<int>(w.size())) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return 0;
  }
  std::memcpy(out, w.data(), w.size() * 2);
  return static_cast<int>(w.size());
}
int WideCharToMultiByte(UINT cp, DWORD, const WCHAR16* s, int n, LPSTR out, int size, LPCSTR defaultChar,
                        LPBOOL usedDefault) {
  if (n < 0) {
    n = 0;
    while (s[n]) ++n;
    ++n;
  }
  std::string r;
  if (usedDefault) *usedDefault = FALSE;
  for (int i = 0; i < n; ++i) {
    uint32_t c = s[i];
    if (cp == CP_UTF8) {
      if (c >= 0xD800 && c < 0xDC00 && i + 1 < n) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
      if (c < 0x80) {
        r += static_cast<char>(c);
      } else if (c < 0x800) {
        r += static_cast<char>(0xC0 | c >> 6);
        r += static_cast<char>(0x80 | (c & 0x3F));
      } else if (c < 0x10000) {
        r += static_cast<char>(0xE0 | c >> 12);
        r += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        r += static_cast<char>(0x80 | (c & 0x3F));
      } else {
        r += static_cast<char>(0xF0 | c >> 18);
        r += static_cast<char>(0x80 | (c >> 12 & 0x3F));
        r += static_cast<char>(0x80 | (c >> 6 & 0x3F));
        r += static_cast<char>(0x80 | (c & 0x3F));
      }
    } else {
      const int b = To1252(static_cast<char16_t>(c));
      if (b < 0) {
        r += defaultChar ? *defaultChar : '?';
        if (usedDefault) *usedDefault = TRUE;
      } else {
        r += static_cast<char>(b);
      }
    }
  }
  if (!size) return static_cast<int>(r.size());
  if (size < static_cast<int>(r.size())) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return 0;
  }
  std::memcpy(out, r.data(), r.size());
  return static_cast<int>(r.size());
}
DWORD CharLowerBuffA(LPSTR s, DWORD n) {
  LCMapStringA(0, LCMAP_LOWERCASE, s, static_cast<int>(n), s, static_cast<int>(n));
  return n;
}
LPSTR CharLowerA(LPSTR s) {
  if (IS_INTRESOURCE(s)) return reinterpret_cast<LPSTR>(static_cast<uintptr_t>(std::tolower(static_cast<int>(reinterpret_cast<uintptr_t>(s)))));
  CharLowerBuffA(s, static_cast<DWORD>(std::strlen(s)));
  return s;
}
LPSTR CharUpperA(LPSTR s) {
  if (IS_INTRESOURCE(s)) return reinterpret_cast<LPSTR>(static_cast<uintptr_t>(std::toupper(static_cast<int>(reinterpret_cast<uintptr_t>(s)))));
  const int n = static_cast<int>(std::strlen(s));
  LCMapStringA(0, LCMAP_UPPERCASE, s, n, s, n);
  return s;
}
LPSTR CharNextA(LPCSTR s) { return const_cast<LPSTR>(*s ? s + 1 : s); }

// --- modules -------------------------------------------------------------------------------
HMODULE GetModuleHandleA(LPCSTR) { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x400000)); }
HMODULE GetModuleHandleW(LPCWSTR) { return GetModuleHandleA(nullptr); }
DWORD GetModuleFileNameA(HMODULE, LPSTR out, DWORD size) {
  // The host's "program": in its data folder, so t3r.ini and t3r.log go there.
  const std::string p = g_dataDir + "/ThiefReshadowed";
  if (!size) return 0;
  const DWORD n = static_cast<DWORD>(std::min<size_t>(p.size(), size - 1));
  std::memcpy(out, p.c_str(), n);
  out[n] = 0;
  return n;
}
DWORD GetModuleFileNameW(HMODULE m, LPWSTR out, DWORD size) {
  char buf[1024];
  const DWORD n = GetModuleFileNameA(m, buf, std::min<DWORD>(size, sizeof buf));
  for (DWORD i = 0; i <= n && i < size; ++i) out[i] = static_cast<unsigned char>(buf[i]);
  return n;
}
BOOL SetDllDirectoryW(LPCWSTR) { return TRUE; }

// --- registry ------------------------------------------------------------------------------
LSTATUS RegOpenKeyExA(HKEY, LPCSTR, DWORD, REGSAM, PHKEY out) {
  if (out) *out = nullptr;
  return ERROR_FILE_NOT_FOUND;
}
LSTATUS RegQueryValueExA(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD) { return ERROR_FILE_NOT_FOUND; }
LSTATUS RegCloseKey(HKEY) { return ERROR_SUCCESS; }
