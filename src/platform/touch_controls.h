#pragma once
// On-screen controls for playing by touch (src/platform/touch_controls.cpp).
#include <cstdint>

namespace t3r::touch {

// The screen's size in pixels (the layout follows it).
void SetTouchScreen(int width, int height);
// Whether touches go to the controls now: in gameplay (no menu,
// loading screen or video) while no real controller has been used.
bool TouchControlsActive();
// A real controller was used: the controls step aside for it.
void RealControllerUsed();
// Fingers, by the platform's pointer id, in screen pixels.
void TouchControlDown(int32_t id, float x, float y);
void TouchControlMove(int32_t id, float x, float y);
void TouchControlUp(int32_t id);
// Lets go of everything (the app lost the screen).
void TouchControlsRelease();
// A finger came down: if a movie is playing it is taken for a skip, which a
// ring shows filling until, held a second, it presses Esc. Up lets go first.
bool SkipHoldDown();
void SkipHoldUp();

}  // namespace t3r::touch
