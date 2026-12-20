#pragma once
// Performance overlay (fps, frame time, frame-time graph); see overlay.cpp.

namespace t3r::overlay {

// Shows or hides the overlay (host key binding).
void Toggle();
// A frame was presented, after any wait for the cap or vsync (the host, each
// Present): the moment frame times are measured between.
void FramePresented();

}  // namespace t3r::overlay
