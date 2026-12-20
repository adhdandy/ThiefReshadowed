// The installed game's files and the mods, listed once at start for the
// compatibility layer (win32::AddGameFile).
//
// The game names its files in any case, as Windows allows, and most Linux
// file systems tell the cases apart: the files are known by their lower-case
// paths. Nothing is copied and the install is never written to; what the
// game writes goes to the data folder.
//
// The mods are merged in here, as tools/android/package_data.py does it and
// by the rules of hle/mods.cpp: a mod is a folder with Content or System
// directly inside, other folders are searched further down, they apply in
// the order of their paths (case-insensitive), a later one winning. Their
// loose textures, animations and meshes are listed in .mod_textures, which
// hle/mods.cpp reads.
#include "desktop/game_files.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <system_error>
#include <vector>

#include "common/log.h"
#include "platform/win32/platform.h"

namespace fs = std::filesystem;

namespace t3r::desktop {
namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

struct Entry {
  std::string name;
  fs::path path;
  bool folder;
};
std::vector<Entry> List(const fs::path& dir) {
  std::vector<Entry> out;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code type;
    const bool folder = it->is_directory(type);  // a link's target
    out.push_back({it->path().filename().string(), it->path(), folder});
  }
  return out;
}

// The entry of a folder with that name in any case; empty when there is none.
fs::path Child(const fs::path& dir, const char* name, bool folder) {
  for (const Entry& e : List(dir))
    if (e.folder == folder && Lower(e.name) == name) return e.path;
  return {};
}

bool EndsWith(const std::string& s, const char* end) {
  const std::string e = end;
  return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0;
}

// The Windows programs and leftovers the game has no use for here.
bool Skipped(const std::string& rel) {
  if (rel == "system/t3main.exe") return false;
  for (const char* end : {".log", ".dll", ".exe", ".bak", ".tmp"})
    if (EndsWith(rel, end)) return true;
  return false;
}

struct Loose {
  const char* folder;
  const char* extension;
};
constexpr Loose kLoose[] = {
    {"content/t3/pctextures/dynamicallyloaded/", ".dds"},
    {"content/t3/skeletalmeshes/dynamicallyloaded/", ".pro"},
    {"content/t3/skeletalanimations/dynamicallyloaded/", ".pan"},
};

// The files below dir, known under rel ("content/"). loose: a mod's loose
// files are added to it.
int AddFolder(const fs::path& dir, const std::string& rel, std::set<std::string>* loose, int depth = 0) {
  int count = 0;
  for (const Entry& e : List(dir)) {
    const std::string path = rel + Lower(e.name);
    if (e.folder) {
      if (depth < 32) count += AddFolder(e.path, path + "/", loose, depth + 1);
      continue;
    }
    if (Skipped(path)) continue;
    std::error_code ec;
    const auto size = fs::file_size(e.path, ec);
    if (ec) continue;
    win32::AddGameFile(path, e.path.string(), static_cast<int64_t>(size));
    ++count;
    if (!loose) continue;
    for (const Loose& kind : kLoose)
      if (path.rfind(kind.folder, 0) == 0 && EndsWith(path, kind.extension)) {
        std::string name = path.substr(path.find_last_of('/') + 1);
        if (EndsWith(name, ".dds")) name.resize(name.size() - 4);
        loose->insert(name);
      }
  }
  return count;
}

int AddRoot(const fs::path& root, std::set<std::string>* loose) {
  int count = 0;
  for (const Entry& e : List(root)) {
    const std::string name = Lower(e.name);
    if (e.folder && (name == "content" || name == "system")) count += AddFolder(e.path, name + "/", loose);
  }
  return count;
}

void FindMods(const fs::path& dir, const std::string& rel, int depth, std::vector<std::pair<std::string, fs::path>>* out) {
  for (const Entry& e : List(dir)) {
    if (!e.folder) continue;
    const std::string path = rel + e.name + "\\";  // ordered as on Windows
    if (!Child(e.path, "content", true).empty() || !Child(e.path, "system", true).empty())
      out->push_back({path, e.path});
    else if (depth < 4)
      FindMods(e.path, path, depth + 1, out);
    else
      T3R_LOG("mods: no Content or System folder in %s, skipped", e.path.string().c_str());
  }
}

}  // namespace

std::string FindGame(const std::string& dir) {
  if (dir.empty()) return {};
  std::error_code ec;
  const fs::path given = fs::absolute(dir, ec).lexically_normal();
  if (ec) return {};
  fs::path root = given;
  if (root.filename().empty()) root = root.parent_path();  // a trailing '/'
  if (const fs::path system = Child(root, "system", true); !system.empty() && !Child(system, "t3main.exe", false).empty())
    return root.string();
  if (Lower(root.filename().string()) == "system" && !Child(root, "t3main.exe", false).empty())
    return root.parent_path().string();
  return {};
}

std::string FindFolder(const std::string& dir, const char* name) { return Child(dir, name, true).string(); }

int AddGameFiles(const std::string& gameDir, const std::string& modsDir) {
  int count = AddRoot(gameDir, nullptr);
  // The install's key bindings, the starting copy of the game's own.
  if (const fs::path ini = Child(gameDir, "user.ini", false); !ini.empty()) {
    std::error_code ec;
    const auto size = fs::file_size(ini, ec);
    if (!ec) win32::AddGameFile("user.ini", ini.string(), static_cast<int64_t>(size)), ++count;
  }
  std::vector<std::pair<std::string, fs::path>> mods;
  FindMods(modsDir, "", 1, &mods);
  std::sort(mods.begin(), mods.end(), [](const auto& a, const auto& b) { return Lower(a.first) < Lower(b.first); });
  std::set<std::string> loose;
  // Mods merged into the game's files when the app was packaged (iOS).
  std::ifstream merged(fs::path(gameDir) / ".mod_textures");
  for (std::string name; std::getline(merged, name);) loose.insert(name);
  for (const auto& [name, path] : mods) {
    const int files = AddRoot(path, &loose);
    T3R_LOG("mods: %s, %d files", path.string().c_str(), files);
    count += files;
  }
  if (mods.empty()) T3R_LOG("mods: none in %s", modsDir.c_str());
  if (!loose.empty()) {
    std::string list;
    for (const std::string& name : loose) list += name + "\n";
    win32::AddGameText(".mod_textures", list);
  }
  return count;
}

}  // namespace t3r::desktop
