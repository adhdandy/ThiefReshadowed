// The 64-bit host's import table: registered handlers, thunks, NativeCall, and
// the loader that maps T3Main.exe into guest space. Portable.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kThunkBase = 0xFFF00000, kThunkStride = 16, kMaxThunks = 0x8000;

struct Thunk {
  const char* name;
  int argBytes;
  Handler fn;  // null: not implemented
};
Thunk g_thunks[kMaxThunks];
std::atomic<uint32_t> g_thunkCount{0};
std::mutex g_thunkLock;

std::string Lower(std::string s) {
  for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

struct Entry {
  int argBytes;
  Handler fn;
  uint32_t thunk = 0;
};
// "dll!name" (dll lower case) -> handler. Function-local: registrations run
// in static initialisers.
std::unordered_map<std::string, Entry>& Registry() {
  static std::unordered_map<std::string, Entry> registry;
  return registry;
}

uint32_t AddThunk(const char* name, int argBytes, Handler fn) {
  std::lock_guard<std::mutex> lock(g_thunkLock);
  const uint32_t i = g_thunkCount.load();
  if (i == kMaxThunks) return 0;
  g_thunks[i] = {name, argBytes, fn};
  g_thunkCount.store(i + 1, std::memory_order_release);
  return kThunkBase + i * kThunkStride;
}

// Names of unimplemented imports, kept for their thunks.
std::vector<std::string>& Names() {
  static std::vector<std::string> names;
  return names;
}

}  // namespace

Registration::Registration(const char* dll, const char* name, int argBytes, Handler fn) {
  Registry()[Lower(dll) + "!" + name] = Entry{argBytes, fn};
}

uint32_t NewThunk(const char* name, int argBytes, Handler fn) { return AddThunk(name, argBytes, fn); }

uint32_t ImportThunk(const char* dll, const char* name) {
  auto& reg = Registry();
  auto it = reg.find(Lower(dll) + "!" + name);
  if (it == reg.end()) return 0;
  if (!it->second.thunk) it->second.thunk = AddThunk(it->first.c_str(), it->second.argBytes, it->second.fn);
  return it->second.thunk;
}

bool IsThunk(uint32_t va) {
  return va >= kThunkBase && (va - kThunkBase) / kThunkStride < g_thunkCount.load(std::memory_order_acquire);
}

bool LoadGuestImage(const std::wstring& path, std::string* error) {
  // Through the Win32 file API: off Windows the install is the compatibility layer's.
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    *error = "cannot open T3Main.exe";
    return false;
  }
  std::vector<uint8_t> file(GetFileSize(f, nullptr));
  DWORD got = 0;
  const BOOL read = ReadFile(f, file.data(), static_cast<DWORD>(file.size()), &got, nullptr);
  CloseHandle(f);
  if (!read || got != file.size()) {
    *error = "cannot read T3Main.exe";
    return false;
  }
  auto u16 = [&](size_t o) { return o + 2 <= file.size() ? uint16_t(file[o] | file[o + 1] << 8) : uint16_t(0); };
  auto u32 = [&](size_t o) {
    uint32_t v = 0;
    if (o + 4 <= file.size()) std::memcpy(&v, &file[o], 4);
    return v;
  };
  const uint32_t nt = u32(0x3C);
  if (u16(0) != 0x5A4D || u32(nt) != 0x4550 || u16(nt + 24) != 0x10B) {
    *error = "T3Main.exe is not a PE32 image";
    return false;
  }
  if (u32(nt + 8) != t3r_binary_timestamp) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "T3Main.exe build %08X does not match the recompiled build %08X", u32(nt + 8),
                  t3r_binary_timestamp);
    *error = buf;
    return false;
  }
  const size_t opt = nt + 24;
  GuestImage& im = Image();
  im.base = u32(opt + 28);
  im.size = u32(opt + 56);
  im.entry = im.base + u32(opt + 16);
  if (!MapFixed(im.base, im.size)) {
    *error = "cannot map the guest image";
    return false;
  }
  uint8_t* image = T3R_PTR(im.base);
  std::memcpy(image, file.data(), std::min<size_t>(u32(opt + 60), file.size()));
  im.textLo = UINT32_MAX;
  im.textHi = 0;
  const unsigned sections = u16(nt + 6);
  for (unsigned i = 0; i < sections; ++i) {
    const size_t s = opt + u16(nt + 20) + i * 40;
    const uint32_t vsize = u32(s + 8), va = u32(s + 12), rawSize = u32(s + 16), rawPtr = u32(s + 20),
                   flags = u32(s + 36);
    const uint32_t raw = std::min(vsize && vsize < rawSize ? vsize : rawSize,
                                  static_cast<uint32_t>(file.size() - std::min<size_t>(rawPtr, file.size())));
    std::memcpy(image + va, file.data() + rawPtr, raw);
    if (flags & 0x20000000) {  // IMAGE_SCN_MEM_EXECUTE
      im.textLo = std::min(im.textLo, im.base + va);
      im.textHi = std::max(im.textHi, im.base + va + vsize);
    }
  }
  const size_t dirs = opt + 96;
  if (const uint32_t tls = u32(dirs + 9 * 8)) {
    im.tlsStart = R32(im.base + tls);
    im.tlsEnd = R32(im.base + tls + 4);
    im.tlsIndexVa = R32(im.base + tls + 8);
    im.tlsCallbacks = R32(im.base + tls + 12);
    im.tlsZeroFill = R32(im.base + tls + 16);
    if (im.tlsIndexVa) W32(im.tlsIndexVa, 0);  // the guest's module TLS slot is 0
  }
  unsigned bound = 0, missing = 0;
  for (uint32_t d = im.base + u32(dirs + 8); R32(d + 12); d += 20) {
    const std::string dll = reinterpret_cast<const char*>(T3R_PTR(im.base + R32(d + 12)));
    const uint32_t names = im.base + (R32(d) ? R32(d) : R32(d + 16));
    for (uint32_t n = names, slot = im.base + R32(d + 16); R32(n); n += 4, slot += 4) {
      const uint32_t v = R32(n);
      const std::string name = (v & 0x80000000u) ? "#" + std::to_string(v & 0xFFFF)
                                                 : reinterpret_cast<const char*>(T3R_PTR(im.base + v + 2));
      uint32_t thunk = ImportThunk(dll.c_str(), name.c_str());
      if (thunk) {
        ++bound;
      } else {
        Names().push_back(dll + "!" + name);
        thunk = AddThunk(nullptr, 0, nullptr);
        ++missing;
      }
      W32(slot, thunk);
    }
  }
  T3R_LOG("guest image mapped at %08X (%u KB), text %08X-%08X, entry %08X; imports: %u bound, %u not implemented",
          im.base, im.size / 1024, im.textLo, im.textHi, im.entry, bound, missing);
  // Unimplemented ones get their names now that the list is final.
  unsigned k = 0;
  for (uint32_t i = 0; i < g_thunkCount.load(); ++i)
    if (!g_thunks[i].fn && !g_thunks[i].name) g_thunks[i].name = Names()[k++].c_str();
  return true;
}

}  // namespace t3r::hle

namespace t3r::rt {

void NativeCall(Ctx* c, uint32_t target) {
  using namespace t3r::hle;
  const uint32_t i = (target - kThunkBase) / kThunkStride;
  if (target < kThunkBase || i >= g_thunkCount.load(std::memory_order_acquire))
    Fatal(c, "call to %08X, which is neither recompiled code nor a host function", target);
  const Thunk& t = g_thunks[i];
  if (!t.fn) Fatal(c, "the game called %s, which the 64-bit host does not implement yet", t.name);
  const uint32_t esp = c->esp;
  const uint32_t eax = t.fn(c, Args{esp});
  c->eax = eax;
  c->esp = esp + 4 + (t.argBytes > 0 ? static_cast<uint32_t>(t.argBytes) : 0);
}

}  // namespace t3r::rt
