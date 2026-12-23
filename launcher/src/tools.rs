//! Step 3a: the tools build.py needs. Each is taken from the machine when a
//! good enough one is there, otherwise downloaded (pinned version, SHA-256
//! checked) into <source>/build/toolchains/launcher, next to the toolchains
//! CMake fetches itself (Zig, the Android NDK and SDK pieces, MoltenVK).

use crate::platforms::Platform;
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::ffi::OsString;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};

pub type Log<'a> = &'a dyn Fn(&str);

struct Pinned {
    /// A .zip (or .nupkg), or a .tar.gz.
    url: &'static str,
    sha256: &'static str,
    /// Top folders of a .tar.gz left out when it is unpacked.
    strip: u32,
}

// Python is python.org's own build on Windows, as the NuGet package (a plain
// zip with pip), and elsewhere python-build-standalone's, which runs from any
// folder. CMake's for macOS is an app: CMake.app/Contents/bin/cmake inside the
// archive's top folder.
#[cfg(windows)]
mod pinned {
    use super::Pinned;
    pub const PYTHON: Pinned = Pinned {
        url: "https://api.nuget.org/v3-flatcontainer/python/3.14.11/python.3.14.11.nupkg",
        sha256: "8a4fa1ea5416120d30b6488ac4757cd0ccca3f132e3b7da22d696ccad30090ae",
        strip: 0,
    };
    pub const CMAKE: Pinned = Pinned {
        url: "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip",
        sha256: "bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c",
        strip: 0,
    };
    pub const NINJA: Pinned = Pinned {
        url: "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
        sha256: "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65",
        strip: 0,
    };
}
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mod pinned {
    use super::Pinned;
    pub const PYTHON: Pinned = Pinned {
        url: "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.14.11%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz",
        sha256: "af8720bd1e0d71d84f3da6cbf0d8ac93fc1bc381e868f173c880a3f134bd0b19",
        strip: 1,
    };
    pub const CMAKE: Pinned = Pinned {
        url: "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-linux-x86_64.tar.gz",
        sha256: "83b71181fb62b4fe8f26067a9321448572e7a43bd04ff6c7f54a24c33698f16d",
        strip: 1,
    };
    pub const NINJA: Pinned = Pinned {
        url: "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux.zip",
        sha256: "5749cbc4e668273514150a80e387a957f933c6ed3f5f11e03fb30955e2bbead6",
        strip: 0,
    };
}
#[cfg(all(target_os = "linux", target_arch = "aarch64"))]
mod pinned {
    use super::Pinned;
    pub const PYTHON: Pinned = Pinned {
        url: "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.14.11%2B20261215-aarch64-unknown-linux-gnu-install_only_stripped.tar.gz",
        sha256: "0d5e1d3b73331d78d11d2d8653f20fb6efb1ac2fac62845cd7fdd87dc2da2758",
        strip: 1,
    };
    pub const CMAKE: Pinned = Pinned {
        url: "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-linux-aarch64.tar.gz",
        sha256: "3bec208f11ed96c173032eeaf97937c54dd246acefee22acd7794a6b4e70d536",
        strip: 1,
    };
    pub const NINJA: Pinned = Pinned {
        url: "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux-aarch64.zip",
        sha256: "fd2cacc8050a7f12a16a2e48f9e06fca5c14fc4c2bee2babb67b58be17a607fc",
        strip: 0,
    };
}
#[cfg(all(target_os = "macos", target_arch = "aarch64"))]
mod pinned {
    use super::Pinned;
    pub const PYTHON: Pinned = Pinned {
        url: "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.14.11%2B20261215-aarch64-apple-darwin-install_only_stripped.tar.gz",
        sha256: "31560ea435133f1f81691492e56a84471e618ce242a835eb87e24c79c57c993c",
        strip: 1,
    };
    pub const CMAKE: Pinned = Pinned {
        url: "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-macos-universal.tar.gz",
        sha256: "e1fb288543e4eb2a410e385ecebc64323bda51f0205782f2b094ccd5d572ca2d",
        strip: 3,
    };
    pub const NINJA: Pinned = Pinned {
        url: "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip",
        sha256: "c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b",
        strip: 0,
    };
}
use pinned::{CMAKE, NINJA, PYTHON};

const JDK: Pinned = Pinned {
    url: "https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/OpenJDK21U-jdk_x64_windows_hotspot_21.0.13.1_2.zip",
    sha256: "bbebea1469996b276683c9299c227b294f85c847039c82633218186a4ad4fbf2",
    strip: 0,
};
/// The recompiler's disassembler (tools/recomp/thiefreshadowed.py).
const CAPSTONE: &str = "capstone==5.0.7";
const MIN_PYTHON: (u32, u32) = (3, 11);
/// CMakePresets.json is version 6.
const MIN_CMAKE: (u32, u32) = (3, 25);
const MIN_JAVA: u32 = 17;
pub const VS_BOOTSTRAPPER: &str = "https://aka.ms/vs/18/stable/vs_BuildTools.exe";
/// What build.py's Visual Studio builds need: the C++ tools and clang-cl.
const VS_COMPONENTS: &[&str] = &[
    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
    "Microsoft.VisualStudio.Component.VC.Llvm.Clang",
];

const EXE: &str = if cfg!(windows) { ".exe" } else { "" };

pub fn toolchain_dir(source: &Path) -> PathBuf {
    source.join("build").join("toolchains").join("launcher")
}

/// An AppImage sets variables for its own libraries (GTK's modules, the data
/// folders) that the programs the launcher starts must not inherit.
pub fn own_environment(cmd: &mut Command) -> &mut Command {
    #[cfg(target_os = "linux")]
    if let Some(app) = std::env::var_os("APPDIR").filter(|a| !a.is_empty()) {
        // PATH stays: BuildEnv may have set the command's, and the launcher is
        // all that is in the package's folder there.
        for (key, value) in std::env::vars_os().filter(|(k, _)| k != "PATH") {
            match outside(&value, Path::new(&app)) {
                Some(kept) if kept.is_empty() => cmd.env_remove(key),
                Some(kept) => cmd.env(key, kept),
                None => continue,
            };
        }
        for key in ["APPDIR", "APPIMAGE", "ARGV0", "OWD", "GDK_BACKEND", "GTK_THEME"] {
            cmd.env_remove(key);
        }
    }
    cmd
}

/// A variable's ':'-separated value without the folders in `app`; None if it
/// names none there.
#[cfg(any(target_os = "linux", test))]
fn outside(value: &std::ffi::OsStr, app: &Path) -> Option<OsString> {
    let text = value.to_str()?;
    let kept: Vec<&str> = text.split(':').filter(|p| !Path::new(p).starts_with(app)).collect();
    (kept.len() != text.split(':').count()).then(|| kept.join(":").into())
}

/// Console programs started from the (windowless) launcher get no window, and
/// none of its package's variables.
pub fn hide_window(cmd: &mut Command) -> &mut Command {
    own_environment(cmd);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
    }
    cmd
}

/// Runs a program and returns stdout + stderr, or None if it did not start or failed.
fn output(program: &Path, args: &[&str]) -> Option<String> {
    let out = hide_window(Command::new(program).args(args)).output().ok()?;
    if !out.status.success() {
        return None;
    }
    let mut s = String::from_utf8_lossy(&out.stdout).into_owned();
    s.push_str(&String::from_utf8_lossy(&out.stderr));
    Some(s)
}

pub fn which(name: &str) -> Option<PathBuf> {
    let path = std::env::var_os("PATH")?;
    for dir in std::env::split_paths(&path) {
        let p = dir.join(format!("{name}{EXE}"));
        // Skip the Microsoft Store's python.exe stubs, and macOS's, which ask
        // to install the developer tools.
        let stub = p.to_string_lossy().contains("WindowsApps") || (cfg!(target_os = "macos") && dir == Path::new("/usr/bin"));
        if p.is_file() && !stub {
            return Some(p);
        }
    }
    None
}

fn numbers(s: &str) -> Vec<u32> {
    s.split(|c: char| !c.is_ascii_digit()).filter(|t| !t.is_empty()).filter_map(|t| t.parse().ok()).collect()
}

fn version_after(text: &str, marker: &str) -> Vec<u32> {
    text.find(marker).map(|i| numbers(text[i + marker.len()..].lines().next().unwrap_or(""))).unwrap_or_default()
}

fn at_least(v: &[u32], min: (u32, u32)) -> bool {
    v.len() >= 2 && (v[0], v[1]) >= min
}

#[derive(Serialize, Clone)]
pub struct ToolStatus {
    pub id: &'static str,
    pub name: &'static str,
    /// "ok" (found), "fetch" (downloaded during the build) or "install" (needs
    /// the Install button: Visual Studio, Apple's Command Line Tools).
    pub state: &'static str,
    pub detail: String,
}

// --- Python -------------------------------------------------------------------

fn python_version(py: &Path) -> Option<Vec<u32>> {
    // Debian and Ubuntu leave ensurepip, which a venv needs, out of python3.
    let out = output(py, &["-c", "import ensurepip, sys, venv; print('%d.%d.%d' % sys.version_info[:3])"])?;
    Some(numbers(out.trim()))
}

fn venv_python(root: &Path) -> PathBuf {
    if cfg!(windows) { root.join("venv").join("Scripts").join("python.exe") } else { root.join("venv").join("bin").join("python") }
}

fn downloaded_python(root: &Path) -> PathBuf {
    let dir = root.join("python");
    if cfg!(windows) { dir.join("tools").join("python.exe") } else { dir.join("bin").join("python3") }
}

fn base_python(root: &Path) -> Option<(PathBuf, String)> {
    let mut candidates = vec![downloaded_python(root)];
    candidates.extend(["python3", "python"].iter().filter_map(|n| which(n)));
    for py in candidates {
        if let Some(v) = python_version(&py) {
            if at_least(&v, MIN_PYTHON) {
                return Some((py, v.iter().map(|n| n.to_string()).collect::<Vec<_>>().join(".")));
            }
        }
    }
    None
}

fn venv_ready(root: &Path) -> bool {
    let py = venv_python(root);
    py.is_file() && output(&py, &["-c", "import capstone"]).is_some()
}

fn python_status(root: &Path) -> ToolStatus {
    let (state, detail) = if venv_ready(root) {
        ("ok", format!("venv with capstone: {}", root.join("venv").display()))
    } else if let Some((py, v)) = base_python(root) {
        ("fetch", format!("Python {v} ({}); a venv with capstone will be made", py.display()))
    } else {
        ("fetch", "Python 3.11+ not found; Python 3.14 will be downloaded".into())
    };
    ToolStatus { id: "python", name: "Python + capstone", state, detail }
}

fn provision_python(root: &Path, log: Log, cancel: &AtomicBool) -> Result<PathBuf, String> {
    if venv_ready(root) {
        return Ok(venv_python(root));
    }
    let base = match base_python(root) {
        Some((py, v)) => {
            log(&format!("Using Python {v}: {}", py.display()));
            py
        }
        None => {
            fetch(&PYTHON, &root.join("python"), log, cancel)?;
            downloaded_python(root)
        }
    };
    log("Creating the build's Python venv");
    run_logged(Command::new(&base).args(["-m", "venv", "--clear"]).arg(root.join("venv")), log)?;
    log(&format!("Installing {CAPSTONE}"));
    run_logged(
        Command::new(venv_python(root)).args(["-m", "pip", "install", "--disable-pip-version-check", CAPSTONE]),
        log,
    )?;
    Ok(venv_python(root))
}

/// Python with capstone (the venv the build uses), fetched if needed: enough for
/// the tools/ scripts, without the rest of a platform's build tools.
pub fn python(source: &Path, log: Log, cancel: &AtomicBool) -> Result<BuildEnv, String> {
    let root = toolchain_dir(source);
    std::fs::create_dir_all(&root).map_err(|e| format!("{}: {e}", root.display()))?;
    let python = provision_python(&root, log, cancel)?;
    Ok(BuildEnv {
        path_prepend: vec![python.parent().unwrap().to_path_buf()],
        vars: vec![
            ("VIRTUAL_ENV".into(), root.join("venv").into_os_string()),
            ("PYTHONUNBUFFERED".into(), "1".into()),
        ],
        python,
    })
}

// --- CMake and Ninja ---------------------------------------------------------------

fn find_in(dir: &Path, name: &str) -> Option<PathBuf> {
    // A downloaded zip's single top folder, or the folder itself.
    let direct = dir.join(name);
    if direct.is_file() {
        return Some(direct);
    }
    std::fs::read_dir(dir).ok()?.flatten().map(|e| e.path().join(name)).find(|p| p.is_file())
}

fn cmake(root: &Path) -> Option<(PathBuf, Vec<u32>)> {
    let mut c: Vec<PathBuf> = which("cmake").into_iter().collect();
    c.extend(find_in(&root.join("cmake"), &format!("bin/cmake{EXE}")));
    c.into_iter().find_map(|p| {
        let v = version_after(&output(&p, &["--version"])?, "cmake version ");
        at_least(&v, MIN_CMAKE).then_some((p, v))
    })
}

fn ninja(root: &Path) -> Option<PathBuf> {
    let mut c: Vec<PathBuf> = which("ninja").into_iter().collect();
    c.push(root.join("ninja").join(format!("ninja{EXE}")));
    c.into_iter().find(|p| output(p, &["--version"]).is_some())
}

fn simple_status(id: &'static str, name: &'static str, found: Option<String>, what: &str) -> ToolStatus {
    match found {
        Some(d) => ToolStatus { id, name, state: "ok", detail: d },
        None => ToolStatus { id, name, state: "fetch", detail: format!("not found; {what} will be downloaded") },
    }
}

// --- Visual Studio -------------------------------------------------------------------

/// Visual Studio's installer can be on another drive than Windows, so look
/// beside the standard Program Files folders on every fixed drive too.
fn vswhere() -> Option<PathBuf> {
    let rel = Path::new(r"Microsoft Visual Studio\Installer\vswhere.exe");
    let mut roots: Vec<PathBuf> = ["ProgramFiles(x86)", "ProgramFiles"]
        .into_iter()
        .filter_map(std::env::var_os)
        .map(PathBuf::from)
        .collect();
    #[cfg(windows)]
    for drive in fixed_drives() {
        roots.push(drive.join(r"Program Files (x86)"));
        roots.push(drive.join("Program Files"));
    }
    roots.into_iter().map(|r| r.join(rel)).find(|p| p.is_file())
}

#[cfg(windows)]
fn fixed_drives() -> Vec<PathBuf> {
    use std::os::windows::ffi::OsStringExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn GetLogicalDriveStringsW(nBufferLength: u32, lpBuffer: *mut u16) -> u32;
        fn GetDriveTypeW(lpRootPathName: *const u16) -> u32;
    }
    const DRIVE_FIXED: u32 = 3;
    let mut buf = vec![0u16; 256];
    let len = unsafe { GetLogicalDriveStringsW(buf.len() as u32, buf.as_mut_ptr()) };
    if len == 0 || len as usize >= buf.len() {
        return Vec::new();
    }
    buf[..len as usize]
        .split(|c| *c == 0)
        .filter(|s| !s.is_empty() && unsafe { GetDriveTypeW(s.as_ptr()) } == DRIVE_FIXED)
        .map(|s| PathBuf::from(OsString::from_wide(s)))
        .collect()
}

fn visual_studio_with(components: &[&str]) -> Option<String> {
    if !cfg!(windows) {
        return None;
    }
    let mut args = vec!["-latest", "-prerelease", "-products", "*", "-property", "installationPath", "-requires"];
    args.extend(components);
    let out = output(&vswhere()?, &args)?;
    let path = out.lines().next()?.trim().to_string();
    (!path.is_empty()).then_some(path)
}

pub fn visual_studio() -> Option<String> {
    visual_studio_with(VS_COMPONENTS)
}

/// Adds the components to an existing Visual Studio installation when there
/// is one (Windows asks for elevation), otherwise downloads Microsoft's Build
/// Tools bootstrapper and installs it. Waits until it is done.
pub fn install_visual_studio(source: &Path, log: Log, cancel: &AtomicBool) -> Result<(), String> {
    let root = toolchain_dir(source);
    if let Some(vs) = visual_studio_with(&VS_COMPONENTS[..1]) {
        let setup = vswhere()
            .and_then(|v| v.parent().map(|d| d.join("setup.exe")))
            .filter(|p| p.is_file());
        if let Some(setup) = setup {
            log(&format!("Adding the C++ and clang-cl components to Visual Studio at {vs}"));
            let temp = root.join("vs-temp");
            std::fs::create_dir_all(&temp).map_err(|e| format!("{}: {e}", temp.display()))?;
            let mut cmd = Command::new(&setup);
            cmd.args(["modify", "--installPath", &vs, "--quiet", "--norestart"]);
            for c in VS_COMPONENTS {
                cmd.args(["--add", c]);
            }
            cmd.args(["--path", &format!("cache={}", root.join("vs-cache").display())]);
            cmd.env("TEMP", &temp).env("TMP", &temp);
            let status = cmd.status().map_err(|e| format!("Could not start the Visual Studio installer: {e}"))?;
            // 3010: installed, restart recommended.
            match status.code() {
                Some(0) | Some(3010) => {
                    return match visual_studio() {
                        Some(_) => Ok(()),
                        None => Err("The Visual Studio installer finished, but clang-cl was not found.".into()),
                    };
                }
                c => return Err(format!("The Visual Studio installer exited with {c:?}")),
            }
        }
    }
    let exe = root.join("vs_BuildTools.exe");
    download(VS_BOOTSTRAPPER, None, &exe, log, cancel)?;
    log("Starting the Visual Studio Build Tools installer (Windows will ask for permission)");
    let mut cmd = Command::new(&exe);
    cmd.args(["--passive", "--wait", "--norestart", "--add", "Microsoft.VisualStudio.Workload.VCTools", "--includeRecommended"]);
    for c in VS_COMPONENTS {
        cmd.args(["--add", c]);
    }
    let status = cmd.status().map_err(|e| format!("Could not start the installer: {e}"))?;
    // 3010: installed, restart recommended.
    match status.code() {
        Some(0) | Some(3010) => Ok(()),
        c => Err(format!("The Visual Studio installer exited with {c:?}")),
    }
}

// --- Apple's compiler ------------------------------------------------------------------

/// The developer folder with a clang: Xcode's or the Command Line Tools'.
/// Asks xcode-select, as running /usr/bin/clang without them opens a dialog.
pub fn apple_tools() -> Option<String> {
    if !cfg!(target_os = "macos") {
        return None;
    }
    let dir = output(Path::new("/usr/bin/xcode-select"), &["-p"])?.lines().next()?.trim().to_string();
    ["usr/bin/clang", "Toolchains/XcodeDefault.xctoolchain/usr/bin/clang"]
        .iter()
        .any(|c| Path::new(&dir).join(c).is_file())
        .then_some(dir)
}

/// Opens Apple's installer for the Command Line Tools and waits until they
/// are there (Cancel stops waiting: closing that window is not reported).
pub fn install_apple_tools(log: Log, cancel: &AtomicBool) -> Result<(), String> {
    Command::new("/usr/bin/xcode-select")
        .arg("--install")
        .status()
        .map_err(|e| format!("Could not start xcode-select: {e}"))?;
    log("Follow the window macOS has opened (\"Install\"); this goes on when it is done.");
    while apple_tools().is_none() {
        if cancel.load(Ordering::Relaxed) {
            return Err("Cancelled".into());
        }
        std::thread::sleep(std::time::Duration::from_secs(2));
    }
    Ok(())
}

/// Xcode's developer folder, with the iOS SDK: the selected one, else an Xcode
/// in /Applications (the build is given it as DEVELOPER_DIR, so xcode-select
/// may stay on the Command Line Tools).
pub fn xcode() -> Option<PathBuf> {
    if !cfg!(target_os = "macos") {
        return None;
    }
    let has_sdk = |dir: &Path| dir.join("Platforms/iPhoneOS.platform/Developer/SDKs").is_dir();
    let selected = output(Path::new("/usr/bin/xcode-select"), &["-p"]).map(|s| PathBuf::from(s.trim()));
    let mut apps: Vec<PathBuf> = std::fs::read_dir("/Applications")
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.file_name().is_some_and(|n| n.to_string_lossy().starts_with("Xcode")) && p.extension().is_some_and(|x| x == "app"))
        .map(|p| p.join("Contents/Developer"))
        .collect();
    apps.sort();
    selected.into_iter().chain(apps).find(|d| has_sdk(d))
}

/// Opens Xcode in the App Store and waits until it is installed with its
/// iOS SDK (Cancel stops waiting).
pub fn install_xcode(log: Log, cancel: &AtomicBool) -> Result<(), String> {
    Command::new("/usr/bin/open")
        .arg("macappstore://apps.apple.com/app/id497799835")
        .status()
        .map_err(|e| format!("Could not open the App Store: {e}"))?;
    log("Install Xcode from the App Store window (it is large), then open it once to finish its setup \
         (with iOS ticked under Components); this goes on when it is done.");
    while xcode().is_none() {
        if cancel.load(Ordering::Relaxed) {
            return Err("Cancelled".into());
        }
        std::thread::sleep(std::time::Duration::from_secs(5));
    }
    Ok(())
}

// --- Java (Android packaging) ----------------------------------------------------------

fn java_major(java: &Path) -> Option<u32> {
    let out = output(java, &["-version"])?;
    let v = version_after(&out, "version \"");
    match v.as_slice() {
        [1, m, ..] => Some(*m), // 1.8.0_x
        [m, ..] => Some(*m),
        _ => None,
    }
}

fn downloaded_jdk(root: &Path) -> Option<PathBuf> {
    find_in(&root.join("jdk"), &format!("bin/java{EXE}")).and_then(|j| Some(j.parent()?.parent()?.to_path_buf()))
}

/// JAVA_HOME of a JDK 17+, and its version.
fn jdk(root: &Path) -> Option<(PathBuf, u32)> {
    let mut homes: Vec<PathBuf> = std::env::var_os("JAVA_HOME").map(PathBuf::from).into_iter().collect();
    if let Some(j) = which("java") {
        // ...\bin\java.exe -> its home (javapath shims resolve to no keytool; skipped below)
        if let Some(h) = j.parent().and_then(|b| b.parent()) {
            homes.push(h.to_path_buf());
        }
    }
    homes.extend(downloaded_jdk(root));
    homes.into_iter().find_map(|h| {
        let keytool = h.join("bin").join(format!("keytool{EXE}"));
        let m = java_major(&h.join("bin").join(format!("java{EXE}")))?;
        (m >= MIN_JAVA && keytool.is_file()).then_some((h, m))
    })
}

// --- All of them ---------------------------------------------------------------------------

pub fn survey(source: &Path, p: &Platform) -> Vec<ToolStatus> {
    let root = toolchain_dir(source);
    let mut out = vec![python_status(&root)];
    out.push(simple_status("cmake", "CMake", cmake(&root).map(|(p, v)| format!("{} ({})", join(&v), p.display())), "CMake 4.5.1"));
    out.push(simple_status("ninja", "Ninja", ninja(&root).map(|p| p.display().to_string()), "Ninja 1.13.2"));
    if p.needs_vs {
        out.push(match visual_studio() {
            Some(vs) => ToolStatus { id: "vs", name: "Visual Studio C++ + clang-cl", state: "ok", detail: vs },
            None => ToolStatus {
                id: "vs",
                name: "Visual Studio C++ + clang-cl",
                state: "install",
                detail: "Not found: install the Build Tools (C++ tools and \"C++ Clang tools for Windows\")".into(),
            },
        });
    }
    if p.needs_xcode {
        out.push(match xcode() {
            Some(dir) => ToolStatus { id: "xcode", name: "Xcode with the iOS SDK", state: "ok", detail: dir.display().to_string() },
            None => ToolStatus {
                id: "xcode",
                name: "Xcode with the iOS SDK",
                state: "install",
                detail: "Not found: install Xcode (the Command Line Tools have no iOS SDK)".into(),
            },
        });
    }
    if p.needs_clt || p.needs_xcode {
        out.push(ToolStatus {
            id: "cmake-fetched",
            name: "MoltenVK",
            state: "ok",
            detail: "downloaded by CMake into build/toolchains on the first build".into(),
        });
    }
    if p.needs_clt {
        out.push(match apple_tools() {
            Some(dir) => ToolStatus { id: "clt", name: "Apple's compiler", state: "ok", detail: dir },
            None => ToolStatus {
                id: "clt",
                name: "Apple's compiler",
                state: "install",
                detail: "Not found: install Apple's Command Line Tools".into(),
            },
        });
    }
    if p.needs_java {
        out.push(simple_status("java", "Java 17+ (JDK)", jdk(&root).map(|(h, m)| format!("Java {m} ({})", h.display())), "Temurin JDK 21"));
    }
    if p.id.starts_with("zig-") || p.needs_java {
        out.push(ToolStatus {
            id: "cmake-fetched",
            name: if p.mobile { "Android NDK + SDK pieces" } else { "Zig" },
            state: "ok",
            detail: "downloaded by CMake into build/toolchains on the first build".into(),
        });
    }
    out
}

fn join(v: &[u32]) -> String {
    v.iter().map(|n| n.to_string()).collect::<Vec<_>>().join(".")
}

/// The environment the build runs in.
pub struct BuildEnv {
    pub python: PathBuf,
    pub path_prepend: Vec<PathBuf>,
    pub vars: Vec<(String, OsString)>,
}

impl BuildEnv {
    pub fn apply(&self, cmd: &mut Command) {
        let old = std::env::var_os("PATH").unwrap_or_default();
        let mut paths = self.path_prepend.clone();
        paths.extend(std::env::split_paths(&old));
        if let Ok(p) = std::env::join_paths(paths) {
            cmd.env("PATH", p);
        }
        for (k, v) in &self.vars {
            cmd.env(k, v);
        }
    }
}

pub fn provision(source: &Path, p: &Platform, log: Log, cancel: &AtomicBool) -> Result<BuildEnv, String> {
    let root = toolchain_dir(source);
    std::fs::create_dir_all(&root).map_err(|e| format!("{}: {e}", root.display()))?;
    let python = provision_python(&root, log, cancel)?;
    let mut env = BuildEnv { python: python.clone(), path_prepend: vec![], vars: vec![] };
    let venv = root.join("venv");
    env.path_prepend.push(python.parent().unwrap().to_path_buf());
    env.vars.push(("VIRTUAL_ENV".into(), venv.into_os_string()));
    env.vars.push(("PYTHONUNBUFFERED".into(), "1".into()));

    let cm = match cmake(&root) {
        Some((c, _)) => c,
        None => {
            fetch(&CMAKE, &root.join("cmake"), log, cancel)?;
            cmake(&root).map(|(c, _)| c).ok_or("The downloaded CMake does not run")?
        }
    };
    env.path_prepend.push(cm.parent().unwrap().to_path_buf());

    let nj = match ninja(&root) {
        Some(n) => n,
        None => {
            fetch(&NINJA, &root.join("ninja"), log, cancel)?;
            ninja(&root).ok_or("The downloaded Ninja does not run")?
        }
    };
    env.path_prepend.push(nj.parent().unwrap().to_path_buf());

    if p.needs_vs && visual_studio().is_none() {
        return Err("Visual Studio with the C++ tools and clang-cl is needed: use \"Install\" next to it.".into());
    }
    if p.needs_clt && apple_tools().is_none() {
        return Err("Apple's Command Line Tools are needed: use \"Install\" next to them.".into());
    }
    if p.needs_xcode {
        let dir = xcode().ok_or("Xcode with the iOS SDK is needed: use \"Install\" next to it.")?;
        env.vars.push(("DEVELOPER_DIR".into(), dir.into_os_string()));
    }
    if p.needs_java {
        let home = match jdk(&root) {
            Some((h, _)) => h,
            None if cfg!(windows) => {
                fetch(&JDK, &root.join("jdk"), log, cancel)?;
                downloaded_jdk(&root).ok_or("The downloaded JDK has no bin/java")?
            }
            None => return Err("Java 17 or later (a JDK) was not found: install it and try again.".into()),
        };
        env.path_prepend.push(home.join("bin"));
        env.vars.push(("JAVA_HOME".into(), home.into_os_string()));
    }
    Ok(env)
}

// --- Downloads -------------------------------------------------------------------------

fn download(url: &str, sha256: Option<&str>, dest: &Path, log: Log, cancel: &AtomicBool) -> Result<(), String> {
    log(&format!("Downloading {url}"));
    let resp = ureq::get(url).call().map_err(|e| format!("Download failed: {url}: {e}"))?;
    let total: u64 = resp.header("Content-Length").and_then(|s| s.parse().ok()).unwrap_or(0);
    let tmp = dest.with_extension("part");
    if let Some(d) = dest.parent() {
        std::fs::create_dir_all(d).map_err(|e| e.to_string())?;
    }
    let mut file = std::fs::File::create(&tmp).map_err(|e| format!("{}: {e}", tmp.display()))?;
    let mut reader = resp.into_reader();
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 1 << 16];
    let (mut got, mut shown) = (0u64, 0u64);
    loop {
        if cancel.load(Ordering::Relaxed) {
            drop(file);
            let _ = std::fs::remove_file(&tmp);
            return Err("Cancelled".into());
        }
        let n = reader.read(&mut buf).map_err(|e| format!("Download failed: {url}: {e}"))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
        file.write_all(&buf[..n]).map_err(|e| e.to_string())?;
        got += n as u64;
        if total > 0 && got * 10 / total > shown {
            shown = got * 10 / total;
            log(&format!("  {}% of {:.1} MB", shown * 10, total as f64 / 1e6));
        }
    }
    drop(file);
    let hash: String = hasher.finalize().iter().map(|b| format!("{b:02x}")).collect();
    if let Some(want) = sha256 {
        if hash != want {
            let _ = std::fs::remove_file(&tmp);
            return Err(format!("{url}: SHA-256 {hash} does not match the pinned {want}"));
        }
    }
    std::fs::rename(&tmp, dest).map_err(|e| e.to_string())
}

fn fetch(pin: &Pinned, dir: &Path, log: Log, cancel: &AtomicBool) -> Result<(), String> {
    let archive = dir.with_extension("download");
    download(pin.url, Some(pin.sha256), &archive, log, cancel)?;
    log(&format!("Unpacking into {}", dir.display()));
    let _ = std::fs::remove_dir_all(dir);
    if pin.url.ends_with(".tar.gz") {
        std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        let mut tar = Command::new("tar");
        tar.arg("-xzf").arg(&archive).arg("-C").arg(dir).arg(format!("--strip-components={}", pin.strip));
        run_logged(&mut tar, log)?;
    } else {
        let f = std::fs::File::open(&archive).map_err(|e| e.to_string())?;
        let mut zip = zip::ZipArchive::new(f).map_err(|e| format!("{}: {e}", archive.display()))?;
        zip.extract(dir).map_err(|e| format!("Unpacking {} failed: {e}", archive.display()))?;
    }
    let _ = std::fs::remove_file(&archive);
    Ok(())
}

/// Runs a setup command to completion, its output to the log.
fn run_logged(cmd: &mut Command, log: Log) -> Result<(), String> {
    let out = hide_window(cmd).output().map_err(|e| format!("{cmd:?}: {e}"))?;
    for line in String::from_utf8_lossy(&out.stdout).lines().chain(String::from_utf8_lossy(&out.stderr).lines()) {
        log(line);
    }
    if out.status.success() { Ok(()) } else { Err(format!("Failed: {cmd:?}")) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn versions() {
        assert_eq!(version_after("cmake version 4.5.1\n", "cmake version "), vec![4, 5, 1]);
        assert_eq!(version_after("openjdk version \"21.0.13\" 2026", "version \""), vec![21, 0, 13, 2026]);
        assert!(at_least(&[3, 25, 0], MIN_CMAKE) && !at_least(&[3, 24, 9], MIN_CMAKE));
    }

    #[test]
    fn appimage_folders() {
        let app = Path::new("/tmp/.mount_x");
        let of = |v: &str| outside(std::ffi::OsStr::new(v), app).map(|s| s.into_string().unwrap());
        assert_eq!(of("/tmp/.mount_x/usr/bin:/usr/bin:/bin").as_deref(), Some("/usr/bin:/bin"));
        assert_eq!(of("/tmp/.mount_x/usr/lib/gtk").as_deref(), Some(""));
        assert_eq!(of("/usr/bin:/bin"), None);
    }

    /// Downloads, unpacks and runs the pinned tools: `cargo test -- --ignored`.
    #[test]
    #[ignore]
    fn fetch_pinned() {
        let dir = std::env::temp_dir().join(format!("t3r-launcher-test-{}", std::process::id()));
        let cancel = AtomicBool::new(false);
        let log = |l: &str| println!("{l}");
        fetch(&NINJA, &dir.join("ninja"), &log, &cancel).unwrap();
        fetch(&CMAKE, &dir.join("cmake"), &log, &cancel).unwrap();
        fetch(&PYTHON, &dir.join("python"), &log, &cancel).unwrap();
        assert!(output(&dir.join("ninja").join(format!("ninja{EXE}")), &["--version"]).is_some());
        assert!(output(&find_in(&dir.join("cmake"), &format!("bin/cmake{EXE}")).unwrap(), &["--version"]).is_some());
        assert!(python_version(&downloaded_python(&dir)).is_some());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
