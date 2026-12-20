#include "common/config.h"

#include <cwchar>
#include <cstdlib>

namespace t3r {

int Ini::GetInt(const wchar_t* section, const wchar_t* key, int def) const {
  std::wstring s;
  if (!TryGetString(section, key, &s) || s.empty()) return def;
  return static_cast<int>(wcstol(s.c_str(), nullptr, 0));
}

double Ini::GetFloat(const wchar_t* section, const wchar_t* key, double def) const {
  std::wstring s;
  if (!TryGetString(section, key, &s) || s.empty()) return def;
  return wcstod(s.c_str(), nullptr);
}

std::wstring Ini::GetString(const wchar_t* section, const wchar_t* key, const wchar_t* def) const {
  std::wstring s;
  return TryGetString(section, key, &s) ? s : std::wstring(def);
}

bool Ini::TryGetString(const wchar_t* section, const wchar_t* key, std::wstring* out) const {
  static const wchar_t kSentinel[] = L"\x01__t3r_missing__";
  wchar_t buf[1024];
  GetPrivateProfileStringW(section, key, kSentinel, buf, ARRAYSIZE(buf), path_.c_str());
  if (wcscmp(buf, kSentinel) == 0) return false;
  // Strip trailing inline comments ("value ; comment").
  std::wstring v(buf);
  size_t semi = v.find(L" ;");
  if (semi != std::wstring::npos) v.resize(semi);
  while (!v.empty() && (v.back() == L' ' || v.back() == L'\t')) v.pop_back();
  *out = v;
  return true;
}

bool Ini::SetInt(const wchar_t* section, const wchar_t* key, int value) const {
  return WritePrivateProfileStringW(section, key, std::to_wstring(value).c_str(), path_.c_str()) != 0;
}

std::wstring ModuleDir(HMODULE module) {
  wchar_t buf[MAX_PATH * 2];
  DWORD n = GetModuleFileNameW(module, buf, ARRAYSIZE(buf));
  std::wstring p(buf, n);
  size_t slash = p.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1);
}

#ifdef T3R_WIN32_COMPAT
// Off Windows a wchar_t is a code point: UTF-8 both ways (bytes that are not
// UTF-8 are taken as Latin-1).
std::string Narrow(const std::wstring& w) {
  std::string s;
  for (wchar_t wc : w) {
    const uint32_t c = static_cast<uint32_t>(wc);
    if (c < 0x80) {
      s += static_cast<char>(c);
    } else if (c < 0x800) {
      s += static_cast<char>(0xC0 | c >> 6);
      s += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      s += static_cast<char>(0xE0 | c >> 12);
      s += static_cast<char>(0x80 | (c >> 6 & 0x3F));
      s += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      s += static_cast<char>(0xF0 | c >> 18);
      s += static_cast<char>(0x80 | (c >> 12 & 0x3F));
      s += static_cast<char>(0x80 | (c >> 6 & 0x3F));
      s += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return s;
}

std::wstring Widen(const char* s) {
  std::wstring w;
  if (!s) return w;
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  while (*p) {
    const unsigned c = *p;
    const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    bool ok = more > 0;
    for (int i = 1; ok && i <= more; ++i) ok = (p[i] & 0xC0) == 0x80;
    if (!ok) {
      w += static_cast<wchar_t>(c);
      ++p;
      continue;
    }
    uint32_t v = c & (0x3F >> more);
    for (int i = 1; i <= more; ++i) v = v << 6 | (p[i] & 0x3F);
    w += static_cast<wchar_t>(v);
    p += more + 1;
  }
  return w;
}
#else
std::string Narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0,
                              nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr,
                      nullptr);
  return s;
}

std::wstring Widen(const char* s) {
  if (!s || !*s) return {};
  int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
  std::wstring w(n - 1, L'\0');
  MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
  return w;
}
#endif

}  // namespace t3r
