#!/usr/bin/env python3
"""Packages the iOS app with the game's files and the mods (run by cmake/IosApp.cmake).

The game folder's Content and System (from your own install) are merged with
the mods found in the mods folder, by the rules and code of
tools/android/package_data.py: every path in lower case, the mods in the order
of their paths, a later one winning. They go under game/ in the app, with
game/.mod_textures listing the mods' loose files for src/hle/mods.cpp.

--out writes an .ipa (a zip with Payload/ThiefReshadowed.app), the game's
files stored uncompressed: most are compressed already. It is not signed; the
program that installs it signs it. --into-app puts the files into the .app
folder itself, for a simulator.

Nothing is done when neither the app, the files nor the mods have changed.
"""

import argparse
import hashlib
import os
import shutil
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "android"))
from package_data import LOOSE, game_files, mod_order  # noqa: E402

FORMAT = 1  # bump when the layout changes, to repack


def stored(name, mode):
    info = zipfile.ZipInfo(name, (2000, 1, 1, 0, 0, 0))
    info.create_system = 3  # Unix: the mode counts
    info.external_attr = (0o100000 | mode) << 16
    return info


def add(ipa, name, path, compress, mode=0o644):
    info = stored(name, mode)
    info.compress_type = zipfile.ZIP_DEFLATED if compress else zipfile.ZIP_STORED
    info.file_size = path.stat().st_size
    with open(path, "rb") as src, ipa.open(info, "w") as dst:
        shutil.copyfileobj(src, dst, 1 << 20)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--app", type=Path, required=True)
    p.add_argument("--game-dir", type=Path, required=True)
    p.add_argument("--mods-dir", type=Path, required=True)
    to = p.add_mutually_exclusive_group(required=True)
    to.add_argument("--out", type=Path)
    to.add_argument("--into-app", action="store_true")
    args = p.parse_args()

    files = game_files(args.game_dir)
    if "system/t3main.exe" not in files:
        sys.exit(f"No game at {args.game_dir} (System/T3Main.exe is missing)")
    for path in args.game_dir.iterdir():
        if path.name.lower() == "user.ini" and path.is_file():
            files["user.ini"] = path
    game_count, replaced, loose = len(files), 0, set()
    mods = mod_order(args.mods_dir)
    for folder in mods:
        for rel, path in game_files(folder).items():
            if any(rel.startswith(top) and rel.endswith(ext) for top, ext in LOOSE.items()):
                loose.add(rel.rsplit("/", 1)[1].removesuffix(".dds"))
            replaced += rel in files
            files[rel] = path
    listed = "".join(f"{name}\n" for name in sorted(loose))

    app = [f for f in sorted(args.app.rglob("*")) if f.is_file() and f.relative_to(args.app).parts[0] != "game"]
    h = hashlib.sha256(f"{FORMAT}|{listed}".encode())
    for name, path in [(str(f.relative_to(args.app)), f) for f in (app if args.out else [])] + sorted(files.items()):
        st = path.stat()
        h.update(f"{name}|{path}|{st.st_size}|{st.st_mtime_ns}\n".encode())
    target = args.out or args.app / "game"
    stamp = args.app.parent / f"{target.name}.stamp"
    total = sum(f.stat().st_size for f in files.values())
    summary = (f"{target}: {game_count} game files, mods "
               f"{', '.join(m.relative_to(args.mods_dir).as_posix() for m in reversed(mods)) or 'none'} "
               f"({replaced} replaced, {len(files) - game_count} added): {total / 1e9:.2f} GB")
    if target.exists() and stamp.exists() and stamp.read_text() == h.hexdigest():
        print(f"{summary} (up to date)")
        return
    stamp.unlink(missing_ok=True)

    if args.into_app:
        shutil.rmtree(target, ignore_errors=True)
        for rel, path in sorted(files.items()):
            (target / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target / rel)
        (target / ".mod_textures").write_text(listed, encoding="utf-8")
    else:
        root = f"Payload/{args.app.name}"
        part = target.with_name(target.name + ".part")
        with zipfile.ZipFile(part, "w") as ipa:
            for f in app:
                program = os.access(f, os.X_OK) or f.name in (args.app.stem, "MoltenVK")
                add(ipa, f"{root}/{f.relative_to(args.app).as_posix()}", f, True, 0o755 if program else 0o644)
            ipa.writestr(stored(f"{root}/game/.mod_textures", 0o644), listed)
            for rel, path in sorted(files.items()):
                add(ipa, f"{root}/game/{rel}", path, False)
        part.replace(target)
    stamp.write_text(h.hexdigest())
    print(summary)


if __name__ == "__main__":
    main()
