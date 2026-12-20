//! Step 2: what each launcher can build, and where each build's files end up.
//! There is one launcher per system (launcher/package.py), and it builds only
//! for that system and the phones that go with it.

use serde::Serialize;
use std::path::{Path, PathBuf};

#[derive(Serialize, Clone, Copy)]
pub struct Platform {
    /// build.py's name for it (also its build tree, build/<id>-release).
    pub id: &'static str,
    pub label: &'static str,
    /// The launcher that offers it: std::env::consts::OS.
    pub host: &'static str,
    /// The processor the launcher must run on, when only one will do.
    pub cpu: Option<&'static str>,
    pub mobile: bool,
    /// Can be built. The others are shown as planned.
    pub ready: bool,
    /// Built with Visual Studio's clang-cl.
    pub needs_vs: bool,
    /// Built with Apple's compiler (the Command Line Tools or Xcode).
    pub needs_clt: bool,
    /// Built with Xcode, for its iOS SDK (the Command Line Tools have none).
    pub needs_xcode: bool,
    /// Needs Java 17+ (Android packaging).
    pub needs_java: bool,
    pub note: &'static str,
}

const BASE: Platform = Platform {
    id: "",
    label: "",
    host: "",
    cpu: None,
    mobile: false,
    ready: true,
    needs_vs: false,
    needs_clt: false,
    needs_xcode: false,
    needs_java: false,
    note: "",
};

pub const PLATFORMS: &[Platform] = &[
    Platform { id: "x64", label: "Windows", host: "windows", needs_vs: true,
        note: "The game for this PC.", ..BASE },
    Platform { id: "android-arm64", label: "Android", host: "windows", mobile: true, needs_java: true,
        note: "An app with the game's files, installed on a phone or tablet over USB.", ..BASE },
    Platform { id: "zig-linux-x64", label: "Linux", host: "linux", cpu: Some("x86_64"),
        note: "The game for this PC. Needs a Vulkan 1.2 driver.", ..BASE },
    Platform { id: "zig-linux-arm64", label: "Linux", host: "linux", cpu: Some("aarch64"),
        note: "The game for this computer. Needs a Vulkan 1.2 driver.", ..BASE },
    Platform { id: "macos-arm64", label: "macOS", host: "macos", needs_clt: true,
        note: "The game for this Mac, as an app.", ..BASE },
    Platform { id: "ios-arm64", label: "iPhone and iPad", host: "macos", mobile: true, needs_xcode: true,
        note: "An app (.ipa) with the game's files, for your own devices. Needs Xcode; \
               you sign and install it with your Apple ID (Sideloadly, AltStore, Xcode).", ..BASE },
];

/// Platforms this launcher offers.
pub fn available() -> Vec<Platform> {
    offered(std::env::consts::OS, std::env::consts::ARCH)
}

fn offered(os: &str, cpu: &str) -> Vec<Platform> {
    PLATFORMS.iter().copied().filter(|p| p.host == os && p.cpu.map_or(true, |c| c == cpu)).collect()
}

pub fn find(id: &str) -> Option<Platform> {
    available().into_iter().find(|p| p.id == id)
}

impl Platform {
    /// The game for this computer, which the Play button starts.
    pub fn desktop(&self) -> bool {
        !self.mobile
    }
}

/// Desktop builds go to <home>/ThiefReshadowed, mobile ones to
/// <home>/dist/<platform>.
pub fn default_output(home: &Path, p: &Platform) -> PathBuf {
    if p.mobile {
        home.join("dist").join(p.id)
    } else {
        home.join("ThiefReshadowed")
    }
}

pub fn build_tree(source: &Path, p: &Platform) -> PathBuf {
    source.join("build").join(format!("{}-release", p.id))
}

/// The file whose presence in the output folder marks a finished build: the
/// program Play starts, or the app a phone gets.
pub fn marker(p: &Platform) -> &'static str {
    match p.id {
        "x64" => "ThiefReshadowed.exe",
        "android-arm64" => "ThiefReshadowed.apk",
        "ios-arm64" => "ThiefReshadowed.ipa",
        "macos-arm64" => "ThiefReshadowed.app/Contents/MacOS/ThiefReshadowed",
        _ => "ThiefReshadowed",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn one_system_each() {
        let ids = |os, cpu| offered(os, cpu).iter().map(|p| p.id).collect::<Vec<_>>();
        assert_eq!(ids("windows", "x86_64"), ["x64", "android-arm64"]);
        assert_eq!(ids("linux", "x86_64"), ["zig-linux-x64"]);
        assert_eq!(ids("linux", "aarch64"), ["zig-linux-arm64"]);
        assert_eq!(ids("macos", "aarch64"), ["macos-arm64", "ios-arm64"]);
    }

    #[test]
    fn phones_have_their_tools() {
        // Android's adb and cloud saves go with Java, iOS's SDK with Xcode.
        for p in PLATFORMS.iter().filter(|p| p.mobile && p.ready) {
            assert!(p.needs_java != p.needs_xcode, "{}", p.id);
            assert!(!p.desktop());
        }
    }
}
