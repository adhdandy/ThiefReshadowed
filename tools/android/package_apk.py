#!/usr/bin/env python3
"""Packages the native library into a signed APK (run by cmake/AndroidApk.cmake).

aapt2 turns the manifest and resources into a base APK, javac and d8 the Java
sources (the activity) into classes.dex, the native libraries are stripped and added stored (uncompressed, so Android maps them straight
from the APK), zipalign aligns them to 16 KB pages and apksigner signs the
result with a debug key, made with keytool the first time.
"""

import argparse
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

DEBUG_KEY = ["--ks-key-alias", "androiddebugkey", "--ks-pass", "pass:android", "--key-pass", "pass:android"]


def run(*cmd):
    result = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"{Path(cmd[0]).name} failed:\n{result.stdout}{result.stderr}")


def sign(args, aligned, out):
    """Signs an aligned APK with the debug key (made the first time) and checks it."""
    if not args.keystore.exists():
        args.keystore.parent.mkdir(parents=True, exist_ok=True)
        print(f"Making a debug signing key: {args.keystore}")
        run(args.keytool, "-genkeypair", "-keystore", args.keystore, "-storetype", "PKCS12",
            "-storepass", "android", "-keypass", "android", "-alias", "androiddebugkey",
            "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000", "-dname", "CN=Android Debug,O=Android,C=US")
    run(args.java, "-jar", args.apksigner_jar, "sign", "--ks", args.keystore, *DEBUG_KEY,
        "--v4-signing-enabled", "false", "--out", out, aligned)
    run(args.java, "-jar", args.apksigner_jar, "verify", out)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--manifest", type=Path, required=True)
    p.add_argument("--res", type=Path, help="a resource folder (the icon)")
    p.add_argument("--android-jar", type=Path, required=True)
    p.add_argument("--min-sdk", required=True)
    p.add_argument("--target-sdk", required=True)
    p.add_argument("--lib", action="append", default=[], metavar="ABI=PATH", help="a native library to add")
    p.add_argument("--java-src", type=Path, help="a folder of Java sources to compile")
    p.add_argument("--javac", type=Path)
    p.add_argument("--d8-jar", type=Path)
    p.add_argument("--strip", type=Path, help="llvm-strip, to package the libraries without debug info")
    p.add_argument("--aapt2", type=Path, required=True)
    p.add_argument("--zipalign", type=Path, required=True)
    p.add_argument("--apksigner-jar", type=Path, required=True)
    p.add_argument("--java", type=Path, required=True)
    p.add_argument("--keytool", type=Path, required=True)
    p.add_argument("--keystore", type=Path, required=True)
    args = p.parse_args()

    work = args.out.with_suffix(".apk-work")
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    base, unaligned, aligned = work / "base.apk", work / "unaligned.apk", work / "aligned.apk"

    resources = []
    if args.res:
        resources = [work / "res.zip"]
        run(args.aapt2, "compile", "--dir", args.res, "-o", resources[0])
    run(args.aapt2, "link", "-o", base, "--manifest", args.manifest, "-I", args.android_jar,
        "--min-sdk-version", args.min_sdk, "--target-sdk-version", args.target_sdk, *resources)

    dex = None
    if args.java_src:
        classes = work / "classes"
        run(args.javac, "-encoding", "UTF-8", "-source", "17", "-target", "17", "-Xlint:-options", "-nowarn",
            "-classpath", args.android_jar, "-d", classes, *sorted(args.java_src.rglob("*.java")))
        run(args.java, "-cp", args.d8_jar, "com.android.tools.r8.D8", "--release", "--min-api", args.min_sdk,
            "--lib", args.android_jar, "--output", work, *sorted(classes.rglob("*.class")))
        dex = work / "classes.dex"

    shutil.copyfile(base, unaligned)
    with zipfile.ZipFile(unaligned, "a") as apk:
        if dex:
            apk.write(dex, "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
        for spec in args.lib:
            abi, _, path = spec.partition("=")
            path = Path(path)
            if args.strip:
                stripped = work / abi / path.name
                stripped.parent.mkdir(exist_ok=True)
                run(args.strip, "--strip-unneeded", "-o", stripped, path)
                path = stripped
            apk.write(path, f"lib/{abi}/{path.name}", compress_type=zipfile.ZIP_STORED)

    run(args.zipalign, "-f", "-P", "16", "4", unaligned, aligned)
    sign(args, aligned, args.out)
    shutil.rmtree(work)
    print(f"APK: {args.out} ({args.out.stat().st_size / 1e6:.1f} MB)")


if __name__ == "__main__":
    main()
