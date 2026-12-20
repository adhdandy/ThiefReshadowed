#pragma once
// The installed game and the mods as the files the game sees (game_files.cpp).
#include <string>

namespace t3r::desktop {
// The folder with System/T3Main.exe in it, in any case: `dir` itself, or its
// parent when `dir` is the System folder. Empty when there is none.
std::string FindGame(const std::string& dir);
// The folder of that (lower-case) name in dir, in any case; empty when there
// is none.
std::string FindFolder(const std::string& dir, const char* name);
// Gives the game's files and those of the mod folders under modsDir to the
// compatibility layer. Returns how many files.
int AddGameFiles(const std::string& gameDir, const std::string& modsDir);
}  // namespace t3r::desktop
