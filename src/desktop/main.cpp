// The desktop program's entry: everything is in game.cpp, which is built
// apart from the game's side (it has SDL3's own headers).
int DesktopMain(int argc, char** argv);
int main(int argc, char** argv) { return DesktopMain(argc, argv); }
