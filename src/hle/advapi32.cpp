// ADVAPI32 for the 64-bit host: the registry, with the game's own key
// answered from t3r.ini where it says so: a value
// from [RegistryValues] in t3r.ini, else the real key (32-bit view, unless
// [Registry] Portable=1), else a default (ION_ROOT = the install folder,
// SaveGamePath = its Saves folder).
// Each of the game's values is worked out once and cached.
#include <windows.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"

namespace t3r::hle {
namespace {

constexpr char kGameKey[] = "SOFTWARE\\Ion Storm\\Thief - Deadly Shadows";
constexpr uint32_t kFakeBase = 0x7D000000;

HKEY Key(uint32_t h) { return reinterpret_cast<HKEY>(static_cast<intptr_t>(static_cast<int32_t>(h))); }

struct Value {
  LSTATUS status = ERROR_FILE_NOT_FOUND;
  DWORD type = REG_NONE;
  std::vector<BYTE> bytes;
};
struct Fake {
  uint32_t root;
  std::string subKey;
};
std::mutex g_lock;
std::map<uint32_t, Fake> g_fakes;
uint32_t g_nextFake = kFakeBase;
std::map<std::string, Value> g_values;

bool IsGameKey(const char* subKey) {
  if (!subKey) return false;
  while (*subKey == '\\') ++subKey;
  return _strnicmp(subKey, kGameKey, sizeof kGameKey - 1) == 0 &&
         (subKey[sizeof kGameKey - 1] == 0 || subKey[sizeof kGameKey - 1] == '\\');
}

Value Sz(const std::string& s) {
  Value v{ERROR_SUCCESS, REG_SZ, {}};
  v.bytes.assign(s.begin(), s.end());
  v.bytes.push_back(0);
  return v;
}

Value Lookup(const Fake& key, const std::string& name, const char** source) {
  std::string configured;
  if (IniString("RegistryValues", name.c_str(), &configured)) {
    *source = "t3r.ini";
    if (_strnicmp(configured.c_str(), "dword:", 6) == 0) {
      const DWORD d = strtoul(configured.c_str() + 6, nullptr, 0);
      Value v{ERROR_SUCCESS, REG_DWORD, {}};
      v.bytes.assign(reinterpret_cast<const BYTE*>(&d), reinterpret_cast<const BYTE*>(&d) + 4);
      return v;
    }
    const size_t at = configured.find("{GameDir}");
    if (at != std::string::npos) configured.replace(at, 9, GameRoot());
    return Sz(configured);
  }
  if (!IniInt("Registry", "Portable", 0)) {
    HKEY real = nullptr;
    if (RegOpenKeyExA(Key(key.root), key.subKey.c_str(), 0, KEY_READ | KEY_WOW64_32KEY, &real) == ERROR_SUCCESS) {
      Value v;
      DWORD size = 0;
      v.status = RegQueryValueExA(real, name.c_str(), nullptr, &v.type, nullptr, &size);
      if (v.status == ERROR_SUCCESS) {
        v.bytes.resize(size);
        v.status = RegQueryValueExA(real, name.c_str(), nullptr, &v.type, v.bytes.data(), &size);
        v.bytes.resize(size);
      }
      RegCloseKey(real);
      if (v.status != ERROR_FILE_NOT_FOUND) {
        *source = "real registry";
        return v;
      }
    }
  }
  if (_stricmp(name.c_str(), "ION_ROOT") == 0) {
    *source = "built-in default";
    return Sz(GameRoot());
  }
  // What the installer writes beside ION_ROOT; without it the game does not start.
  if (_stricmp(name.c_str(), "SaveGamePath") == 0) {
    *source = "built-in default";
    return Sz(GameRoot() + "\\Saves");
  }
  *source = "missing";
  return {};
}

uint32_t Open(uint32_t root, const char* subKey, uint32_t out) {
  if (IsGameKey(subKey)) {
    std::lock_guard<std::mutex> lock(g_lock);
    const uint32_t h = g_nextFake++;
    g_fakes[h] = {root, subKey};
    W32(out, h);
    return ERROR_SUCCESS;
  }
  HKEY k = nullptr;
  const LSTATUS s = RegOpenKeyExA(Key(root), subKey, 0, KEY_READ | KEY_WOW64_32KEY, &k);
  W32(out, s == ERROR_SUCCESS ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(k)) : 0);
  return static_cast<uint32_t>(s);
}

}  // namespace

HLE_IMPORT(ADVAPI32, RegOpenKeyA, 3) { return Open(a[0], a.str(1), a[2]); }
HLE_IMPORT(ADVAPI32, RegOpenKeyExA, 5) { return Open(a[0], a.str(1), a[4]); }
HLE_IMPORT(ADVAPI32, RegCloseKey, 1) {
  {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_fakes.erase(a[0])) return ERROR_SUCCESS;
  }
  return static_cast<uint32_t>(RegCloseKey(Key(a[0])));
}
HLE_IMPORT(ADVAPI32, RegQueryValueExA, 6) {
  const std::string name = a.str(1) ? a.str(1) : "";
  Value v;
  Fake f;
  bool fake;
  {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_fakes.find(a[0]);
    fake = it != g_fakes.end();
    if (fake) f = it->second;
  }
  if (!fake) {
    DWORD type = 0, cb = a[5] ? R32(a[5]) : 0;
    const LSTATUS s =
        RegQueryValueExA(Key(a[0]), a.str(1), nullptr, &type, a.ptr<BYTE>(4), a[5] ? &cb : nullptr);
    if (a[3]) W32(a[3], type);
    if (a[5]) W32(a[5], cb);
    return static_cast<uint32_t>(s);
  }
  std::string id = std::to_string(f.root) + "\\" + f.subKey + "\\" + name;
  for (char& ch : id) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
  {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_values.find(id);
    if (it != g_values.end()) v = it->second;
    else {
      const char* source = "";
      v = Lookup(f, name, &source);
      T3R_LOG("registry: query \"%s\" from %s -> %ld", name.c_str(), source, v.status);
      // The install folder the game will read from: mods overlay it too.
      if (v.status == ERROR_SUCCESS && v.type == REG_SZ && _stricmp(name.c_str(), "ION_ROOT") == 0)
        AddModRoot(reinterpret_cast<const char*>(v.bytes.data()));
      g_values[id] = v;
    }
  }
  if (v.status != ERROR_SUCCESS) return static_cast<uint32_t>(v.status);
  if (a[3]) W32(a[3], v.type);
  const uint32_t size = static_cast<uint32_t>(v.bytes.size());
  if (!a[5]) return a[4] ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
  if (!a[4]) {
    W32(a[5], size);
    return ERROR_SUCCESS;
  }
  if (R32(a[5]) < size) {
    W32(a[5], size);
    return ERROR_MORE_DATA;
  }
  std::memcpy(T3R_PTR(a[4]), v.bytes.data(), size);
  W32(a[5], size);
  return ERROR_SUCCESS;
}
HLE_IMPORT(ADVAPI32, GetUserNameA, 2) { return GetUserNameA(a.ptr<char>(0), a.ptr<DWORD>(1)); }

}  // namespace t3r::hle
