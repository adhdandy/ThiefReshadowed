#pragma once
#include <windows.h>

#include <string>

namespace t3r {

// Thin wrapper over an INI file (t3r.ini next to the ThiefReshadowed binaries).
class Ini {
 public:
  void SetPath(std::wstring path) { path_ = std::move(path); }
  const std::wstring& Path() const { return path_; }

  int GetInt(const wchar_t* section, const wchar_t* key, int def) const;
  double GetFloat(const wchar_t* section, const wchar_t* key, double def) const;
  bool GetBool(const wchar_t* section, const wchar_t* key, bool def) const {
    return GetInt(section, key, def ? 1 : 0) != 0;
  }
  std::wstring GetString(const wchar_t* section, const wchar_t* key, const wchar_t* def) const;
  // Returns false if the key does not exist.
  bool TryGetString(const wchar_t* section, const wchar_t* key, std::wstring* out) const;
  // Writes the key (the rest of the file, comments included, stays as it is).
  bool SetInt(const wchar_t* section, const wchar_t* key, int value) const;

 private:
  std::wstring path_;
};

// Directory containing the given module (with trailing backslash).
std::wstring ModuleDir(HMODULE module);
std::string Narrow(const std::wstring& w);
std::wstring Widen(const char* s);

}  // namespace t3r
