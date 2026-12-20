// Mods for the 64-bit host: a stack of mod folders overlaid on the game folder, in the style of Sneaky
// Upgrade's ModPaths/UberModPaths.
//
// Mods are found in <home>\mods as they are: copying a mod folder in installs
// it, removing it uninstalls it. A mod is a folder that has a Content or System
// folder directly inside; any other folder is searched further down (a few
// levels), so a download that wraps its mods in an extra folder, or a pack of
// several mods, works as unpacked. They apply in the order of their paths
// under mods (case-insensitive), a later one winning where two mods have the
// same file, so a number prefix ("10 Textures", "20 Fonts") sets the priority.
// A file inside a mod folder replaces the game file at the same path relative
// to the game folder (e.g. <mod>\Content\T3\Maps\x.gmp). Folder listings are
// merged, so files only a mod has are found too. Only reads are redirected
// (kernel32.cpp's file imports and bink.cpp ask here); writes go to the game
// folder as before. Loose textures, skeletal animations and meshes a mod puts
// in their DynamicallyLoaded folders (kLoose) win over the game's packed ones.
#include <windows.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "hle/hle.h"
#include "runtime/recomp.h"

namespace t3r::hle {
namespace {

std::vector<std::string> g_mods;   // absolute mod folders, trailing '\', priority order
std::vector<std::string> g_roots;  // lower-case game roots, trailing '\'
std::shared_mutex g_lock;
std::unordered_map<std::string, std::string> g_cache;  // lower full path -> mod path or ""
// Everything the mods hold, listed once at start: lower-case path relative to
// the mod folder (folders too) -> the path in the highest-priority mod that
// has it. A level load looks up thousands of files.
std::unordered_map<std::string, std::string> g_index;
std::set<std::string> g_modFolders;  // lower-case full paths of every mod's folders

std::string Lower(std::string s) {
  CharLowerBuffA(s.data(), static_cast<DWORD>(s.size()));
  return s;
}

std::string WithSlash(std::string s) {
  for (char& ch : s)
    if (ch == '/') ch = '\\';
  if (!s.empty() && s.back() != '\\') s += '\\';
  return s;
}

std::string FullPath(const char* path) {
  char buf[MAX_PATH * 2];
  const DWORD n = GetFullPathNameA(path, sizeof buf, buf, nullptr);
  if (n == 0 || n >= sizeof buf) return {};
  std::string s(buf, n);
  for (char& ch : s)
    if (ch == '/') ch = '\\';
  return s;
}

// The path of `full` relative to a game root; false when it is outside them.
bool Relative(const std::string& full, std::string* rel) {
  const std::string low = Lower(full);
  std::shared_lock lock(g_lock);
  for (const std::string& root : g_roots) {
    if (low.size() > root.size() && low.compare(0, root.size(), root) == 0) {
      *rel = full.substr(root.size());
      return true;
    }
  }
  return false;
}

void IndexFolder(const std::string& mod, const std::string& rel) {
  WIN32_FIND_DATAA fd;
  const HANDLE h = FindFirstFileA((mod + rel + "*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    const std::string name = fd.cFileName;
    if (name == "." || name == "..") continue;
    g_index.emplace(Lower(rel + name), mod + rel + name);  // an earlier mod's stays
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      g_modFolders.insert(Lower(mod + rel + name));
      IndexFolder(mod, rel + name + "\\");
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

// Adds the entries of one real listing, skipping names already there.
void Collect(const std::string& pattern, std::vector<WIN32_FIND_DATAA>* items, std::set<std::string>* seen) {
  WIN32_FIND_DATAA fd;
  const HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (seen->insert(Lower(fd.cFileName)).second) items->push_back(fd);
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

// What a mod can have as loose files where the game has it packed. The type
// is the packed directory's.
struct Loose {
  uint8_t type;
  const char* folder;  // under Content\T3
  const char* extension;
};
constexpr uint8_t kTexture = 8, kMesh = 16, kAnimation = 17;
const Loose kLoose[] = {
    {kTexture, "PCTextures", ".dds"},
    {kMesh, "SkeletalMeshes", ".pro"},
    {kAnimation, "SkeletalAnimations", ".pan"},
};
// The names (lower case, no extension) the mods have as loose files, by type.
std::set<std::pair<uint8_t, std::string>> g_loose;
std::once_flag g_looseOnce;

void ScanLoose(const Loose& kind, const std::string& dir) {
  WIN32_FIND_DATAA fd;
  const HANDLE h = FindFirstFileA((dir + "*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    const std::string name = fd.cFileName;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (name != "." && name != "..") ScanLoose(kind, dir + name + "\\");
    } else if (name.size() > 4 && _stricmp(name.c_str() + name.size() - 4, kind.extension) == 0) {
      g_loose.emplace(kind.type, Lower(name.substr(0, name.size() - 4)));
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

// A list of loose files, one a line, a texture without its extension: the
// Android host's packaged mods (tools/android/package_data.py), applied at
// build time, and the desktop app's (src/desktop/game_files.cpp).
void ReadLooseList(const std::string& file) {
  const HANDLE h = CreateFileA(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  std::string text(GetFileSize(h, nullptr), '\0');
  DWORD n = 0;
  ReadFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
  CloseHandle(h);
  text.resize(n);
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string name = text.substr(at, end - at);
    if (!name.empty() && name.back() == '\r') name.pop_back();
    const std::string ext = name.size() > 4 ? Lower(name.substr(name.size() - 4)) : "";
    uint8_t type = kTexture;
    for (const Loose& kind : kLoose)
      if (kind.type != kTexture && ext == kind.extension) type = kind.type;
    if (type != kTexture) name.resize(name.size() - 4);
    if (!name.empty()) g_loose.emplace(type, Lower(name));
    at = end + 1;
  }
}

}  // namespace

void AddModRoot(const char* root) {
  if (!root || !*root) return;
  const std::string full = FullPath(root);
  if (full.empty()) return;
  const std::string low = Lower(WithSlash(full));
  std::unique_lock lock(g_lock);
  if (std::find(g_roots.begin(), g_roots.end(), low) != g_roots.end()) return;
  g_roots.push_back(low);
  g_cache.clear();
  T3R_LOG("mods: game root %s", low.c_str());
}

namespace {

bool IsDir(const std::string& path) {
  const DWORD at = GetFileAttributesA(path.c_str());
  return at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
}

// The mod folders under `dir` (rel: its path under mods, with a trailing '\').
void FindMods(const std::string& modsDir, const std::string& rel, int depth, std::vector<std::string>* out) {
  WIN32_FIND_DATAA fd;
  const HANDLE h = FindFirstFileA((modsDir + rel + "*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    const std::string name = fd.cFileName;
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || name == "." || name == "..") continue;
    const std::string sub = rel + name + "\\";
    if (IsDir(modsDir + sub + "Content") || IsDir(modsDir + sub + "System")) {
      out->push_back(sub);
    } else if (depth < 4) {
      FindMods(modsDir, sub, depth + 1, out);
    } else {
      T3R_LOG("mods: no Content or System folder in %s%s, skipped", modsDir.c_str(), sub.c_str());
    }
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

}  // namespace

void InstallMods(const std::wstring& home) {
  AddModRoot(GameRoot().c_str());
#ifdef T3R_WIN32_COMPAT
  return;  // merged into the game's files already (package_data.py, src/desktop/game_files.cpp)
#endif
  const std::string modsDir = Narrow(home) + "mods\\";
  if (!IsDir(modsDir)) {
    T3R_LOG("mods: no %s folder, running without mods", modsDir.c_str());
    return;
  }
  std::vector<std::string> found;
  FindMods(modsDir, "", 1, &found);
  if (found.empty()) {
    T3R_LOG("mods: no mod folders (with Content or System inside) in %s", modsDir.c_str());
    return;
  }
  std::sort(found.begin(), found.end(), [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); });
  for (size_t i = 0; i < found.size(); ++i) T3R_LOG("mods: %zu. %s", i + 1, found[i].c_str());
  // g_mods is highest priority first: the last path wins.
  for (auto it = found.rbegin(); it != found.rend(); ++it) g_mods.push_back(modsDir + *it);
  for (const std::string& mod : g_mods) IndexFolder(mod, "");
  T3R_LOG("mods: %zu files and folders indexed", g_index.size());
}

bool ModPath(const char* path, std::string* out) {
  if (!path || !*path || g_mods.empty()) return false;
  const std::string full = FullPath(path);
  if (full.empty()) return false;
  const std::string key = Lower(full);
  {
    std::shared_lock lock(g_lock);
    auto it = g_cache.find(key);
    if (it != g_cache.end()) {
      if (it->second.empty()) return false;
      *out = it->second;
      return true;
    }
  }
  std::string rel, found;
  if (Relative(full, &rel)) {
    while (!rel.empty() && rel.back() == '\\') rel.pop_back();
    auto it = g_index.find(Lower(rel));
    if (it != g_index.end()) found = it->second;
  }
  {
    std::unique_lock lock(g_lock);
    g_cache.emplace(key, found);
  }
  if (found.empty()) return false;
  T3R_LOG("mods: %s -> %s", full.c_str(), found.c_str());
  *out = found;
  return true;
}

bool ModListing(const char* pattern, std::vector<_WIN32_FIND_DATAA>* items) {
  if (!pattern || g_mods.empty()) return false;
  const std::string full = FullPath(pattern);
  std::string rel;
  if (full.empty() || !Relative(full, &rel)) return false;
  // "<dir>\<mask>": only mods that have the folder take part.
  const size_t slash = rel.find_last_of('\\');
  const std::string relDir = slash == std::string::npos ? "" : rel.substr(0, slash + 1);
  const std::string mask = slash == std::string::npos ? rel : rel.substr(slash + 1);
  std::vector<std::string> sources;
  for (const std::string& mod : g_mods) {
    std::string dir = relDir;
    while (!dir.empty() && dir.back() == '\\') dir.pop_back();
    if (dir.empty() || g_modFolders.count(Lower(mod + dir))) sources.push_back(mod + relDir + mask);
  }
  if (sources.empty()) return false;
  std::set<std::string> seen;
  for (const std::string& src : sources) Collect(src, items, &seen);
  Collect(full, items, &seen);
  return true;
}

}  // namespace t3r::hle

// Before the engine reads a packed resource file's directory (patched in
// config/recomp.toml): resources a mod has as loose files are renamed in the
// directory so the engine no longer finds them packed and loads the loose
// file. Layout (the engine's reader at 0x10D54660): a 0x34-byte header,
// entry count at +0x18, then entries of 0x134 bytes; at +40 a type byte, then
// the resource name.
extern "C" void t3r_ibt_directory(uint32_t dir, uint32_t path) {
  using namespace t3r::hle;
  if (!dir) return;
  std::call_once(g_looseOnce, [] {
    for (const std::string& mod : g_mods)
      for (const Loose& kind : kLoose)
        ScanLoose(kind, mod + "Content\\T3\\" + kind.folder + "\\DynamicallyLoaded\\");
    ReadLooseList(WithSlash(GameRoot()) + ".mod_textures");
    if (!g_loose.empty()) T3R_LOG("mods: %zu overrides of packed resources", g_loose.size());
  });
  if (g_loose.empty()) return;
  constexpr uint32_t kEntries = 0x34, kStride = 0x134, kType = 40;
  const uint32_t count = R32(dir + 0x18u);
  int renamed = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = dir + kEntries + i * kStride;
    const uint8_t type = R8(e + kType);
    if (type != kTexture && type != kMesh && type != kAnimation) continue;
    char* name = reinterpret_cast<char*>(T3R_PTR(e + kType + 1));
    if (!*name || !g_loose.count({type, Lower(name)})) continue;
    name[0] = '~';  // no longer matches; the engine falls back to the loose file
    ++renamed;
  }
  T3R_LOG("mods: %s: %d of %u packed resources overridden by loose files",
          reinterpret_cast<const char*>(T3R_PTR(path)), renamed, count);
}
