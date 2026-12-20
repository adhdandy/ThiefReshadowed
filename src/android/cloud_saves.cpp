// The saves as one file, for the player's Google Drive. The activity
// (src/android/java, GameActivity) uploads it; this makes it and takes it
// apart, in <dataDir>/cloud:
//
//   saves.dat    the files under game/saves (the game's SaveGamePath) and the
//                settings files, each compressed (a save shrinks to a third).
//   restore.dat  such a file from Drive, which the player chose to use. It
//                replaces the phone's saves as the app starts; those go to
//                replaced.dat, in case.
//
// A thread looks for changes every few seconds. It copies only once nothing
// has changed for a turn, so never a save half written, and replaces the file
// in one step, so never half a copy is uploaded. The same saves always make
// the same bytes.
#include "android/cloud_saves.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace t3r::android {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr char kMagic[8] = {'T', '3', 'S', 'A', 'V', 'E', 'S', '1'};
constexpr uint32_t kMaxFile = 256u << 20;
constexpr auto kTurn = std::chrono::seconds(3);
constexpr const char* kSaves = "game/saves";
// Settings the game and the host write, when they are there.
constexpr const char* kSettings[] = {"t3r.ini", "game/user.ini", "game/system/user.ini"};

struct Entry {
  std::string name;  // from dataDir, '/'-separated
  int64_t time = 0;  // the file clock's ticks
  uint64_t size = 0;
};

std::string CloudFile(const std::string& dataDir, const char* name) { return dataDir + "/cloud/" + name; }

void Say(void (*log)(const char*), const char* fmt, unsigned long long a = 0, unsigned long long b = 0) {
  char text[200];
  std::snprintf(text, sizeof text, fmt, a, b);
  if (log) log(text);
}

void Add(const std::string& dataDir, const std::string& name, std::vector<Entry>* out) {
  std::error_code ec;
  const fs::path p = dataDir + "/" + name;
  if (!fs::is_regular_file(p, ec) || ec) return;
  Entry e{name};
  e.size = fs::file_size(p, ec);
  if (ec) return;
  e.time = static_cast<int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
  if (!ec) out->push_back(e);
}

std::vector<Entry> ListSaves(const std::string& dataDir) {
  std::vector<Entry> out;
  std::error_code ec;
  const fs::path root = dataDir + "/" + kSaves;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    Add(dataDir, std::string(kSaves) + "/" + it->path().lexically_relative(root).generic_string(), &out);
  return out;
}

// What the copy depends on, as text to compare: each file's name, size and time.
std::string Signature(const std::vector<Entry>& files) {
  std::vector<std::string> lines;
  for (const Entry& e : files)
    lines.push_back(e.name + "|" + std::to_string(e.size) + "|" + std::to_string(e.time) + "\n");
  std::sort(lines.begin(), lines.end());
  std::string s;
  for (const std::string& l : lines) s += l;
  return s;
}

std::vector<Entry> ListAll(const std::string& dataDir) {
  std::vector<Entry> files = ListSaves(dataDir);
  if (files.empty()) return files;  // settings alone are not worth replacing a copy of saves
  for (const char* s : kSettings) Add(dataDir, s, &files);
  std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
  return files;
}

bool ReadAll(const std::string& path, Bytes* out) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  out->clear();
  uint8_t buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out->insert(out->end(), buf, buf + n);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  return ok;
}

// Writes beside `path`, then takes its place.
bool WriteAll(const std::string& path, const Bytes& data) {
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  const std::string temp = path + ".new";
  std::FILE* f = std::fopen(temp.c_str(), "wb");
  if (!f) return false;
  bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
  ok = std::fclose(f) == 0 && ok;
  if (ok) {
    fs::rename(temp, path, ec);
    ok = !ec;
  }
  if (!ok) fs::remove(temp, ec);
  return ok;
}

template <typename T>
void Put(Bytes* out, T v) {
  for (size_t i = 0; i < sizeof v; ++i) out->push_back(static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * i)));
}
template <typename T>
bool Take(const Bytes& in, size_t* at, T* v) {
  if (in.size() - *at < sizeof *v) return false;
  uint64_t x = 0;
  for (size_t i = 0; i < sizeof *v; ++i) x |= static_cast<uint64_t>(in[(*at)++]) << (8 * i);
  *v = static_cast<T>(x);
  return true;
}

// One file: name length, name, time, size, CRC of the contents, packed size, packed contents.
bool Pack(const std::string& dataDir, const Entry& e, Bytes* out) {
  Bytes data;
  if (!ReadAll(dataDir + "/" + e.name, &data) || data.size() != e.size || data.size() > kMaxFile) return false;
  uLongf size = compressBound(static_cast<uLong>(data.size()));
  Bytes packed(size);
  if (compress2(packed.data(), &size, data.data(), static_cast<uLong>(data.size()), Z_BEST_COMPRESSION) != Z_OK) return false;
  Put(out, static_cast<uint32_t>(e.name.size()));
  out->insert(out->end(), e.name.begin(), e.name.end());
  Put(out, e.time);
  Put(out, static_cast<uint32_t>(data.size()));
  Put(out, static_cast<uint32_t>(crc32(0, data.data(), static_cast<uInt>(data.size()))));
  Put(out, static_cast<uint32_t>(size));
  out->insert(out->end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(size));
  return true;
}

// A name from a copy stays inside the data folder's own places.
bool Safe(const std::string& name) {
  if (name.empty() || name.find("..") != std::string::npos || name.find('\\') != std::string::npos ||
      name.find('\0') != std::string::npos)
    return false;
  for (const char* s : kSettings)
    if (name == s) return true;
  return name.rfind(std::string(kSaves) + "/", 0) == 0;
}

std::mutex g_lock;
std::condition_variable g_wake;
bool g_soon = false;

void Watch(std::string dataDir, void (*log)(const char*), void (*copied)()) {
  std::string done, last;
  // What the copy on disk was made from is not recorded: the first turn makes it again.
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(g_lock);
      g_wake.wait_for(lock, kTurn, [] { return g_soon; });
      g_soon = false;
    }
    const std::string now = Signature(ListAll(dataDir));
    const bool settled = now == last;
    last = now;
    if (now.empty() || now == done || !settled) continue;
    if (WriteCloudCopy(dataDir, log)) {
      done = now;
      if (copied) copied();
    }
  }
}

}  // namespace

bool WriteCloudCopy(const std::string& dataDir, void (*log)(const char*), const char* name) {
  const std::vector<Entry> files = ListAll(dataDir);
  if (files.empty()) return false;
  Bytes out(kMagic, kMagic + sizeof kMagic);
  for (const Entry& e : files)
    if (!Pack(dataDir, e, &out)) return false;
  // Something was written meanwhile: not this time.
  if (Signature(ListAll(dataDir)) != Signature(files)) return false;
  if (!WriteAll(CloudFile(dataDir, name), out)) {
    Say(log, "cloud saves: the copy could not be written");
    return false;
  }
  Say(log, "cloud saves: packed %llu file(s), %llu bytes", files.size(), out.size());
  return true;
}

bool RestoreCloudCopy(const std::string& dataDir, void (*log)(const char*)) {
  const std::string from = CloudFile(dataDir, "restore.dat");
  Bytes in;
  if (!ReadAll(from, &in)) return false;
  std::error_code ec;
  fs::remove(from, ec);  // once, whatever comes of it
  // All of it is checked before any of it is written.
  struct File {
    std::string name;
    int64_t time;
    Bytes data;
  };
  std::vector<File> files;
  size_t at = sizeof kMagic;
  bool ok = in.size() >= sizeof kMagic && std::memcmp(in.data(), kMagic, sizeof kMagic) == 0;
  while (ok && at < in.size()) {
    File f;
    uint32_t length = 0, size = 0, crc = 0, packed = 0;
    ok = Take(in, &at, &length) && length <= in.size() - at;
    if (!ok) break;
    f.name.assign(reinterpret_cast<const char*>(in.data()) + at, length);
    at += length;
    ok = Take(in, &at, &f.time) && Take(in, &at, &size) && Take(in, &at, &crc) && Take(in, &at, &packed) &&
         packed <= in.size() - at && size <= kMaxFile && Safe(f.name);
    if (!ok) break;
    f.data.resize(size ? size : 1);
    uLongf got = static_cast<uLongf>(f.data.size());
    ok = uncompress(f.data.data(), &got, in.data() + at, packed) == Z_OK && got == size;
    f.data.resize(size);
    ok = ok && crc32(0, f.data.data(), size) == crc;
    at += packed;
    files.push_back(std::move(f));
  }
  if (!ok) {
    Say(log, "cloud saves: the copy is damaged; not restored");
    return false;
  }
  if (files.empty()) return false;
  // The phone's own are kept as a copy, then make way.
  if (!ListSaves(dataDir).empty() && !WriteCloudCopy(dataDir, log, "replaced.dat")) {
    Say(log, "cloud saves: the phone's saves could not be put aside; not restored");
    return false;
  }
  fs::remove_all(dataDir + "/" + kSaves, ec);
  for (const File& f : files) {
    const std::string path = dataDir + "/" + f.name;
    if (!WriteAll(path, f.data)) {
      Say(log, "cloud saves: a file could not be restored");
      continue;
    }
    fs::last_write_time(path, fs::file_time_type(fs::file_time_type::duration(f.time)), ec);
  }
  Say(log, "cloud saves: restored %llu file(s)", files.size());
  return true;
}

bool StartCloudSaves(const std::string& dataDir, void (*log)(const char*), void (*copied)()) {
  const bool restored = RestoreCloudCopy(dataDir, log);
  std::thread(Watch, dataDir, log, copied).detach();
  return restored;
}

void CloudSavesSoon() {
  {
    std::lock_guard<std::mutex> lock(g_lock);
    g_soon = true;
  }
  g_wake.notify_one();
}

}  // namespace t3r::android
