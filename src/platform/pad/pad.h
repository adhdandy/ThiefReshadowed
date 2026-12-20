#pragma once
// Game controllers from the platform (Android's input events), read by
// hle/gamepad.cpp through the SDL3 stand-in in this folder.
#include <cstdint>

namespace t3r::pad {
// Controllers are told apart by the platform's device id.
void Connected(int32_t device, const char* name);
void Disconnected(int32_t device);
// SDL's ranges: sticks -32768..32767 (down and right positive), triggers 0..32767.
void SetAxis(int32_t device, int axis, int16_t value);   // SDL_GamepadAxis
void SetButton(int32_t device, int button, bool down);   // SDL_GamepadButton
// Vibrates a controller: its two motors 0..65535, for ms milliseconds (both
// 0: stops). Called on the game's thread.
extern void (*g_rumble)(int32_t device, uint16_t low, uint16_t high, uint32_t ms);
}  // namespace t3r::pad
