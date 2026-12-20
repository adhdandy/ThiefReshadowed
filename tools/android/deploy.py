#!/usr/bin/env python3
"""Installs the Android build on a device with adb, starts it and shows its report.

Installs build/android-arm64-release/ThiefReshadowed.apk together with the game data
split APKs beside it (ThiefReshadowed-data*.apk) in one `adb install-multiple`,
starts the app and prints its logcat output (tag ThiefReshadowed): the game's log
from its first 30 s and whether it is still running, or with a self-check
build its report.

adb comes from --adb, ANDROID_HOME / ANDROID_SDK_ROOT, PATH or build/toolchains,
or else the pinned SDK platform-tools below are downloaded once into
build/toolchains (SHA-1 checked against Google's SDK repository manifest;
Android Software Development Kit License Agreement,
https://developer.android.com/studio/terms).

The device needs USB (or wireless) debugging on, Android 8.0 or later and an
arm64-v8a CPU. The first install needs about 2.7 GB free on it.

Examples:
  python tools/android/deploy.py
  python tools/android/deploy.py --logcat          (keep following the log)
  python tools/android/deploy.py --clean           (uninstall first: also deletes the app's data)
  python tools/android/deploy.py --serial emulator-5554
  python tools/android/deploy.py --get-adb         (only find or fetch adb; prints its path)
"""

import argparse
import hashlib
import os
import platform
import shutil
import stat
import subprocess
import sys
import time
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LOG_TAG = "ThiefReshadowed"
ACTIVITY = "org.thiefreshadowed.GameActivity"
MIN_SDK = 26

# platform-tools r37.0.4, from https://dl.google.com/android/repository/repository2-3.xml.
PLATFORM_TOOLS = {
    "Windows": ("platform-tools_r37.0.4-win.zip", "1f41bf0a29e264e62226a9800c7e5b7c0f2b39e8"),
    "Darwin": ("platform-tools_r37.0.4-darwin.zip", "d3a7b6bec229a1f6d4a820ca5b22eefbafdeb08f"),
    "Linux": ("platform-tools_r37.0.4-linux.zip", "ea47cb02c83c6194957d618fe62c3d68bccd7f38"),
}
PLATFORM_TOOLS_DIR = "android-platform-tools-37.0.4"


def toolchains_dir():
    return Path(os.environ.get("T3R_TOOLCHAINS_DIR") or ROOT / "build" / "toolchains")


def download_adb():
    archive, sha1 = PLATFORM_TOOLS[platform.system()]
    dest = toolchains_dir() / PLATFORM_TOOLS_DIR
    url = f"https://dl.google.com/android/repository/{archive}"
    print(f"Downloading {archive} (adb, ~10 MB, once, into {dest.parent}) ...", flush=True)
    data = urllib.request.urlopen(url, timeout=60).read()
    if hashlib.sha1(data).hexdigest() != sha1:
        sys.exit(f"{archive} does not have the pinned SHA-1; not using it.")
    tmp = dest.parent / f"_unpack-{PLATFORM_TOOLS_DIR}"
    shutil.rmtree(tmp, ignore_errors=True)
    shutil.rmtree(dest, ignore_errors=True)
    tmp.mkdir(parents=True)
    zpath = tmp / archive
    zpath.write_bytes(data)
    with zipfile.ZipFile(zpath) as z:
        for info in z.infolist():
            out = z.extract(info, tmp)
            mode = info.external_attr >> 16  # zipfile drops the Unix permissions
            if mode & stat.S_IXUSR:
                os.chmod(out, os.stat(out).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    (tmp / "platform-tools").rename(dest)
    shutil.rmtree(tmp)
    (dest / ".t3r-complete").touch()
    return dest


def find_adb(given):
    exe = "adb.exe" if os.name == "nt" else "adb"
    if given:
        return Path(given)
    for var in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.environ.get(var) and (Path(os.environ[var]) / "platform-tools" / exe).exists():
            return Path(os.environ[var]) / "platform-tools" / exe
    if shutil.which("adb"):
        return Path(shutil.which("adb"))
    ours = toolchains_dir() / PLATFORM_TOOLS_DIR
    if not (ours / ".t3r-complete").exists():
        ours = download_adb()
    return ours / exe


def cache_value(build, key, default):
    cache = build / "CMakeCache.txt"
    if cache.exists():
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith(key + ":"):
                return line.split("=", 1)[1]
    return default


class Adb:
    def __init__(self, exe, serial=None):
        self.exe, self.serial = exe, serial

    def cmd(self, *args):
        return [str(self.exe), *(["-s", self.serial] if self.serial else []), *map(str, args)]

    def out(self, *args, check=True):
        r = subprocess.run(self.cmd(*args), capture_output=True, text=True, errors="replace")
        if check and r.returncode != 0:
            sys.exit(f"adb {' '.join(map(str, args))} failed:\n{r.stdout}{r.stderr}")
        return r.stdout + r.stderr

    def prop(self, name):
        return self.out("shell", "getprop", name).strip()


def pick_device(adb, serial):
    lines = adb.out("devices").splitlines()
    devices = [l.split("\t") for l in lines if "\t" in l]
    ready = [s for s, state in devices if state == "device"]
    for s, state in devices:
        if state == "unauthorized":
            print(f"{s}: unauthorized: accept the USB debugging prompt on the device.")
        elif state != "device":
            print(f"{s}: {state}")
    if serial:
        if serial not in ready:
            sys.exit(f"Device {serial} is not connected and ready.")
        return serial
    if not ready:
        sys.exit("No device: connect one with USB debugging on (or start an emulator), then run this again.")
    if len(ready) > 1:
        sys.exit(f"More than one device ({', '.join(ready)}): pick one with --serial.")
    return ready[0]


def show_report(adb, follow, package):
    if follow:
        print(f"Following the log (tag {LOG_TAG}); Ctrl+C stops.", flush=True)
        try:
            subprocess.call(adb.cmd("logcat", "-v", "brief", "-s", f"{LOG_TAG}:*"))
        except KeyboardInterrupt:
            pass
        return 0
    # The self-check's report ends with the game data check. The game has no
    # report: it is fine if it is still running after a while, without a
    # FATAL in its log.
    deadline, lines = time.time() + 30, []
    while time.time() < deadline:
        log = adb.out("logcat", "-d", "-v", "raw", "-s", f"{LOG_TAG}:*", check=False)
        lines = [l for l in log.splitlines() if l and not l.startswith("-----")]
        if any("game data" in l or "FATAL" in l for l in lines):
            break
        time.sleep(0.5)
    if any("game data" in l for l in lines):  # the self-check
        print("\n".join(lines))
        failed = any(l.startswith("FAIL") for l in lines)
        print("Result: " + ("FAILED (red screen)" if failed else "all passed (green screen)"))
        return 1 if failed else 0
    print("\n".join(lines[-20:]) if lines else "(nothing logged yet: try --logcat)")
    running = bool(adb.out("shell", "pidof", package, check=False).strip())
    failed = any("FATAL" in l for l in lines) or not running
    print("Result: " + ("the game stopped (see the log above; files/t3r.log on the device has all of it)"
                        if failed else "the game is running"))
    return 1 if failed else 0


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                epilog=__doc__.split("\n\n", 1)[1],
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--build-dir", type=Path, default=ROOT / "build" / "android-arm64-release")
    p.add_argument("--serial", help="the device to use, when more than one is connected (adb devices)")
    p.add_argument("--adb", help="the adb to use")
    p.add_argument("--clean", action="store_true",
                   help="uninstall first (needed when it was signed with another key; deletes the app's data)")
    p.add_argument("--no-launch", action="store_true", help="install only")
    p.add_argument("--logcat", action="store_true", help="after starting, follow the app's log until Ctrl+C")
    p.add_argument("--get-adb", action="store_true",
                   help="only find adb, downloading it if needed, and print its path (the launcher uses this)")
    args = p.parse_args()

    if args.get_adb:
        print(find_adb(args.adb))
        return

    build = args.build_dir.resolve()
    base = build / "ThiefReshadowed.apk"
    if not base.exists():
        sys.exit(f"{base} is missing: build it first (python build.py android-arm64).")
    data = sorted(build.glob("ThiefReshadowed-data*.apk"), key=lambda f: int(f.stem.rsplit("data", 1)[1]))
    if not data and cache_value(build, "T3R_ANDROID_GAME_DATA", "ON").upper() not in ("OFF", "0", "FALSE"):
        sys.exit(f"No ThiefReshadowed-data*.apk in {build}: the app needs them; build again.")
    package = cache_value(build, "T3R_APPLICATION_ID", "org.thiefreshadowed")

    adb = Adb(find_adb(args.adb))
    adb.out("start-server")
    adb.serial = pick_device(adb, args.serial)
    sdk = int(adb.prop("ro.build.version.sdk") or 0)
    abis = adb.prop("ro.product.cpu.abilist").split(",")
    model = adb.prop("ro.product.model")
    print(f"Device {adb.serial}: {model}, Android API {sdk}, {', '.join(abis)}")
    if sdk < MIN_SDK:
        sys.exit(f"The app needs Android 8.0 (API {MIN_SDK}) or later.")
    if "arm64-v8a" not in abis:
        sys.exit("The app is built for arm64-v8a, which this device does not run.")

    if args.clean:
        print(f"Uninstalling {package} ...")
        adb.out("uninstall", package, check=False)
    size = sum(f.stat().st_size for f in [base, *data])
    print(f"Installing {len(data) + 1} APKs ({size / 1e9:.2f} GB) ...", flush=True)
    t = time.time()
    r = subprocess.run(adb.cmd("install-multiple", "-r", base, *data), capture_output=True, text=True, errors="replace")
    result = (r.stdout + r.stderr).strip()
    if r.returncode != 0 or "Success" not in result:
        hint = ""
        if "UPDATE_INCOMPATIBLE" in result:
            hint = "\nThe installed app was signed with another key: run again with --clean (deletes its data)."
        elif "INSUFFICIENT_STORAGE" in result:
            hint = "\nNot enough free space on the device."
        sys.exit(f"Install failed:\n{result}{hint}")
    print(f"Installed in {time.time() - t:.0f} s.")

    if args.no_launch:
        return 0
    adb.out("logcat", "-c", check=False)
    adb.out("shell", "am", "force-stop", package, check=False)
    adb.out("shell", "am", "start", "-W", "-n", f"{package}/{ACTIVITY}")
    print(f"Started {package}.")
    return show_report(adb, args.logcat, package)


if __name__ == "__main__":
    sys.exit(main())
