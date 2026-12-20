// The options screen's A/V page and t3r.ini's [Graphics].
//
// The page lists one row per record {option, min, max, kind} (kind 0 slider,
// 1 check box, 2 button) and reads and writes the game's options object
// (0x10F31B28: option N at +4+4N, 21 of them, saved to options.ini). Its
// display rows are the host's here (recomp.toml, "Options screen"):
//
//   - Display Mode (new, option 21): fullscreen, borderless or windowed.
//   - Resolution (11): the monitor's modes instead of the game's five
//     (640x480 to 1600x1200), none of which it runs at: the host sets the
//     size. CustomWidth / CustomHeight.
//   - VSync (9): [Graphics] VSync, in every mode.
//   - Frame Limit (new, option 22): MaxFPS.
//   - HDR (new, 23), HDR White (24) and HDR Black Level (25): HDR, HDRWhite
//     and HDRBlack. Changes show at once, while a slider moves (no reset).
//     Without an HDR10 display only the HDR row is there, as "Not
//     available".
//   - First Person FOV (new, 26) and Third Person FOV (27): FirstPersonFOV
//     and ThirdPersonFOV, one degree a step, 0 in t3r.ini for the game's
//     own (camera.cpp).
//   - MultiSampling (15) is Anti-Aliasing, a check box: the renderer has no
//     multisampling but temporal anti-aliasing (d3d8.cpp, BeginScenePart).
//     It stays the game's option, saved to options.ini, and shows at once.
//
// The page shows the values in t3r.ini; Back writes the changed ones and the
// game's own reset (0x10AB61A0) applies them, at the host's size.
#include <windows.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kOptions = 0x10F31B28;       // the game's options object
constexpr uint32_t kOptionNames = 0x10E6ED70;   // the options.ini key of each option
constexpr uint32_t kStringAssign = 0x1090A590;  // FString::operator=(const char*), thiscall
constexpr uint32_t kArraySetNum = 0x10BFBD70;   // TArray::SetNum(count), thiscall
constexpr uint32_t kGameOptions = 21;

enum : uint32_t {
  kBrightness = 8, kVSync = 9, kResolution = 11, kShadowDetail = 12, kBloom = 13, kLightCutoff = 14,
  kMultiSampling = 15, kLowResTextures = 16, kLod = 17, kDisplayMode = 21, kFrameLimit = 22,
  kHdr = 23, kHdrWhite = 24, kHdrBlack = 25, kFirstPersonFov = 26, kThirdPersonFov = 27,
};
// The page's rows, top to bottom; the game's other rows (subtitles, sound)
// follow in their own order.
constexpr uint32_t kDisplayRows[] = {kBrightness, kDisplayMode,    kResolution,     kVSync,         kFrameLimit,
                                     kHdr,        kFirstPersonFov, kThirdPersonFov, kMultiSampling, kShadowDetail,
                                     kBloom,      kLightCutoff,    kLod,            kLowResTextures};
const char* const kModeNames[] = {"Fullscreen", "Borderless", "Windowed"};
constexpr int kFrameLimits[] = {0, 30, 60, 75, 90, 120, 144, 165, 240};
// HDR White: 80 to 500 nits in tens (row value = (nits - 80) / 10); HDR
// Black Level: -10 to +10 (row value = level + 10).
constexpr int kFovMin = DisplaySettings::kFovMin, kFovMax = DisplaySettings::kFovMax;
constexpr int kWhiteMin = 80, kWhiteMax = 500, kWhiteStep = 10, kBlackRange = 10;

struct Size {
  int w, h;
  bool operator==(const Size& o) const { return w == o.w && h == o.h; }
  bool operator<(const Size& o) const { return w != o.w ? w < o.w : h < o.h; }
};

struct Page {
  bool open = false;
  std::vector<Size> sizes;  // the Resolution row's
  std::vector<int> limits;  // the Frame Limit row's (0 = unlimited)
  int mode = 0, size = 0, vsync = 0, limit = 0;  // as shown
  int mode0 = 0, size0 = 0, vsync0 = 0, limit0 = 0;  // as the page opened
  int hdrSupport = -1;  // HdrSupported() as the page opened
  bool hdr = false;
  int white = 200, black = 0;  // nits, level
  int firstFov = 85, thirdFov = 85;
  bool reset = false;  // Back changed the device: the game resets it
} g;

int ModeOf(const DisplaySettings& d) { return d.borderless ? 1 : d.windowed ? 2 : 0; }

// The monitor's desktop mode (not the one a fullscreen game set).
Size Desktop() {
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof mi;
  DEVMODEW dm{};
  dm.dmSize = sizeof dm;
  if (GetMonitorInfoW(static_cast<HMONITOR>(GameMonitor()), &mi) &&
      EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm))
    return {static_cast<int>(dm.dmPelsWidth), static_cast<int>(dm.dmPelsHeight)};
  return {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

// The size the game runs at (d3d8.cpp TargetMode, from the same settings).
Size Target(const DisplaySettings& d) {
  if (d.customWidth > 0 && d.customHeight > 0) return {d.customWidth, d.customHeight};
  Size s = Desktop();
  if (d.windowed) s = {s.w * 3 / 4 & ~1, s.h * 3 / 4 & ~1};
  return s;
}

// The monitor's modes from 640x480 up to the desktop's (larger ones are the
// driver's downscaled modes, and a window that size would not fit), and the
// current size.
std::vector<Size> Sizes(Size current) {
  const Size desktop = Desktop();
  std::vector<Size> v{current, desktop};
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof mi;
  if (GetMonitorInfoW(static_cast<HMONITOR>(GameMonitor()), &mi)) {
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(mi.szDevice, i, &dm); ++i)
      if (dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480 && static_cast<int>(dm.dmPelsWidth) <= desktop.w &&
          static_cast<int>(dm.dmPelsHeight) <= desktop.h)
        v.push_back({static_cast<int>(dm.dmPelsWidth), static_cast<int>(dm.dmPelsHeight)});
  }
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  return v;
}

std::vector<int> Limits(int current) {
  std::vector<int> v(std::begin(kFrameLimits), std::end(kFrameLimits));
  if (current > 0 && std::find(v.begin(), v.end(), current) == v.end()) v.push_back(current);
  std::sort(v.begin(), v.end());
  return v;
}

template <class T>
int IndexOf(const std::vector<T>& v, const T& x) {
  return static_cast<int>(std::find(v.begin(), v.end(), x) - v.begin());
}

uint32_t GameValue(uint32_t option) { return R32(kOptions + 4 + option * 4); }

// The page as t3r.ini has it.
void Open() {
  const DisplaySettings& d = Display();
  g.sizes = Sizes(Target(d));
  g.limits = Limits(d.maxFps);
  g.mode = g.mode0 = ModeOf(d);
  g.size = g.size0 = IndexOf(g.sizes, Target(d));
  g.vsync = g.vsync0 = d.vsync != 0;
  g.limit = g.limit0 = IndexOf(g.limits, d.maxFps);
  g.hdrSupport = HdrSupported();
  g.hdr = d.hdr;
  g.white = d.hdrWhite;
  g.black = d.hdrBlack;
  g.firstFov = d.firstPersonFov ? d.firstPersonFov : GameFov();
  g.thirdFov = d.thirdPersonFov ? d.thirdPersonFov : GameFov();
  g.open = true;
}

// The page's HDR values, shown at once.
void PreviewHdr() { ApplyHdr(g.hdr, g.white, g.black); }

// A guest copy of a string, kept for good (labels repeat).
uint32_t GuestText(const std::string& s) {
  static std::map<std::string, uint32_t> texts;
  uint32_t& p = texts[s];
  if (!p) p = GuestString(s);
  return p;
}

// A thiscall into the guest from a patch: the patch's registers are kept.
uint32_t CallThis(uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
  Ctx* c = Current();
  const Ctx saved = *c;
  c->ecx = self;
  const uint32_t r = CallGuest(fn, args);
  *c = saved;
  return r;
}

bool HostOption(uint32_t option) {
  return option == kVSync || option == kResolution || option == kDisplayMode || option == kFrameLimit ||
         option == kHdr || option == kHdrWhite || option == kHdrBlack || option == kFirstPersonFov ||
         option == kThirdPersonFov;
}

}  // namespace

bool AppendHdrRecords(uint32_t array) {
  if (HdrSupported() != 1) return false;
  static uint32_t records[3];
  if (!records[0])
    for (uint32_t& r : records) r = GuestAlloc(16);
  const uint32_t options[3] = {kHdr, kHdrWhite, kHdrBlack};
  const uint32_t maxima[3] = {1, (kWhiteMax - kWhiteMin) / kWhiteStep, 2 * kBlackRange};
  for (int i = 0; i < 3; ++i) {
    W32(records[i], options[i]), W32(records[i] + 4, 0), W32(records[i] + 8, maxima[i]), W32(records[i] + 12, 0);
    const uint32_t n = R32(array);
    CallThis(kArraySetNum, array, {n + 1});
    W32(R32(array + 8) + 4 * n, records[i]);
  }
  return true;
}

void HdrLabel(uint32_t option, uint32_t text) {
  std::string s;
  if (option == kHdr) {
    s = g.hdrSupport != 1 ? "HDR: Not available" : g.hdr ? "HDR: On" : "HDR: Off";
  } else if (option == kHdrWhite) {
    s = "HDR White: " + std::to_string(g.white) + " nits";
  } else if (option == kHdrBlack) {
    s = "HDR Black Level: " + std::string(g.black > 0 ? "+" : "") + std::to_string(g.black);
  } else {
    return;
  }
  CallThis(kStringAssign, text, {GuestText(s)});
}

}  // namespace t3r::hle

using namespace t3r::hle;

extern "C" {

// The page's rows, once they are built (0x10B72816; edi = the record array:
// count, capacity, data).
void t3r_options_rows(uint32_t array) {
  const uint32_t count = R32(array), data = R32(array + 8);
  std::map<uint32_t, uint32_t> records;  // option -> record
  std::vector<uint32_t> rest;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t r = R32(data + i * 4);
    records[R32(r)] = r;
    if (std::find(std::begin(kDisplayRows), std::end(kDisplayRows), R32(r)) == std::end(kDisplayRows))
      rest.push_back(r);
  }
  if (!records.count(kResolution)) return;  // not the A/V page
  Open();
  // The new rows' records; the game never frees its own (the page's
  // destructor only empties the array), so these live for good as well.
  static uint32_t mode = 0, limit = 0, hdr = 0, first = 0, third = 0;
  if (!mode)
    for (uint32_t* r : {&mode, &limit, &hdr, &first, &third}) *r = GuestAlloc(16);
  const auto record = [](uint32_t r, uint32_t option, uint32_t max) {
    W32(r, option), W32(r + 4, 0), W32(r + 8, max), W32(r + 12, 0);  // a slider
  };
  record(mode, kDisplayMode, 2);
  record(limit, kFrameLimit, static_cast<uint32_t>(g.limits.size() - 1));
  record(hdr, kHdr, g.hdrSupport == 1 ? 1 : 0);
  record(first, kFirstPersonFov, kFovMax - kFovMin);
  record(third, kThirdPersonFov, kFovMax - kFovMin);
  records[kFirstPersonFov] = first;
  records[kThirdPersonFov] = third;
  records[kDisplayMode] = mode;
  records[kFrameLimit] = limit;
  if (records.count(kMultiSampling))
    W32(records[kMultiSampling] + 4, 0), W32(records[kMultiSampling] + 8, 1), W32(records[kMultiSampling] + 12, 1);
  // Where HDR can be on, its rows are in the brightness popup, beside the
  // picture (AppendHdrRecords); here only that it cannot.
  if (g.hdrSupport != 1) records[kHdr] = hdr;
  W32(records[kResolution] + 8, static_cast<uint32_t>(g.sizes.size() - 1));

  std::vector<uint32_t> rows;
  for (uint32_t o : kDisplayRows)
    if (records.count(o)) rows.push_back(records[o]);
  rows.insert(rows.end(), rest.begin(), rest.end());
  CallThis(kArraySetNum, array, {static_cast<uint32_t>(rows.size())});
  const uint32_t out = R32(array + 8);
  for (size_t i = 0; i < rows.size(); ++i) W32(out + static_cast<uint32_t>(i) * 4, rows[i]);
  T3R_LOG("options: A/V page, %zu rows (%zu sizes, %zu frame limits, HDR %s)", rows.size(), g.sizes.size(),
          g.limits.size(), g.hdrSupport == 1 ? "available" : g.hdrSupport == 0 ? "not available" : "unknown");
}

// The page is shown: its values from t3r.ini again (0x10B73ACD).
void t3r_options_shown() { Open(); }

// Options::Get (0x10AB5AB4).
uint32_t t3r_option_get(uint32_t self, uint32_t option) {
  if (self == kOptions && g.open) {
    switch (option) {
      case kVSync: return static_cast<uint32_t>(g.vsync);
      case kResolution: return static_cast<uint32_t>(g.size);
      case kDisplayMode: return static_cast<uint32_t>(g.mode);
      case kFrameLimit: return static_cast<uint32_t>(g.limit);
      case kHdr: return g.hdr && g.hdrSupport == 1;
      case kHdrWhite: return static_cast<uint32_t>((g.white - kWhiteMin) / kWhiteStep);
      case kHdrBlack: return static_cast<uint32_t>(g.black + kBlackRange);
      case kFirstPersonFov: return static_cast<uint32_t>(g.firstFov - kFovMin);
      case kThirdPersonFov: return static_cast<uint32_t>(g.thirdFov - kFovMin);
    }
  }
  if (option >= kGameOptions) return 0;
  return R32(self + 4 + option * 4);
}

// Options::Set (0x10AB5BC0): true when the host keeps the option.
int t3r_option_set(uint32_t self, uint32_t option, uint32_t value) {
  if (self != kOptions || !g.open || !HostOption(option)) return option >= kGameOptions;
  const int v = static_cast<int>(value);
  switch (option) {
    case kVSync: g.vsync = v != 0; break;
    case kResolution: g.size = std::clamp(v, 0, static_cast<int>(g.sizes.size()) - 1); break;
    case kDisplayMode: g.mode = std::clamp(v, 0, 2); break;
    case kFrameLimit: g.limit = std::clamp(v, 0, static_cast<int>(g.limits.size()) - 1); break;
    case kFirstPersonFov: g.firstFov = std::clamp(v + kFovMin, kFovMin, kFovMax); break;
    case kThirdPersonFov: g.thirdFov = std::clamp(v + kFovMin, kFovMin, kFovMax); break;
    case kHdr: {
      const bool on = g.hdrSupport == 1 && v != 0;
      if (on != g.hdr) g.hdr = on, PreviewHdr();
      break;
    }
    case kHdrWhite: {
      const int nits = std::clamp(kWhiteMin + v * kWhiteStep, kWhiteMin, kWhiteMax);
      if (nits != g.white) g.white = nits, PreviewHdr();
      break;
    }
    case kHdrBlack: {
      const int level = std::clamp(v - kBlackRange, -kBlackRange, kBlackRange);
      if (level != g.black) g.black = level, PreviewHdr();
      break;
    }
  }
  return 1;
}

// Options::Default (0x10AB6320), the page's Defaults button: true when the
// host has the default. VSync's is the game's.
int t3r_option_default(uint32_t option, uint32_t* value) {
  switch (option) {
    case kResolution: {
      const int i = IndexOf(g.sizes, Desktop());
      *value = static_cast<uint32_t>(i < static_cast<int>(g.sizes.size()) ? i : g.size);
      return 1;
    }
    case kDisplayMode:
    case kFrameLimit:
    case kHdr: *value = 0; return 1;
    case kHdrWhite: *value = static_cast<uint32_t>((DisplaySettings{}.hdrWhite - kWhiteMin) / kWhiteStep); return 1;
    case kHdrBlack: *value = kBlackRange; return 1;
    case kFirstPersonFov:
    case kThirdPersonFov: *value = static_cast<uint32_t>(std::clamp(GameFov(), kFovMin, kFovMax) - kFovMin); return 1;
#if defined(__ANDROID__) || defined(T3R_IOS)
    case kMultiSampling: *value = 0; return 1;  // a phone's GPU has less to spare
#else
    case kMultiSampling: *value = 1; return 1;
#endif
  }
  return 0;
}

// The options.ini key of an option, which names its label (0x10B72E08).
uint32_t t3r_option_name(uint32_t option) {
  if (option == kDisplayMode) return GuestText("DisplayMode");
  if (option == kFrameLimit) return GuestText("FrameLimit");
  if (option == kHdr) return GuestText("HDR");
  if (option == kHdrWhite) return GuestText("HDRWhite");
  if (option == kHdrBlack) return GuestText("HDRBlack");
  if (option == kFirstPersonFov) return GuestText("FirstPersonFOV");
  if (option == kThirdPersonFov) return GuestText("ThirdPersonFOV");
  return R32(kOptionNames + option * 4);
}

// A row's label, after the game looked up its text (0x10B72E5E). The new
// rows have none in the game's string tables: theirs, value included.
void t3r_option_label(uint32_t option, uint32_t text) {
  std::string s;
  if (option == kDisplayMode) {
    s = std::string("Display Mode: ") + kModeNames[std::clamp(g.mode, 0, 2)];
  } else if (option == kFrameLimit) {
    const int fps = g.limits.empty() ? Display().maxFps : g.limits[std::clamp<size_t>(g.limit, 0, g.limits.size() - 1)];
    s = fps ? "Frame Limit: " + std::to_string(fps) : "Frame Limit: Unlimited";
  } else if (option == kHdr || option == kHdrWhite || option == kHdrBlack) {
    HdrLabel(option, text);
    return;
  } else if (option == kFirstPersonFov) {
    s = "First Person FOV: " + std::to_string(g.firstFov);
  } else if (option == kThirdPersonFov) {
    s = "Third Person FOV: " + std::to_string(g.thirdFov);
  } else if (option == kMultiSampling) {
    s = "Anti-Aliasing";
  } else if (option == kBrightness && g.hdrSupport == 1) {
    s = "Brightness / HDR";  // the game adds " ..."
  } else {
    return;
  }
  CallThis(kStringAssign, text, {GuestText(s)});
}

// Options::GetResolution (0x10AB5AC0): the Resolution row's size.
void t3r_option_resolution(uint32_t width, uint32_t height) {
  Size s = Target(Display());
  if (g.open && !g.sizes.empty()) s = g.sizes[std::clamp<size_t>(g.size, 0, g.sizes.size() - 1)];
  W32(width, static_cast<uint32_t>(s.w));
  W32(height, static_cast<uint32_t>(s.h));
}

// Back (0x10B71600): the changed settings go to t3r.ini and take effect.
void t3r_options_commit() {
  g.reset = false;
  if (!g.open) return;
  g.open = false;
  DisplaySettings d = Display();
  bool changed = false;
  if (g.mode != g.mode0) {
    d.borderless = g.mode == 1;
    d.windowed = g.mode == 2;
    g.reset = changed = true;
  }
  if (g.size != g.size0 && g.size < static_cast<int>(g.sizes.size())) {
    d.customWidth = g.sizes[g.size].w;
    d.customHeight = g.sizes[g.size].h;
    g.reset = changed = true;
  }
  if (g.vsync != g.vsync0) {
    d.vsync = g.vsync;
    W32(kOptions + 4 + kVSync * 4, static_cast<uint32_t>(g.vsync));  // options.ini agrees
    g.reset = changed = true;
  }
  if (g.limit != g.limit0 && g.limit < static_cast<int>(g.limits.size())) {
    d.maxFps = g.limits[g.limit];
    changed = true;
  }
  // HDR: already showing; kept (an HDR that is not available keeps its
  // setting for a display that has it).
  if (g.hdrSupport == 1 && g.hdr != d.hdr) d.hdr = g.hdr, changed = true;
  if (g.white != d.hdrWhite || g.black != d.hdrBlack) d.hdrWhite = g.white, d.hdrBlack = g.black, changed = true;
  // The fields of view (0: the game's): the camera takes them at its next tick.
  const auto fov = [&changed](int* setting, int shown) {
    const int v = shown == GameFov() ? 0 : shown;
    if (v != *setting) *setting = v, changed = true;
  };
  fov(&d.firstPersonFov, g.firstFov);
  fov(&d.thirdPersonFov, g.thirdFov);
  if (changed) SetDisplay(d);
  ApplyHdr(d.hdr, d.hdrWhite, d.hdrBlack);
}

// Whether Back has to reset the device for the host's rows (0x10B7167B).
int t3r_options_reset_wanted() {
  const bool r = g.reset;
  g.reset = false;
  return r;
}

// The size the game's reset gives its viewport (0x10AB62F0 / 0x10AB62FA).
uint32_t t3r_options_target(int height) {
  const Size s = Target(Display());
  return static_cast<uint32_t>(height ? s.h : s.w);
}

}  // extern "C"
