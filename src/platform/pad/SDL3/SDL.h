#pragma once
// The part of SDL3's gamepad API that hle/gamepad.cpp uses, for platforms
// whose app reads the controllers itself (Android's NativeActivity, the
// desktop app's window thread): controllers whose
// state the platform sets (platform/pad/pad.h), implemented in pad.cpp.
#include <cstdint>

typedef uint32_t SDL_JoystickID;
typedef uint32_t SDL_InitFlags;
struct SDL_Gamepad;

#define SDL_INIT_GAMEPAD 0x00002000u
#define SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS"
#define SDL_VERSIONNUM_MAJOR(v) ((v) / 1000000)
#define SDL_VERSIONNUM_MINOR(v) (((v) / 1000) % 1000)
#define SDL_VERSIONNUM_MICRO(v) ((v) % 1000)

typedef enum SDL_GamepadAxis {
  SDL_GAMEPAD_AXIS_INVALID = -1,
  SDL_GAMEPAD_AXIS_LEFTX,
  SDL_GAMEPAD_AXIS_LEFTY,
  SDL_GAMEPAD_AXIS_RIGHTX,
  SDL_GAMEPAD_AXIS_RIGHTY,
  SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
  SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
  SDL_GAMEPAD_AXIS_COUNT
} SDL_GamepadAxis;

typedef enum SDL_GamepadButton {
  SDL_GAMEPAD_BUTTON_INVALID = -1,
  SDL_GAMEPAD_BUTTON_SOUTH,
  SDL_GAMEPAD_BUTTON_EAST,
  SDL_GAMEPAD_BUTTON_WEST,
  SDL_GAMEPAD_BUTTON_NORTH,
  SDL_GAMEPAD_BUTTON_BACK,
  SDL_GAMEPAD_BUTTON_GUIDE,
  SDL_GAMEPAD_BUTTON_START,
  SDL_GAMEPAD_BUTTON_LEFT_STICK,
  SDL_GAMEPAD_BUTTON_RIGHT_STICK,
  SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
  SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
  SDL_GAMEPAD_BUTTON_DPAD_UP,
  SDL_GAMEPAD_BUTTON_DPAD_DOWN,
  SDL_GAMEPAD_BUTTON_DPAD_LEFT,
  SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
  SDL_GAMEPAD_BUTTON_COUNT = 26
} SDL_GamepadButton;

enum { SDL_EVENT_GAMEPAD_ADDED = 0x653, SDL_EVENT_GAMEPAD_REMOVED = 0x654 };
typedef struct SDL_GamepadDeviceEvent {
  uint32_t type;
  uint32_t reserved;
  uint64_t timestamp;
  SDL_JoystickID which;
} SDL_GamepadDeviceEvent;
typedef union SDL_Event {
  uint32_t type;
  SDL_GamepadDeviceEvent gdevice;
  uint8_t padding[128];
} SDL_Event;

// Under names of their own: the desktop app (src/desktop) links the real SDL3
// beside this, for its window, sound and controllers.
#define SDL_Init t3r_pad_SDL_Init
#define SDL_Quit t3r_pad_SDL_Quit
#define SDL_SetHint t3r_pad_SDL_SetHint
#define SDL_GetError t3r_pad_SDL_GetError
#define SDL_GetVersion t3r_pad_SDL_GetVersion
#define SDL_PollEvent t3r_pad_SDL_PollEvent
#define SDL_OpenGamepad t3r_pad_SDL_OpenGamepad
#define SDL_CloseGamepad t3r_pad_SDL_CloseGamepad
#define SDL_GetGamepadName t3r_pad_SDL_GetGamepadName
#define SDL_GetGamepadID t3r_pad_SDL_GetGamepadID
#define SDL_GetGamepads t3r_pad_SDL_GetGamepads
#define SDL_GetGamepadAxis t3r_pad_SDL_GetGamepadAxis
#define SDL_GetGamepadButton t3r_pad_SDL_GetGamepadButton
#define SDL_RumbleGamepad t3r_pad_SDL_RumbleGamepad
#define SDL_free t3r_pad_SDL_free

bool SDL_Init(SDL_InitFlags flags);
void SDL_Quit();
bool SDL_SetHint(const char* name, const char* value);
const char* SDL_GetError();
int SDL_GetVersion();
bool SDL_PollEvent(SDL_Event* e);
SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id);
void SDL_CloseGamepad(SDL_Gamepad* pad);
const char* SDL_GetGamepadName(SDL_Gamepad* pad);
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad* pad);
SDL_JoystickID* SDL_GetGamepads(int* count);
int16_t SDL_GetGamepadAxis(SDL_Gamepad* pad, SDL_GamepadAxis axis);
bool SDL_GetGamepadButton(SDL_Gamepad* pad, SDL_GamepadButton button);
bool SDL_RumbleGamepad(SDL_Gamepad* pad, uint16_t low, uint16_t high, uint32_t ms);
void SDL_free(void* p);
