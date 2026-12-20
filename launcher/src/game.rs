//! Step 1: is this a Thief: Deadly Shadows folder with the T3Main.exe we recompile?

use serde::Serialize;
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};

/// PE timestamp of the retail 1.1 T3Main.exe (Steam and GOG), the build
/// `config/recomp.toml` ([binary] timestamp) is written for. The recompiler
/// refuses any other build.
pub const EXPECTED_TIMESTAMP: u32 = 0x40C8A4DA;

/// SHA-256 of the known T3Main.exe files of that build. A copy with the right
/// timestamp but another hash is let through with a warning (see docs/LAUNCHER.md).
pub const KNOWN_SHA256: &[(&str, &str)] = &[(
    "09e0be902062c53cbb1736cffa1bd3ec883bd5e864f8e7f3f99bc0d06f6ad0f8",
    "Steam retail 1.1",
)];

#[derive(Serialize, Clone)]
pub struct GameCheck {
    /// The install folder (the one that contains System\T3Main.exe).
    pub game_dir: String,
    pub exe: String,
    /// "ok" (hash known), "unverified" (right build, unknown hash), "mismatch", "missing".
    pub status: &'static str,
    pub sha256: String,
    pub timestamp: String,
    pub message: String,
}

/// Accepts the install folder, its System folder, or T3Main.exe itself.
pub fn resolve_game_dir(input: &Path) -> PathBuf {
    let mut dir = input.to_path_buf();
    if dir.is_file() {
        dir.pop();
    }
    let named_system = dir
        .file_name()
        .map(|n| n.to_string_lossy().eq_ignore_ascii_case("System"))
        .unwrap_or(false);
    if !dir.join("System").join("T3Main.exe").is_file() && named_system && dir.join("T3Main.exe").is_file() {
        dir.pop();
    }
    dir
}

fn pe_timestamp(data: &[u8]) -> Option<u32> {
    let rd = |o: usize| data.get(o..o + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    if data.get(0..2)? != b"MZ" {
        return None;
    }
    let pe = rd(0x3C)? as usize;
    if data.get(pe..pe + 4)? != b"PE\0\0" {
        return None;
    }
    rd(pe + 8)
}

pub fn check(input: &Path) -> GameCheck {
    let game_dir = resolve_game_dir(input);
    let exe = game_dir.join("System").join("T3Main.exe");
    let mut out = GameCheck {
        game_dir: game_dir.display().to_string(),
        exe: exe.display().to_string(),
        status: "missing",
        sha256: String::new(),
        timestamp: String::new(),
        message: String::new(),
    };
    let data = match std::fs::read(&exe) {
        Ok(d) => d,
        Err(_) => {
            out.message = format!("No System\\T3Main.exe in {}. Pick the Thief: Deadly Shadows install folder.", out.game_dir);
            return out;
        }
    };
    out.sha256 = Sha256::digest(&data).iter().map(|b| format!("{b:02x}")).collect();
    let ts = pe_timestamp(&data);
    out.timestamp = ts.map(|t| format!("{t:08X}")).unwrap_or_else(|| "not a PE file".into());
    if let Some((_, name)) = KNOWN_SHA256.iter().find(|(h, _)| *h == out.sha256) {
        out.status = "ok";
        out.message = format!("T3Main.exe matches the {name} build.");
    } else if ts == Some(EXPECTED_TIMESTAMP) {
        out.status = "unverified";
        out.message = format!(
            "T3Main.exe is the 1.1 build ({EXPECTED_TIMESTAMP:08X}) but its SHA-256 is not on the known list \
             (another store's copy, or a modified file). The build may still work."
        );
    } else {
        out.status = "mismatch";
        out.message = format!(
            "T3Main.exe is not the build ThiefReshadowed needs (timestamp {}, expected {EXPECTED_TIMESTAMP:08X}: \
             the Steam or GOG retail 1.1 release).",
            out.timestamp
        );
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pe_header() {
        let mut d = vec![0u8; 0x100];
        d[0..2].copy_from_slice(b"MZ");
        d[0x3C] = 0x80;
        d[0x80..0x84].copy_from_slice(b"PE\0\0");
        d[0x88..0x8C].copy_from_slice(&EXPECTED_TIMESTAMP.to_le_bytes());
        assert_eq!(pe_timestamp(&d), Some(EXPECTED_TIMESTAMP));
        assert_eq!(pe_timestamp(b"not a pe"), None);
    }

    #[test]
    fn missing_folder() {
        assert_eq!(check(Path::new("Z:\\no\\such\\folder")).status, "missing");
    }
}
