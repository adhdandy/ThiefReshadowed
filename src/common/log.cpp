#include "common/log.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

#if defined(_WIN32)
#include <share.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__ANDROID__)
#include <android/log.h>
#include <unistd.h>
#else
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace t3r::log {
namespace {

std::mutex g_lock;
std::FILE* g_file = nullptr;

unsigned long ThreadId() {
#if defined(_WIN32)
  return GetCurrentThreadId();
#elif defined(__APPLE__)
  uint64_t id = 0;
  pthread_threadid_np(nullptr, &id);
  return static_cast<unsigned long>(id);
#elif defined(__ANDROID__)
  return static_cast<unsigned long>(gettid());
#else
  return static_cast<unsigned long>(syscall(SYS_gettid));  // gettid() needs glibc 2.30
#endif
}

#if defined(_WIN32)
constexpr char kEol[] = "\r\n";
#else
constexpr char kEol[] = "\n";
#endif

}  // namespace

void Open(const wchar_t* path) {
  std::lock_guard<std::mutex> l(g_lock);
  if (g_file) return;
#if defined(_WIN32)
  g_file = _wfsopen(path, L"wb", _SH_DENYWR);  // others may read it while the game runs
#else
  // The compatibility layer's wide paths hold the path's bytes.
  std::string bytes;
  for (; *path; ++path) bytes += static_cast<char>(*path);
  g_file = std::fopen(bytes.c_str(), "wb");
#endif
}

void Write(const char* fmt, ...) {
  char buf[2048];
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  const int ms = static_cast<int>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  int n = std::snprintf(buf, sizeof(buf), "[%02d:%02d:%02d.%03d][%5lu] ", tm.tm_hour, tm.tm_min, tm.tm_sec, ms,
                        ThreadId());
  va_list ap;
  va_start(ap, fmt);
  const int room = static_cast<int>(sizeof(buf)) - n - 3;
  const int m = std::vsnprintf(buf + n, room, fmt, ap);
  va_end(ap);
  n += (m < 0) ? static_cast<int>(std::strlen(buf + n)) : (m < room ? m : room - 1);
  std::memcpy(buf + n, kEol, sizeof(kEol));  // with the terminator
  {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_file) {
      std::fwrite(buf, 1, n + sizeof(kEol) - 1, g_file);
      std::fflush(g_file);
    }
  }
#if defined(_WIN32)
  buf[n] = '\n';
  buf[n + 1] = 0;
  OutputDebugStringA(buf);
#elif defined(__ANDROID__)
  buf[n] = 0;
  __android_log_write(ANDROID_LOG_INFO, "ThiefReshadowed", buf);
#endif
}

void Close() {
  std::lock_guard<std::mutex> l(g_lock);
  if (g_file) {
    std::fclose(g_file);
    g_file = nullptr;
  }
}

}  // namespace t3r::log
