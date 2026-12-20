#!/usr/bin/env python3
"""Builds the ThiefReshadowed launcher and packages it with the source tree it builds from.

There is one package per system, made on that system, and its launcher builds
only for it:

  Windows   T3RLauncher-<version>-windows-x64.zip: a folder with T3RLauncher.exe,
            source/ and README.txt. Builds the Windows game and the Android app.
  Linux     T3RLauncher-<version>-linux-<arch>.AppImage. Builds the Linux game.
  macOS     T3RLauncher-<version>-macos-arm64.zip: "ThiefReshadowed Launcher.app".
            Builds the macOS game and the iPhone and iPad app (.ipa, with Xcode).

They go to build/launcher-package. Each carries the repository's own files (those
git tracks or would track: no build output, no mod content, no game files); an
AppImage and a .app work on a copy of them in the user's data folder
(launcher/src/place.rs). The tools the game build needs are fetched by the
launcher on the player's machine; the package holds none of them.

Needs Rust (rustup: cargo on PATH or in ~/.cargo/bin) and git. Linux and macOS
also use the Tauri command line, installed into build/launcher-package/tools
the first time. On Linux it needs Tauri's libraries (libwebkit2gtk-4.1-dev and
the others in docs/LAUNCHER.md), and an AppImage runs only on systems as new as
the one it was made on: use an old one, such as Ubuntu 22.04.

Examples:
  python launcher/package.py
  python launcher/package.py --skip-build      (Windows: package the existing release build)
  python launcher/package.py --no-zip          (Windows: leave the folder, make no zip)
"""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

LAUNCHER = Path(__file__).resolve().parent
ROOT = LAUNCHER.parent
EXE = "T3RLauncher" + (".exe" if os.name == "nt" else "")

PRODUCT = "ThiefReshadowed Launcher"  # tauri.conf.json's productName
TAURI_CLI = "2.13.1"
MANIFEST = ".t3r-source"  # launcher/src/place.rs

README = """ThiefReshadowed launcher {version}

Start {exe}. It asks for your Thief: Deadly Shadows folder (Steam or GOG,
retail 1.1), checks System\\T3Main.exe, fetches the build tools it needs,
recompiles and builds the game from source\\ for Windows or Android, and copies the result with the
game's files to ThiefReshadowed\\ beside it. Then press Play.

Mods: copy mod folders into ThiefReshadowed\\Mods.

No game code or data is included: the build runs on your own copy of the game.
Don't share the ThiefReshadowed folder or the build output.

Documentation: source\\docs\\LAUNCHER.md
"""


def find_cargo():
    cargo = shutil.which("cargo")
    if not cargo:
        home = Path.home() / ".cargo" / "bin" / ("cargo.exe" if os.name == "nt" else "cargo")
        cargo = str(home) if home.exists() else None
    if not cargo:
        sys.exit("cargo was not found: install Rust with rustup (https://rustup.rs) and try again.")
    return cargo


def run(cmd, **kw):
    print("+", " ".join(f'"{c}"' if " " in str(c) else str(c) for c in cmd), flush=True)
    if subprocess.call(cmd, **kw) != 0:
        sys.exit(f"Failed: {cmd[0]}")


ICON = "launcher/icons/icon.png"


def source_files():
    """The repository's files: tracked or not ignored, still on disk; not the launcher
    itself, but for the icon, which the Mac game's app has too (cmake/MacApp.cmake)."""
    try:
        out = subprocess.run(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                             cwd=ROOT, capture_output=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        sys.exit(f"git ls-files failed ({e}): run this from a git checkout of ThiefReshadowed.")
    files = sorted({f for f in out.decode("utf-8").split("\0") if f})
    return [f for f in files if (not f.startswith("launcher/") or f == ICON) and (ROOT / f).is_file()]


def clear_stage(stage):
    """Removes what an earlier run put in the folder. What the launcher made there
    when it was run from it (source/build: fetched tools and build trees, the
    game it copied, its settings) and the mods put in source/mods are kept, and
    are not zipped."""
    if not stage.exists():
        return
    for item in (stage / EXE, stage / "README.txt"):
        item.unlink(missing_ok=True)
    source = stage / "source"
    if source.exists():
        for item in source.iterdir():
            if item.name in ("build", "mods"):
                continue
            shutil.rmtree(item) if item.is_dir() else item.unlink()


def packaged(stage, files):
    """The files that belong in the zip: the launcher, README.txt and the source files
    copied by this run (not the mods and build output kept beside them)."""
    yield stage / EXE
    yield stage / "README.txt"
    for f in files:
        yield stage / "source" / f


def copy_source(dest, files):
    for f in files:
        (dest / f).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / f, dest / f)


def tauri_cli(out):
    """The pinned Tauri command line (cargo-tauri), which makes the AppImage and the .app."""
    root = out / "tools"
    exe = root / "bin" / "cargo-tauri"
    found = subprocess.run([exe, "--version"], capture_output=True, text=True).stdout if exe.exists() else ""
    if not found.strip().endswith(" " + TAURI_CLI):
        run([find_cargo(), "install", "tauri-cli", "--version", TAURI_CLI, "--locked", "--root", str(root)])
    return exe


def bundle(out, name):
    """Makes the AppImage or the .app with the source tree inside."""
    stage = out / "stage" / "source"
    if stage.exists():
        shutil.rmtree(stage)
    files = source_files()
    copy_source(stage, files)
    # What the launcher compares with its working copy (place.rs).
    (stage / MANIFEST).write_text("".join(
        f"{hashlib.sha256((stage / f).read_bytes()).hexdigest()}  {f}\n" for f in files), encoding="utf-8")
    print(f"Staged {stage} ({len(files)} source files)")

    mac = platform.system() == "Darwin"
    config = {"bundle": {"active": True, "category": "Game", "resources": {str(stage): "source"},
                         "icon": ["icons/icon.png"]}}
    if mac:
        # Signed for this machine only ("-"), without a developer certificate.
        config["bundle"]["macOS"] = {"signingIdentity": "-", "minimumSystemVersion": "12.0"}
    built = LAUNCHER / "target" / "release" / "bundle" / ("macos" if mac else "appimage")
    if built.exists():
        shutil.rmtree(built)
    env = dict(os.environ, PATH=os.pathsep.join([str(Path(find_cargo()).parent), os.environ["PATH"]]))
    run([str(tauri_cli(out)), "build", "--bundles", "app" if mac else "appimage", "--config", json.dumps(config),
         "--", "--locked"], cwd=LAUNCHER, env=env)

    if mac:
        package = out / f"{name}.zip"
        package.unlink(missing_ok=True)
        # ditto, not zipfile: it keeps the app's permissions and signature.
        run(["ditto", "-c", "-k", "--keepParent", str(built / f"{PRODUCT}.app"), str(package)])
    else:
        package = out / f"{name}.AppImage"
        shutil.copy2(next(built.glob("*.AppImage")), package)
        package.chmod(0o755)
    print(f"Packaged {package} ({package.stat().st_size / 1e6:.1f} MB)")


def target_name(version):
    system = {"Windows": "windows", "Linux": "linux", "Darwin": "macos"}.get(platform.system(), platform.system().lower())
    machine = platform.machine().lower()
    arch = {"amd64": "x64", "x86_64": "x64", "arm64": "arm64", "aarch64": "arm64"}.get(machine, machine)
    return f"T3RLauncher-{version}-{system}-{arch}"


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                     epilog=__doc__.split("\n\n", 1)[1],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--skip-build", action="store_true", help="Windows: package the existing release build")
    parser.add_argument("--no-zip", action="store_true", help="Windows: leave the folder, make no zip")
    parser.add_argument("--out", type=Path, default=ROOT / "build" / "launcher-package",
                        help="where the package goes (default: build/launcher-package)")
    args = parser.parse_args()

    version = re.search(r'^version = "(.+)"', (LAUNCHER / "Cargo.toml").read_text(encoding="utf-8"), re.M)[1]
    args.out = args.out.resolve()
    if os.name != "nt":
        args.out.mkdir(parents=True, exist_ok=True)
        return bundle(args.out, target_name(version))
    if not (LAUNCHER / "google_client.enc").exists():
        print("Note: no launcher/google_client.enc, so the Android app will have no cloud saves "
              "(launcher/google_client.py).")
    if not args.skip_build:
        run([find_cargo(), "build", "--release", "--locked", "--manifest-path", str(LAUNCHER / "Cargo.toml")])
    exe = LAUNCHER / "target" / "release" / EXE
    if not exe.exists():
        sys.exit(f"{exe} is missing: build it first (drop --skip-build).")

    name = target_name(version)
    stage = args.out / name
    clear_stage(stage)
    (stage / "source").mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe, stage / EXE)
    files = source_files()
    copy_source(stage / "source", files)
    (stage / "README.txt").write_text(README.format(version=version, exe=EXE), encoding="utf-8")
    print(f"Staged {stage} ({len(files)} source files)")

    if not args.no_zip:
        archive = args.out / f"{name}.zip"
        archive.unlink(missing_ok=True)
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for path in packaged(stage, files):
                z.write(path, Path(name) / path.relative_to(stage))
        print(f"Packaged {archive} ({archive.stat().st_size / 1e6:.1f} MB)")


if __name__ == "__main__":
    main()
