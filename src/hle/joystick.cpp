// The game's own controller support, kept from the Xbox version.
//
// The PC game still has the Xbox game's controller code behind DirectInput
// (its input object, vtable 0x10E6DC54): analogue movement and turning,
// twelve buttons and the d-pad as bindable inputs, and two vibration
// motors. It was left without bindings. Here the game gets one controller,
// always attached (it looks for controllers only once): a guest DirectInput
// device with the state of the host's controller (gamepad.cpp; at rest
// without one), and the Xbox version's bindings, which DEFAULT.INI still
// lists for that platform. The system's own controllers are not shown to it.
//
// Reads are 0x10AAF320 (DIJOYSTATE2: lX/lY the left stick, lZ/lRz the
// right), vibration 0x10AAE700 and 0x10AAE8B0 (a constant force on each of
// two effects, the first the low motor, 0 to +-32767).
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>

#include <cstdlib>

#include "common/log.h"
#include "hle/com.h"
#include "hle/joystick.h"

namespace t3r::hle {
namespace {

#define HR(x) static_cast<uint32_t>(x)

const GUID kDevice = {0x7433524a, 0x5061, 0x6400, {0x54, 0x33, 0x52, 0x65, 0x63, 0x6f, 0x6d, 0x70}};
constexpr char kName[] = "ThiefReshadowed controller";

uint32_t Ok(Ctx*, Args) { return HR(DI_OK); }
uint32_t One(Ctx*, Args) { return 1; }  // AddRef, Release: the objects stay
uint32_t No(Ctx*, Args) { return HR(DIERR_UNSUPPORTED); }
uint32_t NoInterface(Ctx*, Args a) {
  if (a[2]) W32(a[2], 0);
  return HR(E_NOINTERFACE);
}

// An effect is {vtable, motor, force}.
constexpr uint32_t kForceSize = 0x2C, kForce = 0x30;  // DIEFFECT (32-bit): cbTypeSpecificParams, lpvTypeSpecificParams
uint32_t EffectVtable() {
  static const uint32_t vt = MakeVtable(
      "T3R controller effect",
      {{12, &NoInterface},
       {4, &One},
       {4, &One},
       {16, &Ok},  // Initialize
       {8, &No},   // GetEffectGuid
       {12, [](Ctx*, Args a) -> uint32_t {  // GetParameters(effect, flags): the force
          if (a[1] && R32(a[1] + kForceSize) >= 4 && R32(a[1] + kForce)) W32(R32(a[1] + kForce), R32(a[0] + 8));
          return HR(DI_OK);
        }},
       {12, [](Ctx*, Args a) -> uint32_t {  // SetParameters(effect, flags)
          if (!a[1] || R32(a[1] + kForceSize) < 4 || !R32(a[1] + kForce)) return HR(DI_OK);
          const int32_t force = static_cast<int32_t>(R32(R32(a[1] + kForce)));
          W32(a[0] + 8, static_cast<uint32_t>(force));
          SetPadRumble(static_cast<int>(R32(a[0] + 4)), static_cast<float>(std::abs(force)) / 32767.f);
          return HR(DI_OK);
        }},
       {12, &Ok},  // Start
       {4, &Ok},   // Stop
       {8, [](Ctx*, Args a) -> uint32_t {  // GetEffectStatus
          if (a[1]) W32(a[1], DIEGES_PLAYING);
          return HR(DI_OK);
        }},
       {4, &Ok},    // Download
       {4, &Ok},    // Unload
       {8, &No}});  // Escape
  return vt;
}

uint32_t g_effects = 0;  // made since the device was

uint32_t DeviceVtable() {
  static const uint32_t vt = MakeVtable(
      "T3R controller",
      {{12, &NoInterface},
       {4, &One},
       {4, &One},
       {8, [](Ctx*, Args a) -> uint32_t {  // GetCapabilities
          auto* caps = reinterpret_cast<DIDEVCAPS*>(T3R_PTR(a[1]));
          const DWORD size = caps->dwSize;
          std::memset(caps, 0, size < sizeof(*caps) ? size : sizeof(*caps));
          caps->dwSize = size;
          caps->dwFlags = DIDC_ATTACHED | DIDC_FORCEFEEDBACK;
          caps->dwDevType = DI8DEVTYPE_GAMEPAD;
          caps->dwAxes = 4, caps->dwButtons = 16, caps->dwPOVs = 1;
          return HR(DI_OK);
        }},
       {16, &Ok},  // EnumObjects: the game keeps only names it never uses
       {12, &No},  // GetProperty
       {12, &Ok},  // SetProperty
       {4, &Ok},   // Acquire
       {4, &Ok},   // Unacquire
       {12, [](Ctx*, Args a) -> uint32_t {  // GetDeviceState(size, DIJOYSTATE2)
          if (a[1] < sizeof(DIJOYSTATE)) return HR(DIERR_INVALIDPARAM);
          PadState p;
          ReadPadState(&p);
          std::memset(T3R_PTR(a[2]), 0, a[1]);
          auto* s = reinterpret_cast<DIJOYSTATE*>(T3R_PTR(a[2]));
          const auto axis = [](float v) { return static_cast<LONG>(32767.f + v * 32767.f); };
          s->lX = axis(p.leftX), s->lY = axis(p.leftY);
          // The Xbox's right stick ran the other way on both axes.
          s->lZ = axis(-p.rightX), s->lRz = axis(-p.rightY);
          const int x = p.right - p.left, y = p.down - p.up;
          static const int kPov[3][3] = {{31500, 0, 4500}, {27000, -1, 9000}, {22500, 18000, 13500}};
          const DWORD pov = static_cast<DWORD>(kPov[y + 1][x + 1]);
          s->rgdwPOV[0] = pov;
          s->rgdwPOV[1] = s->rgdwPOV[2] = s->rgdwPOV[3] = 0xFFFFFFFFu;
          for (int i = 0; i < PadState::kButtons; ++i) s->rgbButtons[i] = p.button[i] ? 0x80 : 0;
          return HR(DI_OK);
        }},
       {20, &No},  // GetDeviceData
       {8, &Ok},   // SetDataFormat: the game's is DIJOYSTATE2
       {8, &Ok},   // SetEventNotification
       {12, &Ok},  // SetCooperativeLevel
       {16, &No},  // GetObjectInfo
       {8, &No},   // GetDeviceInfo
       {12, &No},  // RunControlPanel
       {16, &Ok},  // Initialize
       {20, [](Ctx*, Args a) -> uint32_t {  // CreateEffect(guid, effect, out, outer)
          static const uint32_t effects[2] = {GuestAlloc(12), GuestAlloc(12)};
          const uint32_t motor = g_effects++ & 1;
          W32(effects[motor], EffectVtable());
          W32(effects[motor] + 4, motor);
          W32(effects[motor] + 8, 0);
          W32(a[3], effects[motor]);
          return HR(DI_OK);
        }},
       {16, &No},  // EnumEffects
       {12, &No},  // GetEffectInfo
       {8, &No},   // GetForceFeedbackState
       {8, &Ok},   // SendForceFeedbackCommand
       {16, &No},  // EnumCreatedEffectObjects
       {8, &No},   // Escape
       {4, &Ok},   // Poll
       {20, &No},  // SendDeviceData
       {20, &No},  // EnumEffectsInFile
       {20, &No},  // WriteEffectToFile
       {16, &No},  // BuildActionMap
       {16, &No},  // SetActionMap
       {8, &No}});  // GetImageInfo
  return vt;
}

struct Binding {
  const char* key;
  const char* action;
};
// The Xbox version's (DEFAULT.INI, "_XB__tx"), with its Black and White
// buttons on the bumpers. The left stick's button had nothing.
const Binding kGame[] = {
    {"Joy1", "FrobAnalog"},    {"Joy2", "WallFlatten"},     {"Joy3", "Crouch"},
    {"Joy4", "Jump"},          {"Joy5", "DisplayWeapon"},   {"Joy6", "DisplayItem"},
    {"Joy7", "UseItemAnalog"}, {"Joy8", "UseWeapon"},       {"Joy9", "PauseScrn"},
    {"Joy10", "3rdPersonView"}, {"Joy11", "Map"},           {"Joy12", "BowZoomToggle"},
    {"JoyX", "StrafeRightLeft"}, {"JoyY", "MoveForwardBackward"},
    {"JoyZ", "RotateRightLeft"}, {"JoyR", "RotateUpDown"},
    {"JoyPovRight", "LeanRight"}, {"JoyPovLeft", "LeanLeft"},
    {"JoyPovUp", "ZoomIn"},    {"JoyPovDown", "ZoomOut"},
};
const Binding kMenu[] = {
    {"Joy1", "MenuSelect"},   {"Joy2", "MenuBack"},       {"Joy3", "SpecialMenuAction"},
    {"Joy9", "Menu"},         {"Joy10", "MenuBack"},
    {"JoyX", "MenuLeftRight"}, {"JoyY", "MenuUpDown"},
    {"JoyZ", "MenuAltLeftRight"}, {"JoyR", "MenuAltUpDown"},
    {"JoyPovRight", "MenuRight"}, {"JoyPovLeft", "MenuLeft"},
    {"JoyPovUp", "MenuUp"},   {"JoyPovDown", "MenuDown"},
};
const Binding kMenuLayer[] = {
    {"Joy1", "MenuSelect"},   {"Joy2", "MenuBack"},       {"Joy3", "SpecialMenuAction"},
    {"Joy10", "MenuBack"},
    {"JoyX", "MenuLeftRight"}, {"JoyY", "MenuUpDown"},
    {"JoyZ", "MenuAltLeftRight"}, {"JoyR", "MenuAltUpDown"},
    {"JoyPovRight", "MenuRight"}, {"JoyPovLeft", "MenuLeft"},
    {"JoyPovUp", "MenuUp"},   {"JoyPovDown", "MenuDown"},
};
const Binding kMovie[] = {{"Joy1", "MenuBack"}};
const Binding kObjectives[] = {{"Joy9", "Menu"}};
const Binding kMainMenu[] = {{"Joy9", "MenuSelect"}};
const Binding kCycle[] = {
    {"JoyX", "CycleRightLeft"}, {"JoyY", "CycleClear"},
    {"JoyPovLeft", "CycleRightLeft -1.0"}, {"JoyPovRight", "CycleRightLeft 1.0"},
};
struct Section {
  const char* name;
  const Binding* first;
  size_t count;
};
#define T3R_SECTION(name, table) {name, table, sizeof(table) / sizeof(*table)}
const Section kSections[] = {
    T3R_SECTION("GameInputBindings0", kGame),         T3R_SECTION("MenuInputBindings0", kMenu),
    T3R_SECTION("MenuLayerBindings0", kMenuLayer),    T3R_SECTION("FMVLayerBindings0", kMovie),
    T3R_SECTION("ObjectivesLayerBindings0", kObjectives), T3R_SECTION("MainMenuLayerBindings0", kMainMenu),
    T3R_SECTION("CycleLayerBindings0", kCycle),
};
#undef T3R_SECTION

}  // namespace

bool IsGameController(const void* guid) { return std::memcmp(guid, &kDevice, sizeof(GUID)) == 0; }

void DescribeGameController(void* instance) {
  auto* d = static_cast<DIDEVICEINSTANCEA*>(instance);
  std::memset(d, 0, sizeof(*d));
  d->dwSize = sizeof(*d);
  d->guidInstance = d->guidProduct = kDevice;
  d->dwDevType = DI8DEVTYPE_GAMEPAD;
  std::memcpy(d->tszInstanceName, kName, sizeof(kName));
  std::memcpy(d->tszProductName, kName, sizeof(kName));
}

uint32_t GameController() {
  static const uint32_t device = GuestAlloc(8);
  W32(device, DeviceVtable());
  g_effects = 0;
  T3R_LOG("the game's controller support is on");
  return device;
}

const char* ControllerBinding(const char* section, const char* key) {
  if (_strnicmp(key, "Joy", 3) != 0) return nullptr;
  if (strchr(key, '_')) return nullptr;  // "Joy1_XB": the Xbox's own inputs
  for (const Section& s : kSections) {
    if (_stricmp(section, s.name) != 0) continue;
    for (size_t i = 0; i < s.count; ++i)
      if (_stricmp(key, s.first[i].key) == 0) return s.first[i].action;
    return "";  // the PC's leftovers for this input
  }
  return nullptr;
}

}  // namespace t3r::hle
