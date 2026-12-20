#pragma once
// The game's own controller support (joystick.cpp) and what it needs from
// the host's controller (gamepad.cpp).
#include <cstdint>

namespace t3r::hle {

// The controller as the game is to see it. Sticks -1 to 1, right and down
// positive; the game applies its own dead zone.
struct PadState {
  static constexpr int kButtons = 12;
  float leftX = 0, leftY = 0, rightX = 0, rightY = 0;
  bool up = false, down = false, left = false, right = false;
  // In the Xbox version's order: A, B, X, Y, Black, White, left and right
  // trigger, Start, Back, left and right stick.
  bool button[kButtons] = {};
};
void ReadPadState(PadState* state);
// A motor's strength, 0 to 1: 0 the low-frequency one, 1 the high.
void SetPadRumble(int motor, float strength);

// The DirectInput side (dinput.cpp): the device's entry in an enumeration
// (a DIDEVICEINSTANCEA), whether a GUID is its, and the guest device.
void DescribeGameController(void* instance);
bool IsGameController(const void* guid);
uint32_t GameController();

// What a binding section of the game's settings has for a controller input
// ("Joy1", ...); null for anything else (menus.cpp, the config lookup).
const char* ControllerBinding(const char* section, const char* key);

}  // namespace t3r::hle
