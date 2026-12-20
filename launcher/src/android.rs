//! Android devices for the Deploy button: adb found as tools/android/deploy.py
//! finds it (ANDROID_HOME / ANDROID_SDK_ROOT, PATH, or the platform-tools it
//! downloads into build/toolchains), and `adb devices -l` read.

use crate::tools::{hide_window, which};
use serde::Serialize;
use std::path::{Path, PathBuf};
use std::process::Command;

const EXE: &str = if cfg!(windows) { "adb.exe" } else { "adb" };

pub fn find_adb(source: Option<&Path>) -> Option<PathBuf> {
    for var in ["ANDROID_HOME", "ANDROID_SDK_ROOT"] {
        if let Some(home) = std::env::var_os(var) {
            let adb = PathBuf::from(home).join("platform-tools").join(EXE);
            if adb.is_file() {
                return Some(adb);
            }
        }
    }
    if let Some(adb) = which("adb") {
        return Some(adb);
    }
    // deploy.py's download: <toolchains>/android-platform-tools-<version>/, complete
    // once it has its .t3r-complete marker.
    let toolchains = std::env::var_os("T3R_TOOLCHAINS_DIR")
        .map(PathBuf::from)
        .or_else(|| source.map(|s| s.join("build").join("toolchains")))?;
    let mut found: Vec<PathBuf> = std::fs::read_dir(&toolchains)
        .ok()?
        .flatten()
        .map(|e| e.path())
        .filter(|d| {
            d.file_name().map(|n| n.to_string_lossy().starts_with("android-platform-tools-")).unwrap_or(false)
                && d.join(".t3r-complete").exists()
                && d.join(EXE).is_file()
        })
        .collect();
    found.sort();
    found.pop().map(|d| d.join(EXE))
}

#[derive(Serialize, Clone)]
pub struct Device {
    pub serial: String,
    /// adb's state: "device" (ready), "unauthorized", "offline", ...
    pub state: String,
    pub model: String,
}

pub fn devices(adb: &Path) -> Result<Vec<Device>, String> {
    let out = hide_window(Command::new(adb).args(["devices", "-l"]))
        .output()
        .map_err(|e| format!("{}: {e}", adb.display()))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).trim().to_string());
    }
    Ok(parse_devices(&String::from_utf8_lossy(&out.stdout)))
}

fn parse_devices(text: &str) -> Vec<Device> {
    text.lines()
        .skip_while(|l| !l.starts_with("List of devices"))
        .skip(1)
        .filter_map(|l| {
            let mut words = l.split_whitespace();
            let serial = words.next()?.to_string();
            let state = words.next()?.to_string();
            let model = words
                .find_map(|w| w.strip_prefix("model:"))
                .map(|m| m.replace('_', " "))
                .unwrap_or_default();
            Some(Device { serial, state, model })
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse() {
        let text = "* daemon started successfully\nList of devices attached\n\
                    2e5ca4b6               device usb:1-4 product:x model:Pixel_8_Pro device:husky transport_id:1\n\
                    emulator-5554          unauthorized transport_id:2\n\n";
        let d = parse_devices(text);
        assert_eq!(d.len(), 2);
        assert_eq!((d[0].serial.as_str(), d[0].state.as_str(), d[0].model.as_str()), ("2e5ca4b6", "device", "Pixel 8 Pro"));
        assert_eq!((d[1].state.as_str(), d[1].model.as_str()), ("unauthorized", ""));
    }
}
