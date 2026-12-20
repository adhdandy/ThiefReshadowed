//! ThiefReshadowed launcher: pick the game folder (checked against the T3Main.exe the
//! recompiler is written for), pick a platform, let it fetch the build tools and
//! run build.py, then play. See docs/LAUNCHER.md.

#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod android;
mod game;
mod gamefiles;
mod place;
mod platforms;
mod tools;

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use tauri::{AppHandle, Emitter, Manager};
use tauri_plugin_dialog::DialogExt;

const SETTINGS_FILE: &str = "T3RLauncher.json";
const STAMP_FILE: &str = ".t3r-launcher-build.json";

#[derive(Serialize, Deserialize, Default, Clone)]
struct Settings {
    game_dir: Option<String>,
    platform: Option<String>,
    /// Output folder per platform, when not the default.
    #[serde(default)]
    outputs: BTreeMap<String, String>,
}

struct AppState {
    /// Settings, and the default output folders (place.rs).
    home: PathBuf,
    source: Option<PathBuf>,
    source_problem: Option<String>,
    settings: Mutex<Settings>,
    /// The running build (or deploy) process, for Cancel.
    child: Mutex<Option<u32>>,
    busy: AtomicBool,
    cancel: Arc<AtomicBool>,
}

impl AppState {
    fn save(&self) {
        let s = self.settings.lock().unwrap().clone();
        if let Ok(text) = serde_json::to_string_pretty(&s) {
            let _ = std::fs::create_dir_all(&self.home);
            let _ = std::fs::write(self.home.join(SETTINGS_FILE), text);
        }
    }
    fn source(&self) -> Result<&Path, String> {
        self.source.as_deref().ok_or_else(|| {
            self.source_problem.clone().unwrap_or_else(|| "The ThiefReshadowed source tree (build.py) was not found.".into())
        })
    }
}

// --- Events ----------------------------------------------------------------------------

#[derive(Serialize, Clone)]
struct Finished {
    ok: bool,
    message: String,
}

fn log(app: &AppHandle, line: &str) {
    let _ = app.emit("log", line.to_string());
}

// --- Commands --------------------------------------------------------------------------

#[derive(Serialize)]
struct PlatformInfo {
    #[serde(flatten)]
    platform: platforms::Platform,
    output: String,
    default_output: String,
}

#[derive(Serialize)]
struct Init {
    home: String,
    source: Option<String>,
    source_problem: Option<String>,
    game_dir: Option<String>,
    platform: String,
    platforms: Vec<PlatformInfo>,
}

fn output_for(st: &AppState, p: &platforms::Platform) -> PathBuf {
    let s = st.settings.lock().unwrap();
    s.outputs.get(p.id).map(PathBuf::from).unwrap_or_else(|| platforms::default_output(&st.home, p))
}

#[tauri::command]
fn init(app: AppHandle) -> Init {
    let st = app.state::<AppState>();
    let list: Vec<PlatformInfo> = platforms::available()
        .into_iter()
        .map(|p| PlatformInfo {
            output: output_for(&st, &p).display().to_string(),
            default_output: platforms::default_output(&st.home, &p).display().to_string(),
            platform: p,
        })
        .collect();
    let s = st.settings.lock().unwrap().clone();
    Init {
        home: st.home.display().to_string(),
        source: st.source.clone().map(place::plain),
        source_problem: st.source_problem.clone(),
        game_dir: s.game_dir,
        platform: s.platform.filter(|p| platforms::find(p).is_some()).unwrap_or_else(|| list[0].platform.id.into()),
        platforms: list,
    }
}

#[tauri::command]
async fn pick_folder(app: AppHandle, start: Option<String>) -> Option<String> {
    let mut d = app.dialog().file();
    if let Some(s) = start.filter(|s| Path::new(s).is_dir()) {
        d = d.set_directory(s);
    }
    d.blocking_pick_folder().and_then(|f| f.into_path().ok()).map(|p| p.display().to_string())
}

#[tauri::command]
async fn check_game(app: AppHandle, dir: String) -> game::GameCheck {
    let r = game::check(Path::new(&dir));
    if r.status == "ok" || r.status == "unverified" {
        let st = app.state::<AppState>();
        st.settings.lock().unwrap().game_dir = Some(r.game_dir.clone());
        st.save();
    }
    r
}

#[tauri::command]
fn set_platform(app: AppHandle, platform: String, output: String) -> Result<(), String> {
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    let st = app.state::<AppState>();
    {
        let mut s = st.settings.lock().unwrap();
        s.platform = Some(platform.clone());
        let default = platforms::default_output(&st.home, &p);
        if output.trim().is_empty() || Path::new(output.trim()) == default {
            s.outputs.remove(&platform);
        } else {
            s.outputs.insert(platform, output.trim().to_string());
        }
    }
    st.save();
    Ok(())
}

#[tauri::command]
async fn survey_tools(app: AppHandle, platform: String) -> Result<Vec<tools::ToolStatus>, String> {
    let st = app.state::<AppState>();
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    Ok(tools::survey(st.source()?, &p))
}

#[derive(Serialize)]
struct BuildStatus {
    built: bool,
    output: String,
    built_at: Option<String>,
    can_play: bool,
}

#[tauri::command]
fn build_status(app: AppHandle, platform: String) -> Result<BuildStatus, String> {
    let st = app.state::<AppState>();
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    let out = output_for(&st, &p);
    let stamp: Option<serde_json::Value> =
        std::fs::read_to_string(out.join(STAMP_FILE)).ok().and_then(|t| serde_json::from_str(&t).ok());
    let stamped_here = stamp.as_ref().map(|s| s["platform"] == p.id).unwrap_or(false);
    Ok(BuildStatus {
        built: out.join(platforms::marker(&p)).is_file()
            && stamped_here
            && (p.mobile || (out.join("System").join("T3Main.exe").is_file() && out.join("user.ini").is_file())),
        output: out.display().to_string(),
        built_at: stamp.and_then(|s| s["built_at"].as_str().map(str::to_string)),
        can_play: p.desktop(),
    })
}

#[derive(Serialize)]
struct Mods {
    /// The folder the game (or, for a phone, the app's packaging) takes mods from.
    dir: String,
    exists: bool,
    /// Found mods, in the order they apply (the last wins).
    mods: Vec<String>,
}

#[tauri::command]
fn list_mods(app: AppHandle, platform: String) -> Result<Mods, String> {
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    let st = app.state::<AppState>();
    let dir = if p.mobile {
        // Packed into the app at build time (cmake/AndroidApk.cmake, IosApp.cmake: T3R_MODS_DIR).
        st.source()?.join("mods")
    } else {
        gamefiles::mods_dir(&output_for(&st, &p))
    };
    Ok(Mods { exists: dir.is_dir(), mods: gamefiles::find_mods(&dir), dir: dir.display().to_string() })
}

/// Runs a command, its output lines to the log; stoppable with Cancel.
fn run_streamed(app: &AppHandle, mut cmd: Command) -> Result<(), String> {
    let st = app.state::<AppState>();
    tools::hide_window(&mut cmd);
    // A group of its own, so that Cancel ends the compilers too.
    #[cfg(unix)]
    std::os::unix::process::CommandExt::process_group(&mut cmd, 0);
    cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    log(app, &format!("> {cmd:?}"));
    let mut child = cmd.spawn().map_err(|e| format!("Could not start {cmd:?}: {e}"))?;
    *st.child.lock().unwrap() = Some(child.id());
    let pipe = |r: Box<dyn Read + Send>| {
        let app = app.clone();
        std::thread::spawn(move || {
            let mut r = BufReader::new(r);
            let mut buf = Vec::new();
            while r.read_until(b'\n', &mut buf).map(|n| n > 0).unwrap_or(false) {
                let line = String::from_utf8_lossy(&buf);
                log(&app, line.trim_end_matches(['\r', '\n']));
                buf.clear();
            }
        })
    };
    let a = pipe(Box::new(child.stdout.take().unwrap()));
    let b = pipe(Box::new(child.stderr.take().unwrap()));
    let status = child.wait().map_err(|e| e.to_string())?;
    let _ = (a.join(), b.join());
    *st.child.lock().unwrap() = None;
    if st.cancel.load(Ordering::Relaxed) {
        Err("Cancelled".into())
    } else if status.success() {
        Ok(())
    } else {
        Err(format!("Failed (exit code {})", status.code().map(|c| c.to_string()).unwrap_or("?".into())))
    }
}

fn copy_dir(from: &Path, to: &Path, skip_top: &[&str]) -> std::io::Result<u64> {
    std::fs::create_dir_all(to)?;
    let mut n = 0;
    for e in std::fs::read_dir(from)? {
        let e = e?;
        let name = e.file_name();
        if skip_top.iter().any(|s| name.to_string_lossy().eq_ignore_ascii_case(s)) {
            continue;
        }
        let dest = to.join(&name);
        if e.file_type()?.is_dir() {
            n += copy_dir(&e.path(), &dest, &[])?;
        } else {
            std::fs::copy(e.path(), &dest)?;
            n += 1;
        }
    }
    Ok(n)
}

fn same_dir(a: &Path, b: &Path) -> bool {
    match (a.canonicalize(), b.canonicalize()) {
        (Ok(x), Ok(y)) => x == y,
        _ => false,
    }
}

/// Copies a finished build from its build tree to the output folder.
fn install_output(app: &AppHandle, source: &Path, game_dir: &Path, p: &platforms::Platform, out: &Path) -> Result<(), String> {
    let tree = platforms::build_tree(source, p);
    let err = |e: std::io::Error| format!("Copying to {} failed: {e} (is the game still running?)", out.display());
    std::fs::create_dir_all(out).map_err(err)?;
    if p.desktop() {
        let dist = tree.join("dist");
        if !same_dir(&dist, out) {
            // The build's own t3r.ini (your test settings) and log stay behind; a
            // new output folder starts from the default settings, an existing
            // one keeps its own.
            // Mods are the player's: dist's Mods folder is not copied; the
            // output gets an empty one to drop mod folders into.
            // A Mac app is replaced whole: macOS refuses to run a signed
            // program whose file was written over.
            let app_bundle = out.join("ThiefReshadowed.app");
            if app_bundle.is_dir() {
                std::fs::remove_dir_all(&app_bundle).map_err(err)?;
            }
            let n = copy_dir(&dist, out, &["t3r.ini", "t3r.log", "d3d8_vulkan.log", "mods", "game", "drive_c"]).map_err(err)?;
            if !out.join("t3r.ini").exists() {
                std::fs::copy(dist.join("t3r.ini.default"), out.join("t3r.ini")).map_err(err)?;
            }
            log(app, &format!("Copied {n} files from {} to {}", dist.display(), out.display()));
            // The game's own files too: the output runs on its copy, not the install.
            let st = app.state::<AppState>();
            gamefiles::copy_game(game_dir, out, &|s: &str| log(app, s), &st.cancel)?;
            gamefiles::ensure_mods_folder(out)?;
            gamefiles::make_self_contained(&out.join("t3r.ini"))?;
        }
    } else {
        let mut n = 0;
        for e in std::fs::read_dir(&tree).map_err(err)?.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if (name.ends_with(".apk") || name.ends_with(".ipa")) && e.path().is_file() {
                // The .ipa holds the game's files (2+ GB): a link where it can be.
                let to = out.join(&name);
                let _ = std::fs::remove_file(&to);
                if std::fs::hard_link(e.path(), &to).is_err() {
                    std::fs::copy(e.path(), &to).map_err(err)?;
                }
                n += 1;
            }
        }
        log(app, &format!("Copied {n} files from {} to {}", tree.display(), out.display()));
    }
    let stamp = serde_json::json!({
        "platform": p.id,
        "built_at": now_string(),
        "source": source.display().to_string(),
    });
    std::fs::write(out.join(STAMP_FILE), serde_json::to_string_pretty(&stamp).unwrap()).map_err(err)
}

fn now_string() -> String {
    // Seconds since the epoch, formatted by the UI.
    let s = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    s.to_string()
}

/// Claims the single worker slot (builds, deploys and installs one at a time).
fn begin(app: &AppHandle) -> Result<(), String> {
    let st = app.state::<AppState>();
    if st.busy.swap(true, Ordering::SeqCst) {
        return Err("Something is already running.".into());
    }
    st.cancel.store(false, Ordering::SeqCst);
    Ok(())
}

fn worker(app: AppHandle, event: &'static str, job: impl FnOnce(&AppHandle) -> Result<String, String> + Send + 'static) {
    std::thread::spawn(move || {
        let r = job(&app);
        app.state::<AppState>().busy.store(false, Ordering::SeqCst);
        let f = match r {
            Ok(message) => Finished { ok: true, message },
            Err(message) => Finished { ok: false, message },
        };
        log(&app, &f.message);
        let _ = app.emit(event, f);
    });
}

#[tauri::command]
fn start_build(app: AppHandle, platform: String) -> Result<(), String> {
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    if !p.ready {
        return Err(format!("{} cannot be built yet.", p.label));
    }
    let st = app.state::<AppState>();
    let source = st.source()?.to_path_buf();
    let game_dir = st.settings.lock().unwrap().game_dir.clone().ok_or("Pick the game folder first.")?;
    let check = game::check(Path::new(&game_dir));
    if check.status != "ok" && check.status != "unverified" {
        return Err(check.message);
    }
    let out = output_for(&st, &p);
    begin(&app)?;
    worker(app, "build-finished", move |app| {
        let st = app.state::<AppState>();
        let _ = app.emit("stage", "tools");
        let l = |s: &str| log(app, s);
        let env = tools::provision(&source, &p, &l, &st.cancel)?;
        let _ = app.emit("stage", "build");
        let mut cmd = Command::new(&env.python);
        cmd.arg(source.join("build.py")).arg(p.id).arg("--game-dir").arg(&check.game_dir).current_dir(&source);
        env.apply(&mut cmd);
        // For the Android app's cloud saves (build.rs): still encrypted, and not
        // on the command line, so not in the log.
        if p.needs_java && !env!("T3R_GOOGLE_CLIENT").is_empty() {
            cmd.env("T3R_GOOGLE_CLIENT", env!("T3R_GOOGLE_CLIENT"));
        }
        run_streamed(app, cmd).map_err(|e| format!("Build: {e}"))?;
        let _ = app.emit("stage", "copy");
        install_output(app, &source, Path::new(&check.game_dir), &p, &out)?;
        Ok(format!("Build finished: {}", out.display()))
    });
    Ok(())
}

#[tauri::command]
fn cancel(app: AppHandle) {
    let st = app.state::<AppState>();
    st.cancel.store(true, Ordering::SeqCst);
    let pid = *st.child.lock().unwrap();
    if let Some(pid) = pid {
        // The whole tree: build.py -> cmd -> cmake/ninja -> compilers.
        #[cfg(windows)]
        let _ = tools::hide_window(Command::new("taskkill").args(["/PID", &pid.to_string(), "/T", "/F"])).status();
        #[cfg(not(windows))]
        let _ = Command::new("/bin/kill").args(["-TERM", "--", &format!("-{pid}")]).status();
    }
}

#[tauri::command]
fn install_compiler(app: AppHandle, tool: String) -> Result<(), String> {
    let source = app.state::<AppState>().source()?.to_path_buf();
    begin(&app)?;
    worker(app, "install-finished", move |app| {
        let st = app.state::<AppState>();
        let l = |s: &str| log(app, s);
        if tool == "xcode" {
            tools::install_xcode(&l, &st.cancel)?;
            return Ok("Xcode is installed.".into());
        }
        if cfg!(target_os = "macos") {
            tools::install_apple_tools(&l, &st.cancel)?;
            return Ok("Apple's Command Line Tools are installed.".into());
        }
        tools::install_visual_studio(&source, &l, &st.cancel)?;
        Ok("Visual Studio Build Tools installed.".into())
    });
    Ok(())
}

#[tauri::command]
fn play(app: AppHandle, platform: String) -> Result<(), String> {
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    if !p.desktop() {
        return Err(format!("{} builds cannot be started on this machine.", p.label));
    }
    let st = app.state::<AppState>();
    let out = output_for(&st, &p);
    let exe = platforms::marker(&p);
    // An app is opened as from the Finder (one already running comes to the front).
    let mut cmd = if cfg!(target_os = "macos") {
        let mut open = Command::new("/usr/bin/open");
        open.arg(out.join("ThiefReshadowed.app"));
        open
    } else {
        Command::new(out.join(exe))
    };
    tools::own_environment(&mut cmd);
    let mut child = cmd.current_dir(&out).spawn().map_err(|e| format!("Could not start {exe}: {e}"))?;
    // Waited for, so that it does not stay behind as a zombie on Linux and macOS.
    std::thread::spawn(move || child.wait());
    Ok(())
}

#[derive(Serialize)]
struct Devices {
    /// The adb used, if one was found.
    adb: Option<String>,
    devices: Vec<android::Device>,
    error: Option<String>,
}

#[tauri::command]
async fn list_devices(app: AppHandle) -> Devices {
    let st = app.state::<AppState>();
    let Some(adb) = android::find_adb(st.source.as_deref()) else {
        return Devices { adb: None, devices: vec![], error: None };
    };
    let (devices, error) = match android::devices(&adb) {
        Ok(d) => (d, None),
        Err(e) => (vec![], Some(e)),
    };
    Devices { adb: Some(adb.display().to_string()), devices, error }
}

/// Fetches adb (tools/android/deploy.py --get-adb downloads Google's
/// platform-tools into build/toolchains when none is installed).
#[tauri::command]
fn get_adb(app: AppHandle) -> Result<(), String> {
    let source = app.state::<AppState>().source()?.to_path_buf();
    begin(&app)?;
    worker(app, "adb-finished", move |app| {
        let st = app.state::<AppState>();
        let l = |s: &str| log(app, s);
        let env = tools::python(&source, &l, &st.cancel)?;
        let mut cmd = Command::new(&env.python);
        cmd.arg(source.join("tools").join("android").join("deploy.py")).arg("--get-adb").current_dir(&source);
        env.apply(&mut cmd);
        run_streamed(app, cmd).map_err(|e| format!("adb: {e}"))?;
        Ok("adb is ready.".into())
    });
    Ok(())
}

/// Installs the output folder's APKs on a device and starts the app
/// (tools/android/deploy.py).
#[tauri::command]
fn deploy(app: AppHandle, platform: String, serial: String) -> Result<(), String> {
    let p = platforms::find(&platform).ok_or("Unknown platform")?;
    if p.id != "android-arm64" {
        return Err(format!("{} builds are not deployed to a device.", p.label));
    }
    let st = app.state::<AppState>();
    let source = st.source()?.to_path_buf();
    let out = output_for(&st, &p);
    let adb = android::find_adb(Some(&source)).ok_or("adb was not found.")?;
    begin(&app)?;
    worker(app, "deploy-finished", move |app| {
        let st = app.state::<AppState>();
        let l = |s: &str| log(app, s);
        let env = tools::python(&source, &l, &st.cancel)?;
        let mut cmd = Command::new(&env.python);
        cmd.arg(source.join("tools").join("android").join("deploy.py"))
            .arg("--build-dir")
            .arg(&out)
            .arg("--adb")
            .arg(&adb)
            .arg("--serial")
            .arg(&serial)
            .current_dir(&source);
        env.apply(&mut cmd);
        run_streamed(app, cmd).map_err(|e| format!("Deploy: {e}"))?;
        Ok(format!("Installed and started on {serial}."))
    });
    Ok(())
}

#[tauri::command]
fn open_folder(path: String) -> Result<(), String> {
    let opener = if cfg!(windows) { "explorer" } else if cfg!(target_os = "macos") { "open" } else { "xdg-open" };
    let mut cmd = Command::new(opener);
    tools::own_environment(&mut cmd);
    cmd.arg(&path).spawn().map(|_| ()).map_err(|e| e.to_string())
}

fn main() {
    // The page is drawn without the GPU: an AppImage's WebKitGTK and the
    // system's graphics driver may not fit together, which leaves the window
    // empty (or the web process dead where there is no libGLESv2).
    #[cfg(target_os = "linux")]
    for key in ["WEBKIT_DISABLE_COMPOSITING_MODE", "WEBKIT_DISABLE_DMABUF_RENDERER"] {
        if std::env::var_os(key).is_none() {
            std::env::set_var(key, "1");
        }
    }
    let place = place::find();
    let settings: Settings = std::fs::read_to_string(place.home.join(SETTINGS_FILE))
        .ok()
        .and_then(|t| serde_json::from_str(&t).ok())
        .unwrap_or_default();
    let state = AppState {
        home: place.home,
        source: place.source,
        source_problem: place.problem,
        settings: Mutex::new(settings),
        child: Mutex::new(None),
        busy: AtomicBool::new(false),
        cancel: Arc::new(AtomicBool::new(false)),
    };
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(state)
        .invoke_handler(tauri::generate_handler![
            init, pick_folder, check_game, set_platform, survey_tools, build_status, start_build, cancel, install_compiler,
            play, open_folder, list_mods, list_devices, get_adb, deploy
        ])
        .run(tauri::generate_context!())
        .expect("error while running the launcher");
}
