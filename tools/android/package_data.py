#!/usr/bin/env python3
"""Packages the game's data and the mods into split APKs (run by cmake/AndroidApk.cmake).

The game folder's Content and System (from your own install) are merged with
the mods found in the mods folder: a mod file replaces the game file at the
same path. Mods are found and ordered as the Windows host does
(src/hle/mods.cpp): a mod is a folder with Content or System directly inside,
other folders are searched further down, and they apply in the order of their
paths (case-insensitive), a later one winning. So on Android the mods are
applied at build time; add or remove a mod folder and rebuild.

The merged tree goes into the APKs' assets under game/, with every path in
lower case: the game names its files in any case, as Windows allows, and a
host looks them up lower-cased. Files are stored uncompressed (most are
compressed already, and a stored asset can be mapped or read at an offset
with AAsset_openFileDescriptor).

A whole install is over 3 GB and an APK cannot be: apksigner and Android's
zip reader do not handle ZIP64, and parts of the platform fail past 2 GB. So
the data is cut into feature splits of at most --split-size, named
<name>-data0.apk, <name>-data1.apk, ..., installed together with the base APK:
  python tools/android/deploy.py   (adb install-multiple ThiefReshadowed.apk ThiefReshadowed-data*.apk)
A split's assets are part of the app's AssetManager like the base APK's.

The install's user.ini (the key bindings, which the game needs on its way
to the menu) is packaged as the starting copy; the app writes its own beside
it. Saves, logs, readmes and the Windows programs other than T3Main.exe
(whose data sections the recompiled game uses) are left out.

assets/game/.index (in the first split) lists every packaged file as
"<size> <path>" lines: the app's file system is built from it
(src/platform/win32/kernel.cpp), not by listing the assets. The mods' loose
textures, skeletal animations and meshes (LOOSE, under Content/T3) are listed
in game/.mod_textures, one a line (a texture without its extension), as
src/hle/mods.cpp finds them in mod folders on Windows: the game's packed ones
of those names give way to them.
Nothing is repacked when neither the files nor the settings have changed.
"""

import argparse
import hashlib
import os
import shutil
import sys
import zipfile
from pathlib import Path

from package_apk import sign, run

GAME_FOLDERS = ("Content", "System")
LOOSE = {  # folder -> extension (src/hle/mods.cpp's kLoose)
    "content/t3/pctextures/dynamicallyloaded/": ".dds",
    "content/t3/skeletalmeshes/dynamicallyloaded/": ".pro",
    "content/t3/skeletalanimations/dynamicallyloaded/": ".pan",
}
SKIP_SUFFIXES = {".log", ".dll", ".exe", ".bak", ".tmp"}
KEEP_NAMES = {"system/t3main.exe"}
FORMAT = 3  # bump when the layout changes, to repack


def game_files(root):
    """Lower-case relative path -> file, for the parts of a folder the game reads."""
    files = {}
    for top in GAME_FOLDERS:
        base = root / top
        if not base.is_dir():
            # The folders may themselves be in another case (Linux, a mod).
            base = next((d for d in root.iterdir() if d.is_dir() and d.name.lower() == top.lower()), None)
            if base is None:
                continue
        for dirpath, _, names in os.walk(base):
            for name in names:
                path = Path(dirpath) / name
                rel = path.relative_to(root).as_posix().lower()
                if path.suffix.lower() in SKIP_SUFFIXES and rel not in KEEP_NAMES:
                    continue
                files[rel] = path
    return files


def find_mods(folder, depth=1):
    """The mod folders under `folder`: those with Content or System inside."""
    mods = []
    for d in folder.iterdir():
        if not d.is_dir():
            continue
        if any(c.is_dir() and c.name.lower() in ("content", "system") for c in d.iterdir()):
            mods.append(d)
        elif depth < 4:
            mods += find_mods(d, depth + 1)
    return mods


def mod_order(mods_dir):
    """The mods, lowest priority first (src/hle/mods.cpp's order)."""
    if not mods_dir.is_dir():
        return []
    # Same key as the host: the Windows path under mods, lower-cased.
    return sorted(find_mods(mods_dir), key=lambda d: str(d.relative_to(mods_dir)).replace("/", "\\").lower())


def split_manifest(package, version_code, version_name, split):
    return f"""<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="{package}" split="{split}"
    android:versionCode="{version_code}" android:versionName="{version_name}"
    android:isFeatureSplit="true">
  <application android:hasCode="false" />
</manifest>
"""


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--game-dir", type=Path, required=True)
    p.add_argument("--mods-dir", type=Path, required=True)
    p.add_argument("--out-dir", type=Path, required=True)
    p.add_argument("--exclude-mod", action="append", default=[],
                   help="a mod folder's name to leave out (repeatable)")
    p.add_argument("--name", default="ThiefReshadowed")
    p.add_argument("--split-size", type=int, default=1000, help="largest split, in MB")
    p.add_argument("--package", required=True)
    p.add_argument("--version-code", required=True)
    p.add_argument("--version-name", required=True)
    p.add_argument("--min-sdk", required=True)
    p.add_argument("--target-sdk", required=True)
    p.add_argument("--android-jar", type=Path, required=True)
    p.add_argument("--aapt2", type=Path, required=True)
    p.add_argument("--zipalign", type=Path, required=True)
    p.add_argument("--apksigner-jar", type=Path, required=True)
    p.add_argument("--java", type=Path, required=True)
    p.add_argument("--keytool", type=Path, required=True)
    p.add_argument("--keystore", type=Path, required=True)
    args = p.parse_args()

    if not (args.game_dir / "System" / "T3Main.exe").exists():
        sys.exit(f"No game at {args.game_dir} (System/T3Main.exe is missing)")
    files = game_files(args.game_dir)
    if (args.game_dir / "user.ini").is_file():
        files["user.ini"] = args.game_dir / "user.ini"
    game_count = len(files)
    excluded = {name.lower() for name in args.exclude_mod if name}
    mods = [m for m in mod_order(args.mods_dir) if m.name.lower() not in excluded]
    for name in args.exclude_mod:
        if name:
            print(f"mods: leaving out {name}")
    replaced = added = 0
    mod_loose = set()
    for folder in mods:
        for rel, path in game_files(folder).items():
            if any(rel.startswith(folder_) and rel.endswith(ext) for folder_, ext in LOOSE.items()):
                mod_loose.add(rel.rsplit("/", 1)[1].removesuffix(".dds"))
            if rel in files:
                replaced += 1
            else:
                added += 1
            files[rel] = path

    # Fill the splits in path order (files of a folder stay together).
    limit = args.split_size * 1024 * 1024
    splits, size = [[]], 0
    for rel in sorted(files):
        n = files[rel].stat().st_size
        if splits[-1] and size + n > limit:
            splits.append([])
            size = 0
        splits[-1].append(rel)
        size += n

    # Skip the work when nothing has changed.
    h = hashlib.sha256(f"{FORMAT}|{args.package}|{args.version_code}|{args.version_name}|{args.min_sdk}|"
                       f"{args.target_sdk}|{args.split_size}|{args.keystore}".encode())
    h.update("|".join(sorted(mod_loose)).encode())
    for rel in sorted(files):
        st = files[rel].stat()
        h.update(f"{rel}|{files[rel]}|{st.st_size}|{st.st_mtime_ns}\n".encode())
    stamp = args.out_dir / f"{args.name}-data.stamp"
    outputs = [args.out_dir / f"{args.name}-data{i}.apk" for i in range(len(splits))]
    total = sum(files[r].stat().st_size for r in files)
    summary = (f"game data: {game_count} game files, mods {', '.join(m.relative_to(args.mods_dir).as_posix() for m in reversed(mods)) or 'none'} "
               f"({replaced} replaced, {added} added): {len(files)} files, {total / 1e9:.2f} GB "
               f"in {len(splits)} splits")
    if stamp.exists() and stamp.read_text() == h.hexdigest() and all(o.exists() for o in outputs):
        print(f"{summary} (up to date)")
        return
    stamp.unlink(missing_ok=True)
    for old in args.out_dir.glob(f"{args.name}-data*.apk"):
        old.unlink()

    work = args.out_dir / f"{args.name}-data.apk-work"
    for i, (rels, out) in enumerate(zip(splits, outputs)):
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        manifest = work / "AndroidManifest.xml"
        manifest.write_text(split_manifest(args.package, args.version_code, args.version_name, f"data{i}"),
                            encoding="utf-8")
        base, unaligned, aligned = work / "base.apk", work / "unaligned.apk", work / "aligned.apk"
        run(args.aapt2, "link", "-o", base, "--manifest", manifest, "-I", args.android_jar,
            "--min-sdk-version", args.min_sdk, "--target-sdk-version", args.target_sdk)
        shutil.copyfile(base, unaligned)
        # allowZip64=False: a split that needs ZIP64 would not install, so fail here instead.
        with zipfile.ZipFile(unaligned, "a", allowZip64=False) as apk:
            if i == 0:
                listed = "".join(f"{t}\n" for t in sorted(mod_loose)).encode("utf-8")
                apk.writestr(zipfile.ZipInfo("assets/game/.mod_textures"), listed, compress_type=zipfile.ZIP_STORED)
                index = f"{len(listed)} .mod_textures\n"
                index += "".join(f"{files[r].stat().st_size} {r}\n" for r in sorted(files))
                apk.writestr(zipfile.ZipInfo("assets/game/.index"), index.encode("utf-8"),
                             compress_type=zipfile.ZIP_STORED)
            for rel in rels:
                apk.write(files[rel], f"assets/game/{rel}", compress_type=zipfile.ZIP_STORED)
        run(args.zipalign, "-f", "-P", "16", "4", unaligned, aligned)
        sign(args, aligned, out)
        print(f"  {out.name}: {len(rels)} files, {out.stat().st_size / 1e6:.0f} MB", flush=True)
    shutil.rmtree(work, ignore_errors=True)
    stamp.write_text(h.hexdigest())
    print(summary)


if __name__ == "__main__":
    main()
