//! Where the launcher keeps things, and its source tree. On Windows one folder
//! holds everything. An AppImage and a .app are read-only: they carry the
//! source tree inside, and work on a copy in the user's data folder, with the
//! settings, the build and the game beside it.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// The files of a packaged source tree: "<sha256>  <path>" lines (launcher/package.py).
pub const MANIFEST: &str = ".t3r-source";

pub struct Place {
    /// Settings, and the default output folders.
    pub home: PathBuf,
    pub source: Option<PathBuf>,
    /// Why there is no source tree.
    pub problem: Option<String>,
}

fn is_source(dir: &Path) -> bool {
    dir.join("build.py").is_file() && dir.join("CMakeLists.txt").is_file() && dir.join("src").join("hle").is_dir()
}

/// The source tree inside an AppImage (usr/bin and usr/lib/<name>/source) or
/// a .app (Contents/MacOS and Contents/Resources/source).
fn inside_package(exe_dir: &Path) -> Option<PathBuf> {
    let up = exe_dir.parent()?;
    if cfg!(target_os = "macos") {
        let source = up.join("Resources").join("source");
        return is_source(&source).then_some(source);
    }
    if cfg!(target_os = "linux") {
        let lib = std::fs::read_dir(up.join("lib")).ok()?;
        return lib.flatten().map(|e| e.path().join("source")).find(|s| is_source(s));
    }
    None
}

/// The folder of a packaged launcher on Linux and macOS.
fn data_home() -> Option<PathBuf> {
    let home = std::env::var_os("HOME").map(PathBuf::from)?;
    if cfg!(target_os = "macos") {
        return Some(home.join("Library").join("Application Support").join("ThiefReshadowedLauncher"));
    }
    let data = std::env::var_os("XDG_DATA_HOME").map(PathBuf::from).filter(|d| d.is_absolute());
    Some(data.unwrap_or_else(|| home.join(".local").join("share")).join("thiefreshadowed-launcher"))
}

pub fn find() -> Place {
    let exe_dir = std::env::current_exe()
        .ok()
        .and_then(|e| e.parent().map(Path::to_path_buf))
        .unwrap_or_else(|| PathBuf::from("."));
    let named = std::env::var_os("T3R_SOURCE_DIR").map(PathBuf::from).filter(|d| is_source(d));
    if let (Some(inside), Some(home)) = (inside_package(&exe_dir), data_home()) {
        if named.is_some() {
            return Place { home, source: named, problem: None };
        }
        let source = home.join("source");
        return match update(&inside, &source) {
            Ok(()) => Place { home, source: Some(source), problem: None },
            Err(e) => Place { home, source: None, problem: Some(format!("The source tree could not be unpacked: {e}")) },
        };
    }
    let source = named.or_else(|| beside(&exe_dir));
    Place { home: exe_dir, source, problem: None }
}

/// source/ beside the launcher (the Windows package), a folder above it
/// (launcher/target/release inside the repository), or the repository it was
/// compiled from.
fn beside(exe_dir: &Path) -> Option<PathBuf> {
    let bundled = exe_dir.join("source");
    if is_source(&bundled) {
        return Some(bundled);
    }
    if let Some(d) = exe_dir.ancestors().find(|d| is_source(d)) {
        return Some(d.to_path_buf());
    }
    let compiled = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    // Without the \\?\ prefix canonicalize() adds on Windows: CMake and the
    // compilers do not take such paths.
    is_source(&compiled).then(|| compiled.canonicalize().map(|c| PathBuf::from(plain(c))).unwrap_or(compiled))
}

pub fn plain(p: PathBuf) -> String {
    // canonicalize() on Windows gives \\?\ paths; keep them readable.
    let s = p.display().to_string();
    s.strip_prefix(r"\\?\").map(str::to_string).unwrap_or(s)
}

fn files(manifest: &str) -> BTreeMap<&str, &str> {
    manifest.lines().filter_map(|l| l.split_once("  ")).map(|(hash, path)| (path, hash)).collect()
}

/// Brings the working copy `to` up to the packaged tree `from`. Only files that
/// changed are written, so a newer launcher rebuilds only what it must, and
/// files the old one had and the new one has not are removed. Everything else
/// there (the build, the mods) is left alone.
fn update(from: &Path, to: &Path) -> Result<(), String> {
    let new = std::fs::read_to_string(from.join(MANIFEST)).map_err(|e| format!("{MANIFEST}: {e}"))?;
    let old = std::fs::read_to_string(to.join(MANIFEST)).unwrap_or_default();
    if old == new {
        return Ok(());
    }
    let (new_files, old_files) = (files(&new), files(&old));
    for (path, hash) in &new_files {
        let dest = to.join(path);
        if old_files.get(path) == Some(hash) && dest.is_file() {
            continue;
        }
        let text = std::fs::read(from.join(path)).map_err(|e| format!("{path}: {e}"))?;
        if std::fs::read(&dest).map(|t| t == text).unwrap_or(false) {
            continue;
        }
        if let Some(dir) = dest.parent() {
            std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        }
        std::fs::write(&dest, text).map_err(|e| format!("{}: {e}", dest.display()))?;
    }
    for path in old_files.keys().filter(|p| !new_files.contains_key(*p)) {
        let _ = std::fs::remove_file(to.join(path));
    }
    // Last: an update that was cut short is done again.
    std::fs::write(to.join(MANIFEST), new).map_err(|e| format!("{}: {e}", to.join(MANIFEST).display()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn updates() {
        let dir = std::env::temp_dir().join(format!("t3r-source-test-{}", std::process::id()));
        let (a, b) = (dir.join("a"), dir.join("b"));
        std::fs::create_dir_all(a.join("src")).unwrap();
        std::fs::write(a.join("build.py"), "1").unwrap();
        std::fs::write(a.join("src/x.c"), "x").unwrap();
        std::fs::write(a.join(MANIFEST), "h1  build.py\nh2  src/x.c\n").unwrap();
        update(&a, &b).unwrap();
        assert_eq!(std::fs::read_to_string(b.join("src/x.c")).unwrap(), "x");
        let time = std::fs::metadata(b.join("build.py")).unwrap().modified().unwrap();
        std::fs::create_dir_all(b.join("build")).unwrap();
        std::fs::write(b.join("build/kept"), "").unwrap();
        std::fs::write(a.join("src/y.c"), "y").unwrap();
        std::fs::write(a.join(MANIFEST), "h1  build.py\nh3  src/y.c\n").unwrap();
        update(&a, &b).unwrap();
        assert!(b.join("src/y.c").is_file() && !b.join("src/x.c").exists() && b.join("build/kept").is_file());
        assert_eq!(std::fs::metadata(b.join("build.py")).unwrap().modified().unwrap(), time);
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
