// The front end's layout (T3UI.ini) as the host changes it, and the pause
// screen's Options tab (recomp.toml, "Menus").
//
// Layout: every T3UI.ini lookup (the config cache's find, 0x109103D0) asks
// here first. A key in kLayout answers with the host's value; a section in
// kCopies is the host's own, made of a game section with some keys changed.
// The game's file is read as it is.
//
// Pause screen: the PC game's six tabs are Inventory, Objectives, Save, Load,
// Faction and Title Menu; the Xbox game had Options in the last place (the
// layout keeps both, Options_Window__x and ButtonText__x). Here the PC screen
// gets a seventh tab, Options, above Title Menu: the host's tab
// (T3RPauseOptionsTab, a copy of the last tab's look) with the options pane
// the main menu's options screen shows (UniqueOptionsWindow), added as the
// screen builds its tabs (0x10B747A0) and paired as the game pairs its own
// (0x10B754D0).
//
// Save and load screens: where the host keeps saves in the cloud (g_cloudSaves; the
// Android app), a Cloud Saves button beside Restart (T3RCloudSavesButton, a
// copy of its look), made, shown, pressed and answered at the places the game
// does the same for Restart.
//
// Brightness popup (AVOptionsWindow, T3AVOptionsWindow 0x10B65800): the
// window the A/V page's Brightness row opens, which moves the pause screen
// away and shows the game behind it. It shows one row (Brightness) of its
// records; here it also has the HDR rows (AppendHdrRecords), all four shown
// at once over the picture. The rows
// past the first are the host's copies of the first's layout sections.
#include <windows.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/log.h"
#include "hle/hle.h"
#include "hle/joystick.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kStringAssign = 0x1090A590;  // FString::operator=(const char*), thiscall
constexpr uint32_t kArraySetNum = 0x10BFBD70;   // TArray::SetNum(count), thiscall
constexpr uint32_t kWindows = 0x10F35DC4;       // the UI's window manager (pointer)
constexpr uint32_t kCreateWindow = 0x109E7CB0;  // manager->Create(parent, file, name&), thiscall
constexpr uint32_t kNameInit = 0x10AF82B0;      // window name (const char*) into ecx, thiscall; returns it
constexpr uint32_t kNameFree = 0x10AF83B0;      // its destructor, thiscall
constexpr uint32_t kNameText = 0x10AF7F80;      // a window name's text, thiscall
constexpr uint32_t kChildren = 0xB8, kTabs = 0x164;  // the tab screen's arrays of windows and of tabs
constexpr uint32_t kShow = 224, kState = 280, kHighlight = 444;  // window vtable offsets

constexpr const char* kTab = "T3RPauseOptionsTab";
constexpr const char* kPane = "UniqueOptionsWindow";
constexpr const char* kCloud = "T3RCloudSavesButton";

struct Key {
  const char* section;
  const char* key;
  const char* value;
};
// The seven tabs share the six's height: 90 to 400.
const Key kLayout[] = {
    {"PauseScreenObjectivesTab", "Pos_Y", "142"},
    {"PauseScreenSaveTab", "Pos_Y", "194"},
    {"PauseScreenLoadTab", "Pos_Y", "245"},
    {"PauseScreenFactionTab", "Pos_Y", "297"},
    {"PauseScreenFactionTab", "FavoredNavDown", kTab},
    {kTab, "Pos_Y", "348"},
    {kTab, "ButtonText", "<string=T_ButtonOptions>"},
    {kTab, "FavoredNavUp", "PauseScreenFactionTab"},
    {kTab, "FavoredNavDown", "PauseScreenOptionsTab"},
    {"PauseScreenOptionsTab", "FavoredNavUp", kTab},
    // Each tab's label is drawn into its own cell of a texture shared by the
    // screen's windows (UOffset, VOffset, a quarter by an eighth). The
    // Options tab's is the one no window of the pause screen has: the title
    // takes more than its own, down past 0.625 in the left half.
    {kTab, "UOffset", "0.75"},
    {kTab, "VOffset", "0.5"},
    // The place and the label's cell the game's layout has for a Quit button
    // here, which the PC game does not make.
    {kCloud, "Pos_X", "-140"},
    {kCloud, "UOffset", "0.5"},
    // The brightness popup's rows, 56 apart (the popup is see-through).
    {"CalibrationLabel1", "Pos_Y", "-64"},
    {"CalibrationLabel2", "Pos_Y", "-8"},
    {"CalibrationLabel3", "Pos_Y", "48"},
    {"CalibrationSlider1", "Pos_Y", "181"},
    {"CalibrationSlider2", "Pos_Y", "237"},
    {"CalibrationSlider3", "Pos_Y", "293"},
    {"CalibrationSlider1", "HelperText", "CalibrationSliderHelp1"},
    {"CalibrationSlider2", "HelperText", "CalibrationSliderHelp2"},
    {"CalibrationSlider3", "HelperText", "CalibrationSliderHelp3"},
};
struct Copy {
  const char* section;
  const char* from;
};
const Copy kCopies[] = {
    {kTab, "PauseScreenOptionsTab"},
    {kCloud, "RestartMissionButton"},
    {"CalibrationLabel1", "CalibrationLabel0"},
    {"CalibrationLabel2", "CalibrationLabel0"},
    {"CalibrationLabel3", "CalibrationLabel0"},
    {"CalibrationSlider1", "CalibrationSlider0"},
    {"CalibrationSlider2", "CalibrationSlider0"},
    {"CalibrationSlider3", "CalibrationSlider0"},
    {"CalibrationSliderHelp1", "CalibrationSliderHelp0"},
    {"CalibrationSliderHelp2", "CalibrationSliderHelp0"},
    {"CalibrationSliderHelp3", "CalibrationSliderHelp0"},
};
constexpr uint32_t kPopupRows = 4;  // CalibrationLabel/Slider 0 to 3

struct Extra {
  uint32_t file = 0;  // the layout file object the screen was built from
  uint32_t tab = 0, pane = 0;
};
std::map<uint32_t, Extra> g_pause;  // pause screen -> its Options tab and pane
std::map<uint32_t, uint32_t> g_cloud;  // save or load screen -> its Cloud Saves button
std::set<uint32_t> g_popups;        // brightness popups being built (AVOptionsWindow)
std::set<uint32_t> g_hdrPopups;     // ... and those with the HDR rows

// A thiscall into the guest from a patch: the patch's registers are kept.
uint32_t CallThis(uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
  Ctx* c = Current();
  const Ctx saved = *c;
  c->ecx = self;
  const uint32_t r = CallGuest(fn, args);
  *c = saved;
  return r;
}
uint32_t CallVirtual(uint32_t self, uint32_t offset, std::initializer_list<uint32_t> args) {
  return CallThis(R32(R32(self) + offset), self, args);
}

// A guest copy of a string, kept for good.
uint32_t GuestText(const std::string& s) {
  static std::map<std::string, uint32_t> texts;
  uint32_t& p = texts[s];
  if (!p) p = GuestString(s);
  return p;
}
// A guest FString holding `s`, kept for good, for the game to read only. Its
// text is the host's (a length, then the characters), not the game
// allocator's, which an engine restart frees.
uint32_t GuestFString(const std::string& s) {
  static std::map<std::string, uint32_t> strings;
  uint32_t& p = strings[s];
  if (!p) {
    const uint32_t n = static_cast<uint32_t>(s.size() + 1);
    const uint32_t text = GuestAlloc(4 + n);
    W32(text, n - 1);  // the length, without the NUL
    memcpy(T3R_PTR(text + 4), s.c_str(), n);
    p = GuestAlloc(8);
    W32(p, text + 4);
  }
  return p;
}
// An FString's text ("" when empty).
std::string Text(uint32_t fstring) {
  const uint32_t p = fstring ? R32(fstring) : 0;
  return p ? reinterpret_cast<const char*>(T3R_PTR(p)) : "";
}
bool Same(const std::string& a, const char* b) { return _stricmp(a.c_str(), b) == 0; }

// The file is T3UI.ini (a name or a path, any case).
bool IsLayout(uint32_t file) {
  if (!file) return false;
  std::string f = reinterpret_cast<const char*>(T3R_PTR(file));
  const size_t slash = f.find_last_of("\\/:");
  if (slash != std::string::npos) f = f.substr(slash + 1);
  return Same(f, "T3UI.ini") || Same(f, "T3UI");
}

uint32_t CreateWindowNamed(uint32_t parent, uint32_t file, const char* name) {
  static uint32_t temp = GuestAlloc(16);
  const uint32_t n = CallThis(kNameInit, temp, {GuestText(name)});
  const uint32_t w = CallThis(kCreateWindow, R32(kWindows), {parent, file, n});
  CallThis(kNameFree, temp, {});
  return w;
}
void Append(uint32_t array, uint32_t value) {
  const uint32_t n = R32(array);
  CallThis(kArraySetNum, array, {n + 1});
  W32(R32(array + 8) + 4 * n, value);
}

uint32_t CloudButton(uint32_t screen) {
  auto it = g_cloud.find(screen);
  return it == g_cloud.end() ? 0 : it->second;
}

}  // namespace

void (*g_cloudSaves)() = nullptr;


// The controller steps from button to button. Every window the pointer can
// choose is taken from the menu on top with its place on screen, as the
// game's own test of the pointer has it (0x10A530A0), and the pointer goes to
// the nearest one that way: hovering chooses it and a click presses it, as
// with the mouse.
namespace {
constexpr uint32_t kParent = 0xA4, kSelectable = 0xB8, kShown = 0xD8, kHasFlag = 0x100;
constexpr uint32_t kPosition = 0x120, kBox = 0x3C;
constexpr uint32_t kUnits = 0xCC, kPixels = 0xB0;  // the manager's: the screen in UI units and in pixels (floats)
float F32(uint32_t a) {
  const uint32_t v = R32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
struct Spot {
  uint32_t window;
  float x0, y0, x1, y1;
  float zoom = 1;  // what a tilted screen's depth makes of sizes (the game's test leaves it out)
};
void Spots(uint32_t window, uint32_t manager, int depth, std::vector<Spot>* out) {
  if (!window || depth > 8 || !(CallVirtual(window, kShown, {}) & 0xFF)) return;
  bool chosen = false;
  if (CallVirtual(window, kSelectable, {}) & 0xFF) {
    static const uint32_t pos = GuestAlloc(16), box = GuestAlloc(32);
    CallVirtual(window, kPosition, {pos});
    float x = F32(pos), y = F32(pos + 4), zoom = 1;
    const uint32_t parent = CallVirtual(window, kParent, {});
    if (parent && (CallVirtual(parent, kHasFlag, {0x10}) & 0xFF)) {
      const float k = F32(pos + 8) / F32(manager + 0x1DC) + 1.f;
      const float cx = F32(manager + kUnits) * 0.5f, cy = F32(manager + kUnits + 4) * 0.5f;
      zoom = 1.f / k;
      x = (x - cx) / k + cx, y = (y - cy) / k + cy;
    }
    CallVirtual(window, kBox, {box});
    const Spot s{window, x + std::min(F32(box), F32(box + 12)), y + std::min(F32(box + 4), F32(box + 16)),
                 x + std::max(F32(box), F32(box + 12)), y + std::max(F32(box + 4), F32(box + 16)), zoom};
    chosen = s.x1 - s.x0 > 1 && s.y1 - s.y0 > 1;
    if (chosen) out->push_back(s);
  }
  uint32_t n = R32(window + kChildren);
  const uint32_t data = R32(window + kChildren + 8);
  // Of a scroll bar (T3ScrollBarWindow) only its two arrows.
  if (R32(window) == 0x10E87D58 && n > 2) n = 2;
  const size_t own = out->size();
  for (uint32_t i = 0; i < n && i < 256; ++i) Spots(R32(data + 4 * i), manager, depth + 1, out);
  if (chosen && out->size() > own) out->erase(out->begin() + static_cast<ptrdiff_t>(own) - 1);  // its parts instead
}

float Gap(float a0, float a1, float b0, float b1) { return std::max({0.f, b0 - a1, a0 - b1}); }

// Where the pointer goes on one: its middle, or a slider's handle, so that a
// press there changes nothing. `value`: the slider's.
constexpr uint32_t kSlider = 0x10E84978;  // T3SliderWindow
constexpr uint32_t kAcross = 0x1DC, kMargin = 0x1E0, kLeast = 0x1E8, kMost = 0x1EC, kValue = 0x1F0, kTarget = 0x1F4;
bool Slider(uint32_t window) { return window && R32(window) == kSlider && R8(window + kAcross); }
void PointAt(const Spot& s, int32_t value, float sx, float sy) {
  float x = (s.x0 + s.x1) * 0.5f;
  if (Slider(s.window)) {
    const float middle = x;
    const int32_t least = static_cast<int32_t>(R32(s.window + kLeast)), most = static_cast<int32_t>(R32(s.window + kMost));
    const float x0 = s.x0 + F32(s.window + kMargin), x1 = s.x1 - F32(s.window + kMargin + 4);
    if (most > least) x = x0 + (x1 - x0) * static_cast<float>(value - least) / static_cast<float>(most - least);
    x = middle + (x - middle) * s.zoom;
  }
  SetMenuPointer(static_cast<int32_t>(x * sx), static_cast<int32_t>((s.y0 + s.y1) * 0.5f * sy));
}
}  // namespace

bool StepMenuPointer(int dx, int dy, bool held) {
  constexpr uint32_t kModalList = 0x8C, kModalCount = 0x90;
  const uint32_t manager = R32(kWindows), list = manager ? R32(manager + kModalList) : 0;
  int32_t px, py;
  if (!list || !PointerInBackBuffer(&px, &py)) return false;
  uint32_t top = 0, node = R32(list);
  for (uint32_t n = R32(manager + kModalCount); n && node != list && !top; --n, node = R32(node)) {  // the newest first
    const uint32_t window = R32(node + 8);
    if (window && (CallVirtual(window, kShown, {}) & 0xFF)) top = window;
  }
  std::vector<Spot> spots;
  Spots(top, manager, 0, &spots);
  const float sx = F32(manager + kPixels) / F32(manager + kUnits);
  const float sy = F32(manager + kPixels + 4) / F32(manager + kUnits + 4);
  const float x = static_cast<float>(px) / sx, y = static_cast<float>(py) / sy;

  // From what the pointer is on, or from the pointer.
  Spot from{0, x, y, x, y};
  for (const Spot& s : spots)
    if (x >= s.x0 && x <= s.x1 && y >= s.y0 && y <= s.y1) from = s;
  if (dx && Slider(from.window)) {  // its value, by one or faster while held
    const uint32_t w = from.window;
    const int32_t least = static_cast<int32_t>(R32(w + kLeast)), most = static_cast<int32_t>(R32(w + kMost));
    const int32_t by = held ? std::max(1, (most - least) / 20) : 1;
    const int32_t value = std::clamp(static_cast<int32_t>(R32(w + kValue)) + dx * by, least, std::max(least, most));
    W32(w + kTarget, static_cast<uint32_t>(value));  // as the game's own step (0x10A57820)
    PointAt(from, value, sx, sy);
    return true;
  }
  const Spot* best = nullptr;
  float least = 0;
  for (int any = 0; any < (from.window ? 1 : 2) && !best; ++any) {
    for (const Spot& s : spots) {
      if (s.window == from.window) continue;
      const float ahead = dx ? (s.x0 + s.x1 - from.x0 - from.x1) * 0.5f * static_cast<float>(dx)
                             : (s.y0 + s.y1 - from.y0 - from.y1) * 0.5f * static_cast<float>(dy);
      const float size = dx ? std::max(s.x1 - s.x0, from.x1 - from.x0) : std::max(s.y1 - s.y0, from.y1 - from.y0);
      const float gapX = Gap(from.x0, from.x1, s.x0, s.x1), gapY = Gap(from.y0, from.y1, s.y0, s.y1);
      if (!any && (ahead < 1.f || ahead < size * 0.4f)) continue;
      const float across = std::abs(dx ? s.y0 + s.y1 - from.y0 - from.y1 : s.x0 + s.x1 - from.x0 - from.x1) * 0.5f;
      // In line counts for more than near.
      const float side = any ? gapX + gapY : (dx ? gapY : gapX) * 4.f + across * 0.3f;
      const float cost = side + (any ? 0.f : dx ? gapX : gapY) + std::abs(ahead) * 0.1f;
      if (!best || cost < least) best = &s, least = cost;
    }
  }
  if (!best) return false;
  // Past the last save shown (T3LoadSaveButtonWindow): the list scrolls while
  // it has more, before anything outside it is next.
  constexpr uint32_t kSlot = 0x10E7EDC0, kFirst = 0x164, kSaves = 0x198, kSlots = 3;
  if (dy && from.window && R32(from.window) == kSlot && R32(best->window) != kSlot) {
    const uint32_t screen = CallVirtual(from.window, kParent, {});
    const uint32_t first = screen ? R32(screen + kFirst) : 0, saves = screen ? R32(screen + kSaves) : 0;
    if (dy < 0 ? first > 0 : first + kSlots < saves) return false;
  }
  PointAt(*best, Slider(best->window) ? static_cast<int32_t>(R32(best->window + kValue)) : 0, sx, sy);
  return true;
}

// The window manager keeps the modal windows that are up (T3UI.ini IsModal:
// every menu, popup, book, map, shop and video, and nothing of the HUD) in a
// list. Its own "a menu is up" test (0x109E3C40) and the pointer leave out
// those without mouse input (videos, books, maps).
bool GameplayOnScreen() {
  constexpr uint32_t kModalList = 0x8C, kModalCount = 0x90, kWindowFlags = 0xE8, kIsModal = 0x1000;
  if (LoadingScreenFrame() || MenuCursorVisible() || MoviePlaying()) return false;
  const uint32_t manager = R32(kWindows);
  if (!manager) return false;  // still starting up
  const uint32_t list = R32(manager + kModalList);
  if (!list) return true;
  // std::list: a node is {next, previous, window}, the head ends it.
  uint32_t node = R32(list);
  for (uint32_t n = R32(manager + kModalCount); n && node != list; --n, node = R32(node)) {
    const uint32_t window = R32(node + 8);
    if (window && (R32(window + kWindowFlags) & kIsModal)) return false;
  }
  return true;
}

extern "C" {

// The config cache's find (0x109103D0, thiscall: section&, key&, file, out&).
// 1: answered (out set); 0: the game looks (perhaps in another section).
int t3r_ui_config(uint32_t esp) {
  const uint32_t file = R32(esp + 12);
  // The game's controller bindings (joystick.cpp).
  const uint32_t name = R32(esp + 8) ? R32(R32(esp + 8)) : 0, in = R32(esp + 4) ? R32(R32(esp + 4)) : 0;
  if (name && in) {
    const char* key = reinterpret_cast<const char*>(T3R_PTR(name));
    if (const char* action = ControllerBinding(reinterpret_cast<const char*>(T3R_PTR(in)), key)) {
      CallThis(kStringAssign, R32(esp + 16), {GuestText(action)});
      return 1;
    }
  }
  if (!IsLayout(file)) return 0;
  const std::string section = Text(R32(esp + 4)), key = Text(R32(esp + 8));
  for (const Key& k : kLayout) {
    if (Same(section, k.section) && Same(key, k.key)) {
      CallThis(kStringAssign, R32(esp + 16), {GuestText(k.value)});
      return 1;
    }
  }
  for (const Copy& c : kCopies) {
    if (Same(section, c.section)) {
      W32(esp + 4, GuestFString(c.from));
      return 0;
    }
  }
  return 0;
}

// A tab screen of the pause screen's class starts building its tabs from
// `file`, section `section` (0x10B747C6): PauseWindow gets the Options tab.
void t3r_pause_file(uint32_t self, uint32_t file, uint32_t section) {
  const uint32_t name = section ? CallThis(kNameText, section, {}) : 0;
  if (name && Same(reinterpret_cast<const char*>(T3R_PTR(name)), "PauseWindow")) g_pause[self] = Extra{file};
  else g_pause.erase(self);
}

// The pause screen built its six tabs (0x10B752A2).
void t3r_pause_build(uint32_t self) {
  auto it = g_pause.find(self);
  if (it == g_pause.end()) return;
  Extra& e = it->second;
  e.tab = CreateWindowNamed(self, e.file, kTab);
  e.pane = CreateWindowNamed(self, e.file, kPane);
  if (!e.tab || !e.pane) {
    T3R_LOG("pause screen: no Options tab (%08X, %08X)", e.tab, e.pane);
    g_pause.erase(it);
    return;
  }
  CallVirtual(e.pane, kShow, {0});  // hidden until its tab is chosen, as the others
  Append(self + kChildren, e.tab);
  Append(self + kTabs, e.tab);
  Append(self + kChildren, e.pane);
  T3R_LOG("pause screen %08X: Options tab %08X, pane %08X", self, e.tab, e.pane);
}

// The number of tab pairs (0x10B75511): one more with the Options tab.
int t3r_pause_extra(uint32_t self) {
  auto it = g_pause.find(self);
  return it != g_pause.end() && it->second.tab ? 1 : 0;
}

// The pairs, the game's six written (0x10B7558B; `pairs` their data).
void t3r_pause_pairs(uint32_t self, uint32_t pairs) {
  if (!t3r_pause_extra(self)) return;
  auto it = g_pause.find(self);
  W32(pairs + 6 * 8, it->second.tab);
  W32(pairs + 6 * 8 + 4, it->second.pane);
}

// The tabs' states as the screen opens (0x10B745A0): the Options tab
// enabled, as the Xbox game's.
void t3r_pause_states(uint32_t self) {
  if (!t3r_pause_extra(self)) return;
  auto it = g_pause.find(self);
  const uint32_t tab = it->second.tab;
  CallVirtual(tab, kShow, {2});
  CallVirtual(tab, kState, {0});
  CallVirtual(tab, kHighlight, {0});
}

// A save or load screen (one class) made its Restart button (0x10B43985).
void t3r_save_build(uint32_t self, uint32_t file, uint32_t section) {
  g_cloud.erase(self);
  const uint32_t name = g_cloudSaves && section ? CallThis(kNameText, section, {}) : 0;
  const char* screen = name ? reinterpret_cast<const char*>(T3R_PTR(name)) : "";
  if (!Same(screen, "UniqueSaveWindow") && !Same(screen, "UniqueLoadWindow")) return;
  const uint32_t button = CreateWindowNamed(self, file, kCloud);
  if (!button) return;
  Append(self + kChildren, button);
  // The layout can only name a text of the game's; this is how it sets others.
  constexpr uint32_t kText = 0x190, kGetState = 0x11C, kRedraw = 0x1D8;
  CallThis(kStringAssign, button + kText, {GuestText("Cloud Saves")});
  CallVirtual(button, kRedraw, {CallVirtual(button, kGetState, {})});
  g_cloud[self] = button;
}

// It is shown or hidden (0x10B42F70).
void t3r_save_show(uint32_t self, uint32_t state) {
  if (const uint32_t b = CloudButton(self)) CallVirtual(b, kShow, {state});
}

// Its buttons are let go of (0x10B431AA).
void t3r_save_reset(uint32_t self) {
  if (const uint32_t b = CloudButton(self)) CallVirtual(b, kState, {0});
}

// The player chooses `item` (0x10B43128): the button the game is to compare
// it with, Restart or ours, and press if it is the one.
uint32_t t3r_save_button(uint32_t self, uint32_t item) {
  constexpr uint32_t kRestart = 0x1B0;
  return item && item == CloudButton(self) ? item : R32(self + kRestart);
}

// Each frame (0x10B459A0): a press whose movement is over is answered.
void t3r_save_update(uint32_t self) {
  constexpr uint32_t kPressed = 0x1A4, kMoving = 0x140, kSetPressed = 0x1BC;
  const uint32_t b = CloudButton(self);
  if (!b || !R8(b + kPressed) || (CallVirtual(b, kMoving, {}) & 0xFF)) return;
  CallVirtual(b, kSetPressed, {0});
  if (g_cloudSaves) g_cloudSaves();
}

// A brightness popup starts its init (0x10B65800; `section` its name).
void t3r_popup_begin(uint32_t self, uint32_t section) {
  const uint32_t name = section ? CallThis(kNameText, section, {}) : 0;
  g_hdrPopups.erase(self);
  if (name && Same(reinterpret_cast<const char*>(T3R_PTR(name)), "AVOptionsWindow")) g_popups.insert(self);
  else g_popups.erase(self);
}

// Its records, Brightness pushed (0x10B658BB; `records` this+0x188).
void t3r_popup_records(uint32_t self, uint32_t records) {
  if (g_popups.count(self) && AppendHdrRecords(records)) g_hdrPopups.insert(self);
}

// How many of `count` records it shows at once (0x10B658F8, 0x10B65996,
// 0x10B65A73): the game's one, or all of them with the HDR rows.
uint32_t t3r_popup_rows(uint32_t self, uint32_t count) {
  const uint32_t most = g_hdrPopups.count(self) ? kPopupRows : 1;
  return count < most ? count : most;
}

// A row's label, after the game's (0x10B64EF7): the HDR rows' are the host's.
void t3r_popup_label(uint32_t option, uint32_t text) { HdrLabel(option, text); }

}  // extern "C"
}  // namespace t3r::hle
