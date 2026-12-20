#pragma once
// The saves as one file, for the player's Google Drive (src/android/cloud_saves.cpp).
#include <string>

namespace t3r::android {

// Puts back a copy the player took from Drive, if there is one, then keeps
// <dataDir>/cloud/saves.dat up to date with the saves and settings under
// <dataDir>. Call before the game starts. `log` takes a line of text;
// `copied` is called (on a thread of this) when the file is new. Whether a
// copy was put back.
bool StartCloudSaves(const std::string& dataDir, void (*log)(const char* text), void (*copied)());

// The two halves, for StartCloudSaves and for testing. Both answer whether
// they did something.
bool RestoreCloudCopy(const std::string& dataDir, void (*log)(const char* text));
bool WriteCloudCopy(const std::string& dataDir, void (*log)(const char* text), const char* name = "saves.dat");

// Looks for changes now instead of at the next turn (the app is leaving the screen).
void CloudSavesSoon();

}  // namespace t3r::android
