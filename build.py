#!/usr/bin/env python3
"""Configures and builds ThiefReshadowed.

x64 builds the playable game (the 64-bit Windows host) into
build/x64-<config>/dist. x86 and arm64 build the recompiled game and the
portable core against the host interface stubs (t3r_portable_check) in
build/<arch>-<config>, x86 also the x87 self-tests; they have no platform
host. Those three need Windows with Visual Studio and compile with its
clang-cl ("C++ Clang tools for Windows"); arm64 is cross-compiled and its
check cannot run on x64.

macos-arm64 builds the playable ThiefReshadowed.app into
build/macos-arm64-release/dist, on a Mac with Apple's compiler (Xcode or the
Command Line Tools: xcode-select --install).

ios-arm64 builds the iPhone and iPad app with the game's files and the mods in
it, build/ios-arm64-release/ThiefReshadowed.ipa, on a Mac with Xcode. It is not
signed: the program that installs it on your device does that.
ios-simulator-arm64 builds the same for Xcode's simulators (dist/ThiefReshadowed.app).

zig-windows-x64, zig-linux-x64, zig-linux-arm64, zig-macos-arm64 and
android-arm64 use the CMake presets of those names (Release only) and run on
any OS: Zig and the Android NDK are downloaded into build/toolchains the first
time. They need a CMake that can check HTTPS certificates (cmake.org's or
Visual Studio's). The zig-linux ones build the playable game into
build/zig-linux-<cpu>-release/dist. android-arm64 also packages build/android-arm64-release/
ThiefReshadowed.apk and, beside it, the game files and mods as ThiefReshadowed-data*.apk
(tools/android/deploy.py installs them on a device); that needs Java 17 or
later.

Running it again rebuilds an already-configured tree incrementally.

Examples:
  python build.py --game-dir "E:/Games/steamapps/common/Thief Deadly Shadows"
  python build.py x64
  python build.py android-arm64 zig-linux-x64
"""

import argparse
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
MSVC_ARCHS = {"x86": "vcvars32.bat", "x64": "vcvars64.bat", "arm64": "vcvarsamd64_arm64.bat"}
# Compiled with Visual Studio's clang-cl (cmake/toolchains/clang-cl.cmake).
CLANG_CL_ARCHS = {"x86", "x64", "arm64"}
PRESET_ARCHS = ["zig-windows-x64", "zig-linux-x64", "zig-linux-arm64", "zig-macos-arm64", "macos-arm64",
                "ios-arm64", "ios-simulator-arm64", "android-arm64"]


def default_archs():
    if os.name == "nt":
        return ["x64"]
    host = {"Linux": "linux", "Darwin": "macos"}.get(platform.system())
    cpu = "arm64" if platform.machine().lower() in ("arm64", "aarch64") else "x64"
    preset = f"macos-{cpu}" if host == "macos" else f"zig-{host}-{cpu}"
    if preset not in PRESET_ARCHS:
        sys.exit(f"No default build for this machine ({platform.system()} {platform.machine()}); name a preset.")
    return [preset]


def run(cmd, env=None):
    print("+", " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    if subprocess.call(cmd, env=env) != 0:
        sys.exit(f"Failed: {cmd[0]} {cmd[1]}")


def find_cmake():
    cmake = shutil.which("cmake")
    if not cmake:
        sys.exit("CMake was not found on PATH.")
    return cmake


def find_vswhere():
    rel = Path("Microsoft Visual Studio/Installer/vswhere.exe")
    roots = [Path(os.environ[k]) for k in ("ProgramFiles(x86)", "ProgramFiles") if os.environ.get(k)]
    if os.name == "nt":
        import ctypes
        k = ctypes.windll.kernel32
        k.GetDriveTypeW.argtypes = [ctypes.c_wchar_p]
        mask = k.GetLogicalDrives()
        for i in range(26):
            if mask & (1 << i):
                drive = Path(f"{chr(65 + i)}:/")
                if k.GetDriveTypeW(str(drive)) == 3:  # DRIVE_FIXED
                    roots += [drive / "Program Files (x86)", drive / "Program Files"]
    return next((p for r in roots if (p := r / rel).is_file()), None)


def find_visual_studio():
    vswhere = find_vswhere()
    if not vswhere:
        sys.exit("Visual Studio was not found (no vswhere.exe).")
    vs = subprocess.run([str(vswhere), "-latest", "-prerelease", "-products", "*", "-requires",
                         "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                        capture_output=True, text=True).stdout.strip()
    if not vs:
        sys.exit("Visual Studio with the C++ x86/x64 tools was not found.")
    return Path(vs)


def configured_game_dir():
    """The game folder an earlier configure used, from any build tree's cache."""
    for cache in sorted((ROOT / "build").glob("*/CMakeCache.txt")):
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("T3R_GAME_DIR:") and line.split("=", 1)[1]:
                return line.split("=", 1)[1]
    return ""


def build_preset(cmake, arch, game_dir):
    env = dict(os.environ)
    # The presets read T3R_GAME_DIR from the environment, and an empty one
    # would replace the folder already in the cache.
    game_dir = game_dir or env.get("T3R_GAME_DIR") or configured_game_dir()
    if not game_dir:
        sys.exit(f"{arch}: give --game-dir (the Thief: Deadly Shadows folder) the first time.")
    env["T3R_GAME_DIR"] = game_dir
    run([cmake, "--preset", arch], env)
    run([cmake, "--build", "--preset", arch], env)
    out = ROOT / 'build' / (arch + '-release')
    print(f"Built ({arch}): {out / 'dist' if arch.startswith(('zig-linux', 'macos', 'ios-simulator')) else out}")


def build_vs(cmake, vs, arch, config, game_dir):
    if os.name != "nt":
        sys.exit(f"{arch} builds with Visual Studio and needs Windows; use a zig-* or android-* preset here.")
    vcvars = vs / "VC/Auxiliary/Build" / MSVC_ARCHS[arch]
    build = ROOT / "build" / f"{arch}-{config.lower()}"
    configure = f'"{cmake}" -S "{ROOT}" -B "{build}" -G Ninja -DCMAKE_BUILD_TYPE={config}'
    if arch in CLANG_CL_ARCHS:
        toolchain = ROOT / "cmake/toolchains/clang-cl.cmake"
        configure += f' -DCMAKE_TOOLCHAIN_FILE="{toolchain}"'
        # A tree configured for cl keeps its compiler: start that one afresh.
        cache = build / "CMakeCache.txt"
        lines = cache.read_text(errors="replace").splitlines() if cache.exists() else []
        if "clang-cl" not in next((l for l in lines if l.startswith("CMAKE_C_COMPILER:")), "clang-cl"):
            configure += " --fresh"
    # Read before configuring: a fresh configure forgets it.
    game_dir = game_dir or configured_game_dir()
    if game_dir:
        configure += f' -DT3R_GAME_DIR="{game_dir}"'
    # Each architecture in its own developer environment, so none leaks into the next.
    line = f'"{vcvars}" >nul && {configure} && "{cmake}" --build "{build}"'
    print("+", line, flush=True)
    if subprocess.call(f'cmd /d /s /c "{line}"') != 0:
        sys.exit(f"Build failed ({arch}).")
    print(f"Built ({arch}): {build / 'dist' if arch == 'x64' else build / 't3r_portable_check.exe'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("arch", nargs="*", choices=[*MSVC_ARCHS, *PRESET_ARCHS],
                        help="what to build (default on Windows: x64; elsewhere: the preset for this machine)")
    parser.add_argument("--config", default="Release", choices=["Release", "Debug", "RelWithDebInfo"],
                        help="Visual Studio builds only; presets are Release")
    parser.add_argument("--game-dir", default="", help="the Thief: Deadly Shadows install to recompile")
    args = parser.parse_args()

    cmake = find_cmake()
    vs = None
    for arch in args.arch or default_archs():
        if arch in PRESET_ARCHS:
            build_preset(cmake, arch, args.game_dir)
        else:
            vs = vs or find_visual_studio()
            build_vs(cmake, vs, arch, args.config, args.game_dir)


if __name__ == "__main__":
    main()
