//! Makes the output folder a self-contained install: the game files it needs
//! are copied next to ThiefReshadowed.exe, and its t3r.ini points the game (and the
//! registry values the game reads) at that copy instead of the original.

use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};

/// What the game reads, as tools/android/package_data.py packages it: Content
/// and System, without logs, backups and the Windows programs (the host
/// replaces the DLLs; T3Main.exe stays, its data sections are used).
const GAME_FOLDERS: &[&str] = &["Content", "System"];
const SKIP_SUFFIXES: &[&str] = &["log", "dll", "exe", "bak", "tmp"];
const KEEP: &str = "system/t3main.exe";
/// Files in the install root the game reads. user.ini holds engine settings
/// the game cannot start without (LoadFromResourceBlockFiles=True: without it
/// the engine looks for loose packages and crashes on the way to the menu).
/// The game may write it, so an existing copy is kept.
const ROOT_FILES: &[&str] = &["user.ini"];

fn wanted(rel: &str) -> bool {
    let lower = rel.to_ascii_lowercase();
    let ext = lower.rsplit_once('.').map(|(_, e)| e).unwrap_or("");
    lower == KEEP || !SKIP_SUFFIXES.contains(&ext)
}

/// Same size and modification time: already copied (std::fs::copy keeps the time).
fn unchanged(src: &std::fs::Metadata, dst: &Path) -> bool {
    match std::fs::metadata(dst) {
        Ok(d) => d.len() == src.len() && d.modified().ok() == src.modified().ok(),
        Err(_) => false,
    }
}

#[derive(Default)]
struct Count {
    copied: u64,
    kept: u64,
    bytes: u64,
}

fn copy_tree(
    root: &Path,
    rel: &str,
    out: &Path,
    keep: fn(&str) -> bool,
    n: &mut Count,
    log: &dyn Fn(&str),
    cancel: &AtomicBool,
) -> Result<(), String> {
    let dir = root.join(rel);
    let entries = std::fs::read_dir(&dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    std::fs::create_dir_all(out.join(rel)).map_err(|e| format!("{}: {e}", out.join(rel).display()))?;
    for e in entries.flatten() {
        if cancel.load(Ordering::Relaxed) {
            return Err("Cancelled".into());
        }
        let child = format!("{rel}/{}", e.file_name().to_string_lossy());
        let meta = e.metadata().map_err(|err| format!("{}: {err}", e.path().display()))?;
        if meta.is_dir() {
            copy_tree(root, &child, out, keep, n, log, cancel)?;
        } else if keep(&child) {
            let dst = out.join(&child);
            if unchanged(&meta, &dst) {
                n.kept += 1;
            } else {
                std::fs::copy(e.path(), &dst).map_err(|err| format!("Copying {} failed: {err}", e.path().display()))?;
                n.copied += 1;
                n.bytes += meta.len();
                if n.copied % 500 == 0 {
                    log(&format!("  {} files ({:.2} GB) copied", n.copied, n.bytes as f64 / 1e9));
                }
            }
        }
    }
    Ok(())
}

/// Copies Content, System and user.ini from the install into `out` (files
/// already there and unchanged are left alone).
pub fn copy_game(game_dir: &Path, out: &Path, log: &dyn Fn(&str), cancel: &AtomicBool) -> Result<(), String> {
    let mut n = Count::default();
    for top in GAME_FOLDERS {
        // The folder may be in another case.
        let actual = std::fs::read_dir(game_dir)
            .map_err(|e| format!("{}: {e}", game_dir.display()))?
            .flatten()
            .map(|e| e.file_name().to_string_lossy().to_string())
            .find(|name| name.eq_ignore_ascii_case(top))
            .ok_or_else(|| format!("{} has no {top} folder", game_dir.display()))?;
        log(&format!("Copying the game's {actual} folder to {}", out.display()));
        copy_tree(game_dir, &actual, out, wanted, &mut n, log, cancel)?;
    }
    for name in ROOT_FILES {
        let found = std::fs::read_dir(game_dir)
            .map_err(|e| format!("{}: {e}", game_dir.display()))?
            .flatten()
            .find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(name) && e.path().is_file());
        let Some(src) = found else {
            log(&format!("Warning: the install has no {name}"));
            continue;
        };
        let dst = out.join(src.file_name());
        if dst.exists() {
            n.kept += 1;
        } else {
            std::fs::copy(src.path(), &dst).map_err(|e| format!("Copying {} failed: {e}", src.path().display()))?;
            n.copied += 1;
        }
    }
    log(&format!(
        "Game files: {} copied ({:.2} GB), {} already up to date",
        n.copied,
        n.bytes as f64 / 1e9,
        n.kept
    ));
    Ok(())
}

/// The output's mods folder (src/hle/mods.cpp): created empty when missing,
/// so mod folders can be dropped in; whatever is there is left alone.
pub fn ensure_mods_folder(out: &Path) -> Result<(), String> {
    let has = std::fs::read_dir(out)
        .map_err(|e| format!("{}: {e}", out.display()))?
        .flatten()
        .any(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case("mods") && e.path().is_dir());
    if !has {
        std::fs::create_dir(out.join("Mods")).map_err(|e| format!("{}: {e}", out.join("Mods").display()))?;
    }
    Ok(())
}

/// The output's mods folder, in whatever case it was made.
pub fn mods_dir(out: &Path) -> std::path::PathBuf {
    std::fs::read_dir(out)
        .ok()
        .and_then(|rd| {
            rd.flatten()
                .find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case("mods") && e.path().is_dir())
                .map(|e| e.path())
        })
        .unwrap_or_else(|| out.join("Mods"))
}

fn has_game_folder(dir: &Path) -> bool {
    std::fs::read_dir(dir).map(|rd| {
        rd.flatten().any(|e| {
            let n = e.file_name().to_string_lossy().to_ascii_lowercase();
            (n == "content" || n == "system") && e.path().is_dir()
        })
    })
    .unwrap_or(false)
}

fn find_mods_in(root: &Path, rel: &Path, depth: u32, out: &mut Vec<String>) {
    let Ok(rd) = std::fs::read_dir(root.join(rel)) else { return };
    for e in rd.flatten() {
        if !e.path().is_dir() {
            continue;
        }
        let sub = rel.join(e.file_name());
        if has_game_folder(&root.join(&sub)) {
            out.push(sub.display().to_string());
        } else if depth < 4 {
            find_mods_in(root, &sub, depth + 1, out);
        }
    }
}

/// The mods the game will load from `mods`, in the order it applies them (the
/// last wins): as src/hle/mods.cpp finds them, folders with Content or System
/// directly inside, searched a few levels down, sorted by path.
pub fn find_mods(mods: &Path) -> Vec<String> {
    let mut out = Vec::new();
    find_mods_in(mods, Path::new(""), 1, &mut out);
    out.sort_by_key(|s| s.to_lowercase());
    out
}

/// Sets `key=value` in `[section]` of an ini text, keeping everything else
/// (comments, order); adds the key, or the section, when missing.
pub fn set_ini(text: &str, section: &str, key: &str, value: &str) -> String {
    let nl = if text.contains("\r\n") { "\r\n" } else { "\n" };
    let mut lines: Vec<String> = text.lines().map(str::to_string).collect();
    let header = |l: &str| l.trim().starts_with('[') && l.trim().ends_with(']');
    let start = lines.iter().position(|l| header(l) && l.trim()[1..l.trim().len() - 1].eq_ignore_ascii_case(section));
    let line = format!("{key}={value}");
    match start {
        Some(s) => {
            let end = lines[s + 1..].iter().position(|l| header(l)).map(|i| s + 1 + i).unwrap_or(lines.len());
            let existing = (s + 1..end).find(|&i| {
                let l = lines[i].trim_start();
                !l.starts_with(';') && l.split_once('=').map(|(k, _)| k.trim().eq_ignore_ascii_case(key)).unwrap_or(false)
            });
            match existing {
                Some(i) => lines[i] = line,
                None => {
                    // After the section's last non-blank line.
                    let mut at = end;
                    while at > s + 1 && lines[at - 1].trim().is_empty() {
                        at -= 1;
                    }
                    lines.insert(at, line);
                }
            }
        }
        None => {
            if lines.last().map(|l| !l.trim().is_empty()).unwrap_or(false) {
                lines.push(String::new());
            }
            lines.push(format!("[{section}]"));
            lines.push(line);
        }
    }
    let mut s = lines.join(nl);
    s.push_str(nl);
    s
}

/// The output's t3r.ini: the game is the copy beside ThiefReshadowed.exe (an empty
/// GameDir makes the host look there), and the registry values the game reads
/// from Ion Storm's key (ION_ROOT, SaveGamePath) point into the copy too, not
/// at whatever install wrote the real key.
pub fn make_self_contained(ini: &Path) -> Result<(), String> {
    let text = std::fs::read_to_string(ini).map_err(|e| format!("{}: {e}", ini.display()))?;
    let mut t = set_ini(&text, "Game", "GameDir", "");
    t = set_ini(&t, "Registry", "Portable", "1");
    t = set_ini(&t, "RegistryValues", "ION_ROOT", "{GameDir}");
    t = set_ini(&t, "RegistryValues", "SaveGamePath", "{GameDir}\\Saves");
    if t != text {
        std::fs::write(ini, t).map_err(|e| format!("{}: {e}", ini.display()))?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn filter() {
        assert!(wanted("System/T3Main.exe") && wanted("Content/T3/Maps/x.ibt") && wanted("System/Default.ini"));
        assert!(!wanted("System/binkw32.dll") && !wanted("System/T3.exe") && !wanted("System/T3.log"));
    }

    #[test]
    fn mods_folder() {
        let dir = std::env::temp_dir().join(format!("t3r-mods-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        ensure_mods_folder(&dir).unwrap();
        assert!(dir.join("Mods").is_dir());
        std::fs::create_dir(dir.join("Mods").join("A mod")).unwrap();
        ensure_mods_folder(&dir).unwrap(); // an existing one is kept as it is
        assert!(dir.join("Mods").join("A mod").is_dir());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn mods_found_nested() {
        let dir = std::env::temp_dir().join(format!("t3r-findmods-test-{}", std::process::id()));
        for p in ["b mod/Content/T3", "A Pack/Two/Content", "A Pack/One/System", "Not a mod/readme", "c/x/y/z/w/Content"] {
            std::fs::create_dir_all(dir.join(p)).unwrap();
        }
        let sep = std::path::MAIN_SEPARATOR;
        assert_eq!(find_mods(&dir), vec![format!("A Pack{sep}One"), format!("A Pack{sep}Two"), "b mod".to_string()]);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn ini_edits() {
        let t = "[Game]\r\n; dir\r\nGameDir=E:\\Old\r\nExtraArgs=\r\n\r\n[Registry]\r\nPortable=0\r\n\r\n[RegistryValues]\r\n; Name=text\r\n";
        let mut s = set_ini(t, "Game", "GameDir", "");
        s = set_ini(&s, "Registry", "Portable", "1");
        s = set_ini(&s, "RegistryValues", "ION_ROOT", "{GameDir}");
        assert_eq!(
            s,
            "[Game]\r\n; dir\r\nGameDir=\r\nExtraArgs=\r\n\r\n[Registry]\r\nPortable=1\r\n\r\n[RegistryValues]\r\n; Name=text\r\nION_ROOT={GameDir}\r\n"
        );
        assert_eq!(set_ini("[A]\nx=1\n", "B", "y", "2"), "[A]\nx=1\n\n[B]\ny=2\n");
    }
}
